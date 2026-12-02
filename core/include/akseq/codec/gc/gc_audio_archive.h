// Akao Sequencer — GameCube JAudio: the audio archive (BAA) and its bank/wave-system halves.
//
// WHAT THIS IS. A GameCube game's non-sequence audio lives in a JAudio Binary Audio Archive (`AA_<`, the
// `.baa` file): a chunk table, a SOUND TABLE (`bst`) + its NAME table (`bstn`), one or more WAVE SYSTEMS
// (`ws`), one or more INSTRUMENT BANKS (`bnk`), and a SEQUENCE COLLECTION (`bsc`, the sound-effect
// sequences). The waves themselves live in separate `.aw` files (GC ADPCM4) that a wave system names.
//
// THE LAYOUTS ARE [C] FROM libJAudio AND VALIDATED AGAINST THE USER'S DISCS (docs/194 §194.6):
//
//   BAA:   0x00 "AA_<"; then chunks, each `4-byte id` + its own operands, terminated by ">_AA":
//            "bst " start u32, end u32          (sound table, `bst`)
//            "bstn" start u32, end u32          (sound table names)
//            "ws  " number u32, start u32, flags u32
//            "bnk " number u32, start u32
//            "bsc " start u32, end u32
//            "bms " number u32 (&0xFFFF), start u32, end u32
//            "bsft"/"bfca" start u32; "baac" start u32, end u32
//   WSYS:  0x00 "WSYS", 0x04 size, 0x08 id, 0x0C unused, 0x10 WINF offset, 0x14 WBCT offset (relative to WSYS)
//          WINF: "WINF", count, count x wave-group offsets; WBCT: "WBCT", unknown, count, count x SCNE offsets
//          wave group: 0x70-byte archive name (NUL/0xFF terminated), waveCount u32, waveCount wave offsets
//          wave (0x20): 0 unknown, 1 format (0 = GC ADPCM4), 2 baseKey, 3 unknown, 4 float sampleRate,
//                       8 u32 start in the .aw, 0x0C u32 length, 0x10 loop flag (0xFFFFFFFF = loops),
//                       0x14 loopStart, 0x18 loopEnd, 0x1C sampleCount
//          SCNE: "SCNE", 8 bytes, then 3 pointers (C-DF, C-EX, C-ST); C-DF: "C-DF", count, count x entry
//          offsets; entry: s16 awId, s16 waveId (the game's own wave numbering).
//   IBNK v1 (the Collector's Edition shells): 0x00 "IBNK", size, bankId, flags, 0x10 pad; 0x20 "BANK" +
//          0xF0 instrument pointers (relative to the IBNK base). An INST record: "INST", unused u32,
//          float pitch, float volume, oscillator offsets u32 x2, four more u32 (effect/sensor tables), then
//          keyRegionCount u32 + that many key-region pointers. A key region: baseKey u8, 3 unused,
//          velRegionCount u32 + that many velocity pointers; a velocity region: baseVelocity u8, 3 unused,
//          s16 wsysId, s16 waveId, float volume, float pitch. PER2 is the percussion form (baseKey
//          replaced by a 100-slot percussion map).
//   IBNK v2 (Twilight Princess): "IBNK", size, bankId; contains chunk tables, of which the decoder needs
//          "LIST" (instrument list: count + count x instrument offsets) and "INST" (instrument table of
//          0x1C-byte records: "Inst" marker, oscillator count, oscillator indices, an unknown word array,
//          keyRegionCount, then key regions/velocity regions stored INLINE rather than by pointer).
//   The wave data itself is `.aw`: GC ADPCM4 — 9-byte frames (1 header byte: scale exponent in the high
//   nibble, coefficient index in the low nibble; 8 data bytes = 16 samples), the 16-pair coefficient table,
//   history carried ACROSS frames/blocks (measured this session; docs/194 §194.5).
//
// WHAT THIS MODULE DOES NOT DO: decode the sound-table rows or the BSC sound effects (each is a named "not
// projected" line instead of being defaulted, S-13), and interpret the pitch/pan/FX oscillators as sound (only the
// Volume oscillator's table is fitted to the hub's ADSR lane; a Pitch oscillator is carried but named unprojected
// — the unit of its width/vertex is not measured, so guessing one would be an invented law). Those arrive in
// later increments.
//
// Pure functions of bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

struct GcWave {
  std::string archive;        // the `.aw` file this wave lives in (the wave system's archive name)
  int wsysId = 0;
  int waveId = 0;             // the game's own wave id (C-DF), -1 when the wave system does not list it
  int waveIndex = 0;          // this wave's index in its wave group (the fallback resolution key)
  std::uint8_t format = 0;    // 0 = GC ADPCM4 (the only format this decoder decodes)
  std::uint8_t baseKey = 60;
  float sampleRate = 44100.0F;
  std::uint32_t start = 0;    // byte offset in the archive
  std::uint32_t length = 0;   // byte length in the archive
  bool loops = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t sampleCount = 0;
  // THE WAVE'S OWN PREDICTOR TABLE (JAS `AdpcmInfo.coef[16]`, stored immediately BEFORE the ADPCM data). Left at
  // zeros when the archive does not carry a plausible table, in which case the decoder uses libJAudio's standard one
  // (docs/233 §233.16: a wrong predictor does not change pitch or level, it adds broadband noise - which is exactly
  // the +2.7x above 12 kHz measured against the source).
  std::array<std::int16_t, 32> coefficients{};
  bool hasCoefficients = false;
};

struct GcVelocityRegion {
  std::uint8_t baseVelocity = 0;
  int wsysId = 0;
  int waveId = 0;
  float volume = 1.0F;
  float pitch = 1.0F;
};

// ONE JAS ENVELOPE VECTOR (the OSCT/ENVT material, docs/194 §194.11). `mode` 0..9 selects the interpolation curve
// (0 linear, 1 square, 2 square root, 3 sample cell; the rest behave linearly in the player we validated
// against); 13/14/15 are the LOOP/HOLD/STOP terminators. `timeMs` is in milliseconds at oscillator rate 1.0 (the
// player scales it by the oscillator's rate), `value` is the 0..32767 envelope level.
struct GcEnvelopeVector {
  int mode = 0;
  int timeMs = 0;
  int value = 0;
};

struct GcEnvelope {
  std::vector<GcEnvelopeVector> vectors;
  int terminator = 15;  // 13 = Loop (the value names the loop vector), 14 = Hold, 15 = Stop
  [[nodiscard]] bool empty() const noexcept { return vectors.empty(); }
};

// WHAT AN OSCILLATOR MODULATES. The v2 layout stores 0..4 (libJAudio's conversion LUT); the v1 layout stores
// 1..5. Both are normalised to this enum by the parser.
enum class GcOscillatorTarget : std::uint8_t { Volume = 0, Pitch = 1, Pan = 2, Fx = 3, Dolby = 4 };

// ONE JAS OSCILLATOR: a rate, a width/vertex pair and the attack/sustain + release/decay envelope tables.
// The level a player emits is `vertex + width * value/32767`; for a Volume target that is the voice gain.
struct GcOscillator {
  GcOscillatorTarget target = GcOscillatorTarget::Volume;
  double rate = 1.0;    // envelope time is divided by this (the player steps `ms * rate`)
  double width = 1.0;
  double vertex = 0.0;
  GcEnvelope attackSustain;
  GcEnvelope releaseDecay;
};

// THE VOLUME ENVELOPE FITTED TO THE HUB'S ADSR LANE. JAS envelopes are piecewise (up to ten vectors with five
// curves); the hub lane is a four-number ADSR, so this fit keeps the segment times and the final level and NAMES
// the approximation in the import report. The attack is the time to the envelope's first maximum, the decay is
// the time from that maximum to the table's last value, the sustain is that last level, and the release is the
// total time of the release/decay table.
struct GcAdsr {
  bool valid = false;
  double attackSeconds = 0.0;
  double decaySeconds = 0.0;
  double sustainLevel = 1.0;
  double releaseSeconds = 0.1;  // the shared engine's documented default when a table states no release
};

// Fit a volume-target oscillator's AS/RD tables to ADSR seconds. Returns `valid=false` for a non-volume oscillator
// or one with no AS vectors.
[[nodiscard]] GcAdsr fitVolumeEnvelope(const GcOscillator& oscillator) noexcept;

// READ ONE JAS OSCILLATOR RECORD. The v1 layout (the JAI/JAudio 1 banks, and the Collector's Edition shells) is a
// 0x1C-byte record whose target is 1..5 and whose envelope-table offsets are relative to `environmentBase` (the
// IBNK base). `v2` selects the "Osci" record of the JAudio 2 banks. Returns false for a record that does not
// validate; a caller keeps the engine default rather than inventing an envelope.
[[nodiscard]] bool readGcOscillator(std::span<const std::uint8_t> bytes, std::uint32_t offset,
                                    std::uint32_t environmentBase, bool v2, bool zeroBasedTargets,
                                    std::uint32_t bankEnd, GcOscillator& oscillator);

// TRUE when an oscillator emits one constant level: width 1, vertex 0, every attack/sustain value at full scale
// (32767) and every release/decay value at 0. Such an oscillator modulates nothing, so a Pitch/Pan/FX record with
// this shape is carried by the parser and has no audible effect to project. Measured on TP's whole archive
// (2026-11-14): 6 pitch oscillators, all this shape, and no pan/FX record at all - the reason the import's
// "not sounded" note names the measured fact rather than an unmeasured unit.
[[nodiscard]] bool oscillatorIsUnity(const GcOscillator& oscillator) noexcept;

struct GcKeyRegion {
  std::uint8_t baseKey = 0;
  std::vector<GcVelocityRegion> velocities;
};

// ONE DRUM-KEY ENTRY of a v2 percussion instrument (the `Perc` table points at a `Pmap` record per key).
// Layout measured 2026-11-14 on TP Z2Sound.baa, then re-measured over all 3,859 Pmap records the same day: the
// record is "Pmap" +0x00, the entry's volume scalar f32 at +0x04, a PITCH MULTIPLIER f32 at +0x08 (a frequency
// ratio, e.g. 0.7937 = four semitones down, 1.4983 = seven up; 125 of 3,859 records are not 1.0), and the wave id
// in the LOW u16 of the +0x1C word (the high half is not the wave system; see the parser's decompiled note). The
// key is the Perc table slot index. Both scalars are projected (volume into the region, pitch into the engine's
// playback step); the table's velocity fields are not.
struct GcPercussionKey {
  int key = 0;
  int waveSystemId = 0;
  int waveId = 0;
  double volume = 1.0;
  double pitch = 1.0;
  // The key's PAN from the Pmap byte at +0x0C, a 0..127 value with 64 at centre (measured: 3,755 of TP's 3,859
  // records are exactly 64); normalised here to -1..1 for the hub region. Jasper's VGMTrans fork names this field.
  double pan = 0.0;
};

struct GcInstrument {
  int program = 0;
  bool percussion = false;
  float pitch = 1.0F;
  float volume = 1.0F;
  std::vector<GcKeyRegion> keyRegions;
  // v2 percussion key map, one entry per drum key that has a Pmap record (empty for melodic instruments).
  std::vector<GcPercussionKey> drumKeys;
  // THE JAS OSCILLATOR/ENVELOPE TABLES (OSCT/ENVT for v2, the INST oscillator pointers for v1). Empty when the
  // bank states none for this instrument (every percussion instrument).
  std::vector<GcOscillator> oscillators;
  // The volume oscillator's envelope fitted to ADSR seconds (fitVolumeEnvelope). `valid=false` when there is no
  // volume oscillator; the importer then leaves the hub's default ADSR lane in place and says so.
  GcAdsr envelope;
};

struct GcBank {
  int id = 0;
  // THE WAVE BANK THIS BANK BELONGS TO, from the BAA's `bnk ` command (its first argument). JAudio's own
  // documentation for Twilight Princess states the units: wave bank 0 = sound effects, wave bank 1 = music
  // samples. A bank's instruments resolve their wave IDs against THIS wave bank - the region's local wsysId is
  // not a global wave-system id (it is 0 in every TP region), which is why ignoring this field made music
  // instruments resolve against the sound-effect wave archives.
  int waveBankId = 0;
  std::string layout;         // "v1" or "v2"
  std::vector<GcInstrument> instruments;
};

struct GcAudioArchive {
  std::vector<GcBank> banks;
  std::vector<GcWave> waves;               // every wave of every wave system, flattened
  std::vector<std::string> waveArchives;   // the `.aw` names the wave systems name, in first-seen order
  std::vector<std::string> notProjected;   // named import-report lines for the parts this module does not carry
};

// Decode a `.baa` audio archive: chunk table, every wave system's waves, every bank's instruments.
[[nodiscard]] Result<GcAudioArchive> parseAudioArchive(std::span<const std::uint8_t> bytes);

// GC ADPCM4 -> PCM (16 samples per 9-byte frame; history carried across frames).
[[nodiscard]] Result<std::vector<std::int16_t>> decodeAdpcm4(std::span<const std::uint8_t> frames);

// One wave's PCM out of its `.aw` archive bytes. Refuses by name when the wave's range is outside the
// archive or the wave's format is not GC ADPCM4.
[[nodiscard]] Result<std::vector<std::int16_t>> decodeWave(const GcWave& wave,
                                                           std::span<const std::uint8_t> archiveBytes);

// The wave a velocity region selects. The game's own wave id is tried first (the C-DF numbering); when a
// corpus does not list that id (the Collector's Edition shells index waves positionally) the region's id
// is used as the wave-group index. Returns nullptr when neither resolves; the caller reports the miss.
[[nodiscard]] const GcWave* resolveWave(const GcAudioArchive& archive, int wsysId, int waveId);

}  // namespace akseq::codec::gc
