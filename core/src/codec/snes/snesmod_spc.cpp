// Akao Sequencer -- SNESMOD (Impulse Tracker -> SPC700) reader.
//
// The decoder walks the module's packed pattern rows on the driver's own tick grid.  It follows the
// upstream `sm_spc.asm` channel state machine closely enough to reproduce the facts the hub and the
// playback bridge need: note timing, the software volume envelope/fade (whose product is the driver's
// 7-bit GAIN value), the per-tick volume/pan rewrite, hardware ADSR commands (the smconv2 M/Z extension),
// the S-DSP echo state and the Super SNESMod ZMODE / wavetable flags.  The source bytes of every
// tracker effect stay on the event stream; no AKAO opcode is invented here.
#include "akseq/codec/snes/snesmod_spc.h"

#include "akseq/codec/snes/akao_snes_v1.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::codec::snes {
namespace {

using akao::Category;
using akao::Event;
using akao::Sequence;
using akao::Track;

constexpr std::size_t kAramSize = 0x10000u;
constexpr std::size_t kModuleHeaderBytes = 0x268u;
constexpr std::size_t kModuleDataLimit = 0xFF80u;
constexpr std::size_t kSequenceBytes = 200u;
constexpr std::size_t kPatternSlots = 64u;
constexpr std::size_t kSnesModDriverStart = 0x0380u;
constexpr std::size_t kSnesModDriverSearchEnd = 0x6000u;
constexpr std::int32_t kMaxDecodeTicks = 3000000;
constexpr int kMaxDecodeRows = 2000000;

// The module header field offsets (`sm_spc.asm` MOD_*).
constexpr std::size_t kModInitialVolume = 0x00u;
constexpr std::size_t kModInitialTempo = 0x01u;
constexpr std::size_t kModInitialSpeed = 0x02u;
constexpr std::size_t kModChannelVolume = 0x03u;
constexpr std::size_t kModChannelPan = 0x0Bu;
constexpr std::size_t kModEchoVolL = 0x13u;
constexpr std::size_t kModEchoVolR = 0x14u;
constexpr std::size_t kModEchoDelay = 0x15u;
constexpr std::size_t kModEchoFeedback = 0x16u;
constexpr std::size_t kModEchoFir = 0x17u;
constexpr std::size_t kModEchoOn = 0x1Fu;
constexpr std::size_t kModSequence = 0x20u;
constexpr std::size_t kModPatternLow = 0xE8u;
constexpr std::size_t kModPatternHigh = 0x128u;
constexpr std::size_t kModInstrumentLow = 0x168u;
constexpr std::size_t kModInstrumentHigh = 0x1A8u;
constexpr std::size_t kModSampleLow = 0x1E8u;
constexpr std::size_t kModSampleHigh = 0x228u;

constexpr std::uint32_t kDriverDefaultSdspMainVolume = 0x50u;

struct PatternCell {
  bool present = false;
  std::uint8_t flagsLow = 0;
  bool hasNote = false;
  bool hasInstr = false;
  bool hasVcmd = false;
  bool hasCmd = false;
  std::uint8_t note = 0;
  std::uint8_t instr = 0;
  std::uint8_t vcmd = 0;
  std::uint8_t cmd = 0;
  std::uint8_t param = 0;
};

struct PatternRow {
  std::uint8_t hint = 0;
  std::uint8_t update = 0;
  std::array<PatternCell, static_cast<std::size_t>(kSnesModChannels)> cells{};
};

struct Pattern {
  bool valid = false;
  int rows = 0;
  std::vector<PatternRow> data;
};

[[nodiscard]] std::uint16_t rd16Le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

[[nodiscard]] std::uint16_t modulePointer(const std::uint8_t* aram, std::size_t base, std::size_t lowOffset,
                                          std::size_t highOffset, std::size_t index) noexcept {
  return static_cast<std::uint16_t>(
      aram[base + lowOffset + index] | (static_cast<std::uint16_t>(aram[base + highOffset + index]) << 8));
}

// The classic pattern row format (`sm_spc.asm` Module_ReadPattern) starts with a hint byte and then an
// update-bits byte.  Newer SuperNoFX drivers start directly with the update-bits byte: their
// Module_ReadPattern is the same routine except for `mov y, #0` instead of `mov y, #1` and the missing
// hint read.  A hint-reader parsing a hint-free module treats the first update byte as a skipped hint,
// shifts every channel mask by one byte and turns valid notes/effects into noise.  The driver's own
// machine-code signature decides the layout, because both layouts can pass a permissive structural parse.
[[nodiscard]] bool usesHintFreePatterns(const std::uint8_t* aram, std::size_t aramSize) noexcept {
  constexpr std::uint8_t kNoHintReader[] = {0x8Du, 0x00u, 0xF7u, 0x1Fu, 0xFCu, 0xC4u};
  return std::search(aram, aram + aramSize, kNoHintReader,
                     kNoHintReader + sizeof(kNoHintReader)) != aram + aramSize;
}

// Each row then carries a mask byte per set channel whose HIGH nibble says which fields are newly read
// and whose LOW nibble says which fields are active this row.  A low bit with no high bit reuses the
// channel's previous value.
[[nodiscard]] bool parsePattern(const std::uint8_t* aram, std::size_t aramSize, std::size_t ptr,
                                bool hasHint, Pattern* out) noexcept {
  if (out == nullptr) return false;
  *out = Pattern{};
  if (ptr < 0x200u || ptr >= kModuleDataLimit || ptr >= aramSize) return false;
  const int rows = static_cast<int>(aram[ptr]) + 1;
  if (rows < 1 || rows > 256) return false;
  std::size_t pos = ptr + 1u;
  out->rows = rows;
  out->data.reserve(static_cast<std::size_t>(rows));
  for (int rowIndex = 0; rowIndex < rows; ++rowIndex) {
    PatternRow row;
    if (hasHint) {
      if (pos + 2u > aramSize || pos + 2u > kModuleDataLimit) return false;
      row.hint = aram[pos++];
    } else if (pos + 1u > aramSize || pos + 1u > kModuleDataLimit) {
      return false;
    }
    row.update = aram[pos++];
    for (int ch = 0; ch < kSnesModChannels; ++ch) {
      if ((row.update & (1u << ch)) == 0u) continue;
      if (pos + 1u > aramSize || pos + 1u > kModuleDataLimit) return false;
      const std::uint8_t mask = aram[pos++];
      PatternCell& cell = row.cells[static_cast<std::size_t>(ch)];
      cell.present = true;
      cell.flagsLow = static_cast<std::uint8_t>(mask & 0x0Fu);
      cell.hasNote = (mask & 0x10u) != 0u;
      cell.hasInstr = (mask & 0x20u) != 0u;
      cell.hasVcmd = (mask & 0x40u) != 0u;
      cell.hasCmd = (mask & 0x80u) != 0u;
      const int reads = (cell.hasNote ? 1 : 0) + (cell.hasInstr ? 1 : 0) + (cell.hasVcmd ? 1 : 0) +
                        (cell.hasCmd ? 2 : 0);
      if (pos + static_cast<std::size_t>(reads) > aramSize ||
          pos + static_cast<std::size_t>(reads) > kModuleDataLimit) {
        return false;
      }
      if (cell.hasNote) cell.note = aram[pos++];
      if (cell.hasInstr) cell.instr = aram[pos++];
      if (cell.hasVcmd) cell.vcmd = aram[pos++];
      if (cell.hasCmd) {
        cell.cmd = aram[pos++];
        cell.param = aram[pos++];
      }
    }
    out->data.push_back(row);
  }
  out->valid = true;
  return true;
}

// A structural check strong enough to reject random data: header scalars, a terminated sequence naming at
// least one pattern, every present pattern/instrument/sample pointer in range, every present pattern
// parsed to its end and at least one playable sample.  No driver opcode is needed for the strongest
// part of this check - the packed row grammar is itself a signature.
// Returns the number of playable patterns the sequence references (0 = not a valid header).  The
// count is also the discriminator when the driver relocated the module: packed data eight bytes
// before the true header can satisfy every structural check with only a stray referenced pattern,
// while the true header references its whole pattern list.
[[nodiscard]] int moduleHeaderScore(const std::uint8_t* aram, std::size_t aramSize, std::size_t base,
                                    bool hasHint) {
  if (base < 0x200u || base + kModuleHeaderBytes > aramSize || base + kModuleHeaderBytes > kModuleDataLimit) {
    return 0;
  }
  if (aram[base + kModInitialVolume] > 128u || aram[base + kModInitialTempo] == 0u ||
      aram[base + kModInitialSpeed] == 0u) {
    return 0;
  }
  bool patternRef = false;
  bool terminator = false;
  std::array<bool, kPatternSlots> referencedPattern{};
  for (std::size_t i = 0; i < kSequenceBytes; ++i) {
    const std::uint8_t v = aram[base + kModSequence + i];
    if (v == 254u) continue;
    if (v == 255u) {
      terminator = true;
      break;
    }
    if (v >= kPatternSlots) return 0;
    patternRef = true;
    referencedPattern[v] = true;
  }
  if (!patternRef || !terminator) return 0;
  int presentPatterns = 0;
  std::array<bool, kPatternSlots> validPattern{};
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(aram, base, kModPatternLow, kModPatternHigh, i);
    if (ptr == 0xFFFFu) continue;
    Pattern parsed;
    if (!parsePattern(aram, aramSize, ptr, hasHint, &parsed)) return 0;
    validPattern[i] = true;
    ++presentPatterns;
  }
  if (presentPatterns == 0) return 0;
  // A converter build may sit eight bytes after another byte pattern that satisfies the loose header
  // checks (never the sequence checks).  The packed sequence is authoritative: at least one pattern it
  // names must resolve to a parsed pattern.  Without this, a false header just before the real module
  // passed the "some pattern exists" test, decoded to zero notes, and the song rendered silence.
  int referencedValidPatterns = 0;
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    if (referencedPattern[i] && validPattern[i]) ++referencedValidPatterns;
  }
  // An unassigned pattern slot (pointer 0xFFFF) used by the playlist is an empty/skipped pattern; what
  // must exist is at least one playable referenced pattern.  Rejecting a false header whose only
  // referenced slot is unassigned fixes the zero-note scan, while songs such as bmvict that playlist a
  // missing trailing slot keep playing their real patterns.
  if (referencedValidPatterns == 0) return 0;
  int presentSamples = 0;
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(aram, base, kModSampleLow, kModSampleHigh, i);
    if (ptr == 0xFFFFu) continue;
    if (ptr < 0x200u || ptr + 6u > kModuleDataLimit || ptr + 6u > aramSize) return 0;
    if (aram[ptr] > 64u || aram[ptr + 1u] > 64u) return 0;
    ++presentSamples;
  }
  if (presentSamples == 0) return 0;
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(aram, base, kModInstrumentLow, kModInstrumentHigh, i);
    if (ptr == 0xFFFFu) continue;
    if (ptr < 0x200u || ptr + 5u > kModuleDataLimit || ptr + 5u > aramSize) return 0;
    const std::uint8_t envLen = aram[ptr + 4u];
    if (envLen != 0u) {
      if ((envLen & 0x03u) != 0u || ptr + 5u + envLen > kModuleDataLimit ||
          ptr + 5u + envLen > aramSize) {
            return 0;
      }
    }
  }
  return referencedValidPatterns;
}

[[nodiscard]] bool parseInstrument(const std::uint8_t* aram, std::size_t aramSize, std::uint16_t ptr,
                                   SnesModInstrument* out) {
  *out = SnesModInstrument{};
  if (ptr == 0xFFFFu) return true;
  if (ptr < 0x200u || ptr + 5u > kModuleDataLimit || ptr + 5u > aramSize) return false;
  SnesModInstrument ins;
  ins.present = true;
  ins.sourceAram = ptr;
  ins.fadeout = aram[ptr];
  ins.sampleIndex = aram[ptr + 1u];
  ins.globalVolume = aram[ptr + 2u];
  const std::uint8_t rawPan = aram[ptr + 3u];
  ins.setPanEnabled = (rawPan & 0x80u) == 0u;
  ins.pan = static_cast<std::uint8_t>(std::min<unsigned>(rawPan & 0x7Fu, 64u));
  const std::uint8_t envLen = aram[ptr + 4u];
  if (envLen != 0u) {
    if ((envLen & 0x03u) != 0u || ptr + 5u + envLen > kModuleDataLimit ||
        ptr + 5u + envLen > aramSize) {
      return false;
    }
    ins.sustain = aram[ptr + 5u];
    ins.loopStart = aram[ptr + 6u];
    ins.loopEnd = aram[ptr + 7u];
    const std::size_t nodeCount = static_cast<std::size_t>(envLen) / 4u;
    ins.envelope.reserve(nodeCount);
    for (std::size_t n = 0; n < nodeCount; ++n) {
      SnesModEnvelopeNode node;
      const std::size_t at = ptr + 8u + n * 4u;
      node.level = static_cast<std::uint8_t>(std::min<unsigned>(aram[at], 64u));
      node.duration = aram[at + 1u];
      node.delta = static_cast<std::int16_t>(rd16Le(aram + at + 2u));
      ins.envelope.push_back(node);
    }
  }
  *out = std::move(ins);
  return true;
}

[[nodiscard]] bool parseSample(const std::uint8_t* aram, std::size_t aramSize, std::uint16_t ptr,
                               SnesModSample* out) {
  *out = SnesModSample{};
  if (ptr == 0xFFFFu) return true;
  if (ptr < 0x200u || ptr + 6u > kModuleDataLimit || ptr + 6u > aramSize) return false;
  SnesModSample sample;
  sample.present = true;
  sample.sourceAram = ptr;
  sample.defaultVolume = static_cast<std::uint8_t>(std::min<unsigned>(aram[ptr], 64u));
  sample.globalVolume = static_cast<std::uint8_t>(std::min<unsigned>(aram[ptr + 1u], 64u));
  sample.pitchBase = static_cast<std::int16_t>(rd16Le(aram + ptr + 2u));
  sample.directoryIndex = aram[ptr + 4u];
  const std::uint8_t rawPan = aram[ptr + 5u];
  sample.setPanEnabled = (rawPan & 0x80u) == 0u;
  sample.pan = static_cast<std::uint8_t>(std::min<unsigned>(rawPan & 0x7Fu, 64u));
  *out = sample;
  return true;
}

[[nodiscard]] Event controlEvent(std::int32_t tick, std::uint8_t opcode, const char* mnemonic,
                                 std::initializer_list<std::uint8_t> raw) {
  Event e;
  e.tick = tick;
  e.opcode = opcode;
  e.category = Category::Control;
  e.mnemonic = mnemonic;
  e.operandBytes = static_cast<std::uint8_t>(std::min<std::size_t>(raw.size(), 3u));
  std::size_t i = 0;
  for (std::uint8_t v : raw) {
    if (i < 3u) e.raw[i++] = v;
  }
  if (e.operandBytes == 1u) {
    e.operand = e.raw[0];
    e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
  } else if (e.operandBytes >= 2u) {
    e.operand = static_cast<std::int32_t>(e.raw[0]) |
                (static_cast<std::int32_t>(e.raw[1]) << 8);
    e.signedOperand = static_cast<std::int16_t>(e.operand & 0xFFFF);
  }
  return e;
}

[[nodiscard]] Event effectEvent(std::int32_t tick, std::uint8_t opcode, const char* mnemonic,
                                std::initializer_list<std::uint8_t> raw) {
  return controlEvent(tick, opcode, mnemonic, raw);
}

[[nodiscard]] Event noteEvent(std::int32_t tick, int itNote, std::uint8_t opcode) {
  Event e;
  e.tick = tick;
  e.opcode = opcode;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.operandBytes = 1;
  e.raw[0] = static_cast<std::uint8_t>(itNote);
  e.operand = itNote;
  e.key = itNote + kSnesModNoteModelKeyOffset;
  e.velocity = 0;  // tracker notes have no velocity byte; the channel Volume lane carries the level
  return e;
}

[[nodiscard]] Event tempoEvent(std::int32_t tick, std::uint8_t tempo) {
  Event e;
  e.tick = tick;
  e.opcode = 0xE8u;
  e.category = Category::Tempo;
  e.mnemonic = "Tempo";
  e.operandBytes = 1;
  e.raw[0] = tempo;
  e.operand = tempo;
  return e;
}

[[nodiscard]] Event endEvent(std::int32_t tick) {
  Event e;
  e.tick = tick;
  e.opcode = 0xA0u;
  e.category = Category::End;
  e.mnemonic = "End";
  return e;
}

// The driver's 7-bit GAIN result from the V * CV * SV * GV * VEV * FADE * module-volume chain
// (`Channel_ProcessAudio`, sm_spc.asm lines 1398-1455).  Each factor is the exact byte the driver feeds
// to MUL YA; the high byte of the 8.8 product is carried into the next multiply.
[[nodiscard]] int snesModGain7(int channelVolume, int channelVolumeScale, int sampleGlobalVolume,
                               int instrumentGlobalVolume, int moduleGlobalVolume, int envelope255,
                               int fade255, int moduleVolume255) noexcept {
  int cur = std::clamp(channelVolume * 4, 0, 255);
  const auto multiply = [&cur](int factor) {
    cur = (cur * factor) >> 8;
  };
  if (channelVolumeScale * 4 <= 255) multiply(channelVolumeScale * 4);
  if (sampleGlobalVolume * 4 <= 255) multiply(sampleGlobalVolume * 4);
  if (instrumentGlobalVolume * 2 <= 255) multiply(instrumentGlobalVolume * 2);
  if (moduleGlobalVolume * 2 <= 255) multiply(moduleGlobalVolume * 2);
  multiply(std::clamp(envelope255, 0, 255));
  multiply(std::clamp(fade255, 0, 255));
  multiply(std::clamp(moduleVolume255, 0, 255));
  return std::clamp((cur >> 1) & 0x7F, 0, 127);
}

struct ProbeSearch {
  std::uint32_t numerator = 0;
  std::size_t signatureOffset = 0;
};

[[nodiscard]] ProbeSearch findTimerSignature(std::span<const std::uint8_t> aram) noexcept {
  ProbeSearch out;
  const std::size_t limit = std::min(aram.size(), kSnesModDriverSearchEnd);
  // MOV Y,#$4E / MOV Y,#$50 ; MOV A,#0 ; DIV ; MOV $FA,A.  SPC700 MOV Y,#imm is $8D.
  for (std::size_t i = kSnesModDriverStart; i + 7u <= limit; ++i) {
    if (aram[i] != 0x8Du) continue;
    const std::uint8_t y = aram[i + 1u];
    if (y != 0x4Eu && y != 0x50u) continue;
    if (aram[i + 2u] != 0xE8u || aram[i + 3u] != 0x00u || aram[i + 4u] != 0x9Eu ||
        aram[i + 5u] != 0xC4u || aram[i + 6u] != 0xFAu) {
      continue;
    }
    out.numerator = static_cast<std::uint32_t>(y) << 8;
    out.signatureOffset = i;
    break;
  }
  return out;
}

// The actual Command_Tempo build in the SPC:
// CMP A,#$20 / BCC / CMP A,#floor / BCS / MOV A,#floor / BRA.  SMConv writes unsuffixed
// immediates in decimal, so the supplied source's `cmp a,#80` is decimal 80 = $50; all 48
// corpus drivers encode $50.  Reading the byte from the driver image keeps the decoder tied to
// the sequence's actual clamp, and also accepts a $80 build.
[[nodiscard]] std::uint8_t findTempoFloor(std::span<const std::uint8_t> aram) noexcept {
  const std::size_t limit = std::min(aram.size(), kSnesModDriverSearchEnd);
  for (std::size_t i = kSnesModDriverStart; i + 12u <= limit; ++i) {
    if (aram[i] != 0x68u || aram[i + 1u] != 0x20u || aram[i + 2u] != 0x90u ||
        aram[i + 4u] != 0x68u || aram[i + 6u] != 0xB0u || aram[i + 8u] != 0xE8u ||
        aram[i + 9u] != aram[i + 5u]) {
      continue;
    }
    const std::uint8_t floor = aram[i + 5u];
    if (floor == 0x50u || floor == 0x80u) return floor;
  }
  return 0x80u;
}

struct DecChannel {
  // Persistent pattern fields.
  std::uint8_t patNote = 0;
  std::uint8_t patInstr = 0;
  std::uint8_t patVcmd = 0;
  std::uint8_t patCmd = 0;
  std::uint8_t patParam = 0;
  std::uint8_t flags = 0;  // bit0 note, bit1 instrument, bit2 volume column, bit3 effect

  // Driver channel state.
  bool everStarted = false;
  bool noteActive = false;
  std::int32_t noteStartTick = 0;
  std::size_t noteEventIndex = 0;
  int noteBasePitch64 = 0;
  // Gxy: the driver updates ch_note to the row's target while leaving ch_pitch on the sounding note;
  // Command_Glissando then walks ch_pitch toward this target on the row's non-zero ticks.
  int pitch64 = 0;
  int glissTargetPitch64 = 0;
  // TRANSIENT pitch offset for this tick (vibrato Hxy/Kxy and arpeggio Jxy).  The driver copies
  // ch_pitch into t_pitch every tick and lets the LFO commands modify only t_pitch, so these offsets
  // must never accumulate into pitch64: pitch64 is the persistent pitch (note + E/F/G slides).
  int tickPitchOffset64 = 0;
  // Command memory (sm_spc.asm Channel_ProcessCommandMemory).  Single-param commands recall the last
  // non-zero parameter when they receive 0 (E/F share one cell, G and J their own); Hxy/Kxy's vibrato
  // parameters use a nibble memory whose zero nibbles are filled from the previous value.
  std::uint8_t memPitchSlide = 0;
  std::uint8_t memGliss = 0;
  std::uint8_t memVibrato = 0;
  std::uint8_t memArpeggio = 0;
  std::uint8_t memVolSlide = 0;
  std::uint8_t memS = 0;
  std::uint8_t memQ = 0;
  // Vibrato oscillator state (ch_cmem = phase shared with arpeggio; ch_env_vib = S3x waveform;
  // ch_vib_wav = the driver's waveform history byte).
  std::uint8_t cmem = 0;
  std::uint8_t vibWave = 0;
  std::uint8_t vibWaveState = 0;
  int currentInstrument = -1;
  int currentSample = -1;
  int soundingNote = -1;  // last note-on pitch, retained across Qxy retriggers
  int lastEmittedProgram = -1;
  int volume = 0;       // ch_volume: sample default volume / volume column / volume slide, 0..64
  int cvolume = 0;      // ch_cvolume: module channel volume / Mxx / Nxy, 0..64
  int panning = 32;     // 0..64
  int fadeout = 255;
  int envNode = 0;      // byte offset into the envelope node list (0, 4, 8, ...)
  int envTick = 0;
  int envY = 0;         // signed 8.8 level (level * 256 + fraction)
  bool keyOn = false;
  bool fade = false;
  bool muted = false;  // S92/S93: CF_MUTE zeroes this channel's output without stopping its envelope
  bool surround = false;
  bool hardwareAdsr = false;
  std::uint8_t adsr1 = 0;
  std::uint8_t adsr2 = 0;
  std::uint8_t zMode = 0;
  bool delayNotePending = false;
  int delayNoteTicks = 0;
  int delayNotePitch = 0;
  int delayNoteInstrument = -1;

  // Last emitted lane values.
  int lastEmittedVolume = -1;
  int lastEmittedPan = -1;
  int lastEmittedTuning = 0;
  bool tuningEmitted = false;
  bool lastEchoOn = false;
  bool echoing = false;
};

// The Super SNESMOD driver's quarter-wave "fine sine" table (IT_FineSineData, sm_spc.asm), 128
// unsigned entries 0..64.  The vibrato routine at Command_Vibrato indexes it by the 8-bit phase in
// ch_cmem (positive half) and by its history byte in the negative half.
constexpr std::uint8_t kSnesModFineSine[128] = {
    0,  2,  3,  5,  6,  8,  9,  11, 12, 14, 16, 17, 19, 20, 22, 23,
    24, 26, 27, 29, 30, 32, 33, 34, 36, 37, 38, 39, 41, 42, 43, 44,
    45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 56, 57, 58, 59,
    59, 60, 60, 61, 61, 62, 62, 62, 63, 63, 63, 64, 64, 64, 64, 64,
    64, 64, 64, 64, 64, 64, 63, 63, 63, 62, 62, 62, 61, 61, 60, 60,
    59, 59, 58, 57, 56, 56, 55, 54, 53, 52, 51, 50, 49, 48, 47, 46,
    45, 44, 43, 42, 41, 39, 38, 37, 36, 34, 33, 32, 30, 29, 27, 26,
    24, 23, 22, 20, 19, 17, 16, 14, 12, 11, 9,  8,  6,  5,  3,  2};

std::uint8_t snesModMergeDoubleMemory(std::uint8_t memory, std::uint8_t param) noexcept {
  std::uint8_t merged = memory;
  if ((param & 0xF0u) != 0u) merged = static_cast<std::uint8_t>((merged & 0x0Fu) | (param & 0xF0u));
  if ((param & 0x0Fu) != 0u) merged = static_cast<std::uint8_t>((merged & 0xF0u) | (param & 0x0Fu));
  return merged;
}

// One tick of Super SNESMOD's Command_Vibrato waveform.  Returns the signed wave value (the same
// `a` the SPC700 code feeds to MUL YA) and advances ch_cmem/ch_vib_wav exactly as the driver does.
// The quirks are deliberate: the driver's negative sine half steps the history byte instead of the
// phase, and its square/saw/triangle modes evolve the history byte from the phase test.  A faithful
// port is what makes the app's LFO match the snapshot's own driver.
int snesModVibratoWaveform(DecChannel& c) noexcept {
  const std::uint8_t phase = c.cmem;
  int m1 = static_cast<std::int8_t>(c.vibWaveState);
  int a = 0;
  const auto store = [&](int value) {
    c.vibWaveState = static_cast<std::uint8_t>(value & 0xFF);
  };
  switch (c.vibWave) {
    case 1: {  // ramp down
      if (phase == 0u) m1 = 0x40;
      if ((m1 & 0xFF) == 0xBF) m1 = 0x40;
      --m1;
      a = m1;
      store(a);
      break;
    }
    case 2: {  // square
      a = phase >= 0x80u ? 0x00 : 0x40;
      store(a);
      break;
    }
    case 4: {  // triangle
      if (phase >= 0xC0u) {
        ++m1;
      } else if (phase >= 0x40u) {
        --m1;
      } else {
        m1 = phase >= 0x80u ? 0x00 : 0x40;
      }
      a = m1;
      store(a);
      break;
    }
    case 6: {  // square 2
      if (phase >= 0xC0u) m1 = 0x40;
      else if (phase >= 0x80u) m1 = 0x00;
      else if (phase >= 0x40u) m1 = 0x40;
      else m1 = 0x00;
      a = m1;
      store(a);
      break;
    }
    default: {  // sine (0) — and the driver falls through to here for any unassigned mode
      if (phase == 0x80u) m1 = 0;
      if (phase >= 0x80u) {
        const int index = m1 & 0xFF;
        const int value = index < 128 ? kSnesModFineSine[index] : 0;
        ++m1;
        a = -value;
        store(m1);
      } else {
        a = kSnesModFineSine[phase];
        store(a);
      }
      break;
    }
  }
  return a;
}

// Runs one tick of Command_Vibrato with the resolved xy parameter: speed is the high nibble (phase
// step = high * 4), depth the low nibble.  The amplitude is (|wave| * depth) >> 4 in 1/64-semitone
// units (t_pitch units), added to or subtracted from the transient offset.
void snesModApplyVibrato(DecChannel& c, std::uint8_t param) noexcept {
  const int depth = param & 0x0F;
  c.cmem = static_cast<std::uint8_t>(c.cmem + (((param >> 2) & 0x3Cu) & 0xFF));
  const int wave = snesModVibratoWaveform(c);
  const int magnitude = wave >= 0 ? wave : -wave;
  const int amount = (magnitude * depth) >> 4;
  if (wave >= 0) {
    c.tickPitchOffset64 += amount;
  } else {
    c.tickPitchOffset64 -= amount;
  }
}

[[nodiscard]] int clampVolume(int value) noexcept { return std::clamp(value, 0, 64); }

}  // namespace

const char* snesModVariantName(SnesModVariant variant) noexcept {
  switch (variant) {
    case SnesModVariant::SnesMod: return "SNESMOD";
    case SnesModVariant::Celes: return "Celes SNESMOD";
    case SnesModVariant::PitchMod: return "SNESMOD Pitchmod";
    case SnesModVariant::SuperNoFx: return "Super SNESMOD NoFX";
    case SnesModVariant::Unknown: return "unknown SNESMOD variant";
  }
  return "unknown SNESMOD variant";
}

double snesModBpmFor(std::uint8_t tempo, std::uint32_t tickNumerator) noexcept {
  if (tempo == 0u || tickNumerator == 0u) return 0.0;
  std::uint32_t target = tickNumerator / static_cast<std::uint32_t>(tempo);
  // Module_ChangeTempo does `DIV YA,X` then `MOV SPC_TIMER0,A`: only the low byte is written to the
  // timer target register.  A written 0 is the SPC700's 256-clock period.
  target &= 0xFFu;
  if (target == 0u) target = 256u;
  const double tickRate = 8000.0 / static_cast<double>(target);
  return 2.5 * tickRate;  // PPQN 24: BPM = tickRate * 60 / 24
}

std::uint8_t snesModTempoAfterCommand(std::uint8_t tempo, std::uint8_t param,
                                      std::uint8_t floor) noexcept {
  if (param >= 0x20u) return param < floor ? floor : param;
  if (param >= 0x10u) {
    return static_cast<std::uint8_t>(tempo + (param & 0x0Fu));
  }
  const std::uint8_t next = static_cast<std::uint8_t>(tempo - param);
  return next < floor ? floor : next;
}

// Command_RetriggerNote's rnvtable: the high nibble chooses a volume change applied against the
// channel's t_volume when the retrigger fires.  The 6502 arithmetic is exact integer work; 0x6 is
// (volume * 170) >> 8 and 0xE is (volume * 3) >> 1, matching the driver's MUL YA sequences.
[[nodiscard]] std::uint8_t snesModRetriggerVolume(std::uint8_t volume, std::uint8_t param) noexcept {
  int v = volume;
  switch ((param >> 4) & 0x0Fu) {
    case 1: v -= 1; break;
    case 2: v -= 2; break;
    case 3: v -= 4; break;
    case 4: v -= 8; break;
    case 5: v -= 16; break;
    case 6: v = (v * 170) / 256; break;
    case 7: v /= 2; break;
    case 9: v += 1; break;
    case 10: v += 2; break;
    case 11: v += 4; break;
    case 12: v += 8; break;
    case 13: v += 16; break;
    case 14: v = (v * 3) / 2; break;
    case 15: v *= 2; break;
    default: break;
  }
  return static_cast<std::uint8_t>(std::clamp(v, 0, 64));
}

int snesModPitchSlideUnits(std::uint8_t param, int tick) noexcept {
  if (param >= 0xF0u) return tick == 0 ? (param & 0x0Fu) * 4 : 0;
  if (param >= 0xE0u) return tick == 0 ? (param & 0x0Fu) : 0;
  return tick == 0 ? 0 : static_cast<int>(param) * 4;
}

SnesModProbe probeSnesModSpc(std::span<const std::uint8_t> aram,
                             std::span<const std::uint8_t> dsp) {
  SnesModProbe out;
  if (aram.size() < kAramSize) {
    out.reason = "SPC ARAM is shorter than 64 KiB";
    return out;
  }
  const std::uint8_t* a = aram.data();
  const bool hasPatternHints = !usesHintFreePatterns(a, aram.size());
  const ProbeSearch sig = findTimerSignature(aram);
  std::uint16_t base = 0;
  const std::size_t preferred = sig.numerator == kSnesModModifiedTickNumerator ? 0x1AC1u : 0x1A00u;
  const std::size_t alternate = preferred == 0x1AC1u ? 0x1A00u : 0x1AC1u;
  if (moduleHeaderScore(a, aram.size(), preferred, hasPatternHints) > 0) {
    base = static_cast<std::uint16_t>(preferred);
  } else if (moduleHeaderScore(a, aram.size(), alternate, hasPatternHints) > 0) {
    base = static_cast<std::uint16_t>(alternate);
  } else {
    // A converter with a different driver build may place the module elsewhere; the packed module itself
    // is the signature, so scan the data region rather than hard-coding a second address.  Pick the
    // header whose referenced pattern list is most completely playable: the relocated driver's module
    // often sits eight bytes after packed bytes that satisfy a loose structural check.
    int bestScore = 0;
    for (std::size_t candidate = 0x1000u; candidate + kModuleHeaderBytes <= kModuleDataLimit; ++candidate) {
      if (a[candidate] > 128u || a[candidate + 1u] == 0u || a[candidate + 2u] == 0u) continue;
      const int score = moduleHeaderScore(a, aram.size(), candidate, hasPatternHints);
      if (score > bestScore) {
        bestScore = score;
        base = static_cast<std::uint16_t>(candidate);
      }
    }
  }
  if (base == 0u) {
    out.reason = "no SNESMOD module header found in ARAM";
    return out;
  }
  out.isSnesMod = true;
  out.moduleAram = base;
  out.driverAram = static_cast<std::uint16_t>(sig.signatureOffset != 0u ? kSnesModDriverStart : 0u);
  out.tickNumerator = sig.numerator != 0u ? sig.numerator : kSnesModUpstreamTickNumerator;
  out.tempoFloor = findTempoFloor(aram);
  if (sig.numerator == kSnesModModifiedTickNumerator) {
    out.variant = SnesModVariant::SuperNoFx;
  } else if (sig.numerator == kSnesModUpstreamTickNumerator) {
    out.variant = SnesModVariant::SnesMod;
  } else {
    out.variant = SnesModVariant::Unknown;
    out.reason = "driver timer signature absent; module structure identified";
  }
  out.directoryPage = 2u;
  if (dsp.size() > 0x5Du) {
    const std::uint8_t page = dsp[0x5Du];
    if (page != 0u && static_cast<std::size_t>(page) * 0x100u < kAramSize) out.directoryPage = page;
  }
  return out;
}

base::Result<SnesModSong> decodeSnesModAram(std::span<const std::uint8_t> aram,
                                            const SnesModProbe& suppliedProbe) {
  SnesModProbe probe = suppliedProbe;
  if (!probe.isSnesMod) probe = probeSnesModSpc(aram, {});
  if (!probe.isSnesMod) {
    return {SnesModSong{}, base::Error{base::Code::BadSignature,
                                       "not a SNESMOD SPC: " + probe.reason, 0}};
  }
  if (aram.size() < kAramSize) {
    return {SnesModSong{}, base::Error{base::Code::TooSmall, "SPC ARAM is shorter than 64 KiB", 0}};
  }
  const std::uint8_t* a = aram.data();
  const std::size_t base = probe.moduleAram;
  const bool hasPatternHints = !usesHintFreePatterns(a, aram.size());
  if (base + kModuleHeaderBytes > aram.size() ||
      moduleHeaderScore(a, aram.size(), base, hasPatternHints) == 0) {
    return {SnesModSong{}, base::Error{base::Code::CorruptHeader,
                                       "SNESMOD module header / pattern tables are invalid", base}};
  }

  SnesModSong song;
  song.probe = probe;
  song.moduleAram = static_cast<std::uint16_t>(base);
  song.initialVolume = a[base + kModInitialVolume];
  song.initialTempo = a[base + kModInitialTempo];
  song.initialSpeed = a[base + kModInitialSpeed];
  for (int ch = 0; ch < kSnesModChannels; ++ch) {
    song.channelVolume[static_cast<std::size_t>(ch)] = a[base + kModChannelVolume + ch];
    song.channelPan[static_cast<std::size_t>(ch)] = a[base + kModChannelPan + ch];
  }

  SnesModEcho headerEcho;
  headerEcho.volumeLeft = static_cast<std::int8_t>(a[base + kModEchoVolL]);
  headerEcho.volumeRight = static_cast<std::int8_t>(a[base + kModEchoVolR]);
  headerEcho.delay = a[base + kModEchoDelay];
  headerEcho.feedback = static_cast<std::int8_t>(a[base + kModEchoFeedback]);
  for (std::size_t i = 0; i < headerEcho.fir.size(); ++i) {
    headerEcho.fir[i] = static_cast<std::int8_t>(a[base + kModEchoFir + i]);
  }
  headerEcho.enableMask = a[base + kModEchoOn];
  song.echo = headerEcho;

  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(a, base, kModInstrumentLow, kModInstrumentHigh, i);
    if (!parseInstrument(a, aram.size(), ptr, &song.instruments[i])) {
      return {SnesModSong{}, base::Error{base::Code::CorruptHeader,
                                         "SNESMOD instrument " + std::to_string(i) + " is out of range",
                                         ptr}};
    }
    const std::uint16_t sptr = modulePointer(a, base, kModSampleLow, kModSampleHigh, i);
    if (!parseSample(a, aram.size(), sptr, &song.samples[i])) {
      return {SnesModSong{}, base::Error{base::Code::CorruptHeader,
                                         "SNESMOD sample " + std::to_string(i) + " is out of range", sptr}};
    }
    // Instrument +1 == 0xFF is the converter's "no sample" sentinel (measured on Sonic 1 Green Hill's
    // unused instrument 3): the instrument row still exists, but it selects no sample.  Decoded notes
    // using it simply have no playable row; this is not a corrupt header.
  }

  std::array<Pattern, kPatternSlots> patterns{};
  std::array<bool, kPatternSlots> patternParsed{};
  const auto patternAt = [&](int index) -> const Pattern* {
    if (index < 0 || index >= static_cast<int>(kPatternSlots)) return nullptr;
    const std::size_t i = static_cast<std::size_t>(index);
    if (!patternParsed[i]) {
      const std::uint16_t ptr = modulePointer(a, base, kModPatternLow, kModPatternHigh, i);
      patternParsed[i] = true;
      if (!parsePattern(a, aram.size(), ptr, hasPatternHints, &patterns[i])) patterns[i].valid = false;
    }
    return patterns[i].valid ? &patterns[i] : nullptr;
  };

  Sequence& seq = song.sequence;
  seq.driver = akao::SourceDriver::SnesMod;
  seq.ppqn = kSnesModModelPpqn;
  seq.snesModTickNumerator = probe.tickNumerator;
  seq.tracks.resize(static_cast<std::size_t>(kSnesModChannels));
  seq.snesEcho = akao::SnesEchoState{};
  seq.snesEcho.present = true;
  seq.snesEcho.delay = static_cast<std::uint8_t>(headerEcho.delay & 0x0Fu);
  seq.snesEcho.feedback = static_cast<std::uint8_t>(headerEcho.feedback);
  seq.snesEcho.volume = static_cast<std::uint8_t>(std::min<int>(
      127, std::max(std::abs(static_cast<int>(headerEcho.volumeLeft)),
                    std::abs(static_cast<int>(headerEcho.volumeRight)))));
  seq.snesEcho.volumeSplit = headerEcho.volumeLeft != headerEcho.volumeRight;
  seq.snesEcho.volumeLeft = headerEcho.volumeLeft;
  seq.snesEcho.volumeRight = headerEcho.volumeRight;
  for (std::size_t i = 0; i < seq.snesEcho.fir.size(); ++i) {
    seq.snesEcho.fir[i] = static_cast<std::uint8_t>(headerEcho.fir[i]);
  }
  seq.snesEcho.routingMask = headerEcho.enableMask;
  seq.snesEcho.enabled = headerEcho.delay != 0u;
  seq.snesEcho.mainVolume = static_cast<std::uint8_t>(kDriverDefaultSdspMainVolume);
  seq.snesEcho.source = "SNESMOD module header";
  seq.tracks[0].events.push_back(tempoEvent(0, song.initialTempo));

  std::array<DecChannel, kSnesModChannels> channels{};
  for (int ch = 0; ch < kSnesModChannels; ++ch) {
    DecChannel& c = channels[static_cast<std::size_t>(ch)];
    const std::uint8_t rawPan = song.channelPan[static_cast<std::size_t>(ch)];
    if (rawPan >= 65u) {
      c.panning = 32;
      c.surround = true;
    } else {
      c.panning = rawPan;
    }
    c.cvolume = std::min<unsigned>(song.channelVolume[static_cast<std::size_t>(ch)], 64u);
  }

  SnesModEcho runtimeEcho = headerEcho;
  bool runtimeEchoEnabled = headerEcho.delay != 0u;
  int moduleGlobalVolume = song.initialVolume;
  int moduleVolume = 255;
  int speed = song.initialSpeed;
  int tempo = song.initialTempo;

  const auto pushTrackEvent = [&](int ch, Event e) {
    Track& track = seq.tracks[static_cast<std::size_t>(ch)];
    if (track.events.size() < akao::kMaxEventsPerTrack) track.events.push_back(e);
  };
  const auto pushAllTracks = [&](std::initializer_list<int> list, const Event& prototype) {
    for (int ch : list) pushTrackEvent(ch, prototype);
  };

  // Initial per-channel state the driver programs at Module_Start: panning and (for the echoed voices)
  // their EON routing.  The pan lane is stated even before a note so the hub track has one truth.
  for (int ch = 0; ch < kSnesModChannels; ++ch) {
    const DecChannel& c = channels[static_cast<std::size_t>(ch)];
    pushTrackEvent(ch, controlEvent(0, 0xAAu, "Pan", {static_cast<std::uint8_t>(std::min(127, c.panning * 2))}));
    const bool echoOn = (headerEcho.enableMask & (1u << ch)) != 0u;
    channels[static_cast<std::size_t>(ch)].lastEchoOn = echoOn;
    channels[static_cast<std::size_t>(ch)].echoing = echoOn;
    pushTrackEvent(ch, controlEvent(0, 0xC2u, echoOn ? "EchoOn" : "EchoOff", {static_cast<std::uint8_t>(echoOn ? 1 : 0)}));
  }
  pushTrackEvent(0, controlEvent(0, 0xC4u, "EchoRouting", {headerEcho.enableMask}));

  // Emit the runtime echo parameter events where the song changes them.  The model also keeps the final
  // register state in `sequence.snesEcho`, so a consumer that does not replay the controls still sees it.
  const auto updateEchoVolume = [&](int tick, std::int8_t left, std::int8_t right) {
    runtimeEcho.volumeLeft = left;
    runtimeEcho.volumeRight = right;
    seq.snesEcho.volumeLeft = left;
    seq.snesEcho.volumeRight = right;
    seq.snesEcho.volumeSplit = left != right;
    seq.snesEcho.volume = static_cast<std::uint8_t>(
        std::min<int>(127, std::max(std::abs(static_cast<int>(left)), std::abs(static_cast<int>(right)))));
    pushTrackEvent(0, controlEvent(tick, 0xC5u, "EchoVolume",
                                   {static_cast<std::uint8_t>(left), static_cast<std::uint8_t>(right)}));
  };
  const auto updateEchoFeedback = [&](int tick, std::int8_t feedback) {
    runtimeEcho.feedback = feedback;
    seq.snesEcho.feedback = static_cast<std::uint8_t>(feedback);
    pushTrackEvent(0, controlEvent(tick, 0xC6u, "EchoFeedback", {static_cast<std::uint8_t>(feedback)}));
  };
  const auto updateEchoDelay = [&](int tick, std::uint8_t delay) {
    runtimeEcho.delay = static_cast<std::uint8_t>(delay & 0x0Fu);
    seq.snesEcho.delay = runtimeEcho.delay;
    seq.snesEcho.enabled = runtimeEchoEnabled;
    pushTrackEvent(0, controlEvent(tick, 0xC7u, "EchoDelay", {runtimeEcho.delay}));
  };
  const auto updateEchoRouting = [&](int tick, std::uint8_t mask) {
    runtimeEcho.enableMask = mask;
    seq.snesEcho.routingMask = mask;
    pushTrackEvent(0, controlEvent(tick, 0xC4u, "EchoRouting", {mask}));
    for (int ch = 0; ch < kSnesModChannels; ++ch) {
      const bool on = (mask & (1u << ch)) != 0u;
      DecChannel& c = channels[static_cast<std::size_t>(ch)];
      if (c.lastEchoOn == on && c.echoing) continue;
      c.lastEchoOn = on;
      c.echoing = on;
      pushTrackEvent(ch, controlEvent(tick, on ? 0xC2u : 0xC3u, on ? "EchoOn" : "EchoOff",
                                      {static_cast<std::uint8_t>(on ? 1 : 0)}));
    }
  };
  const auto updateEchoEnable = [&](int tick, bool enabled) {
    runtimeEchoEnabled = enabled;
    seq.snesEcho.enabled = enabled;
    pushTrackEvent(0, controlEvent(tick, 0xC1u, "EchoEnable", {static_cast<std::uint8_t>(enabled ? 1 : 0)}));
  };

  // Apply the driver's volume-slide nibble law (`DoVolumeSlide`).
  const auto volumeSlide = [](int current, int maxValue, std::uint8_t param, int tick) {
    const int low = param & 0x0Fu;
    const int high = (param >> 4) & 0x0Fu;
    if (low == 0) {
      if (high == 0) return current;
      if (high == 0x0F) return std::min(maxValue, current + high);
      if (tick == 0) return current;
      return std::min(maxValue, current + high);
    }
    if (high == 0) {
      if (low == 0x0F) return std::max(0, current - low);
      if (tick == 0) return current;
      return std::max(0, current - low);
    }
    if (low == 0x0F) {
      if (tick != 0) return current;
      return std::min(maxValue, current + high);
    }
    if (high == 0x0F) {
      if (tick != 0) return current;
      return std::max(0, current - low);
    }
    return current;
  };

  int position = 0;
  int row = 0;
  int tick = 0;
  int tickInRow = 0;
  int rowTicks = speed;
  int pendingJump = -1;
  bool pendingBreak = false;
  bool stoppedAtLimit = false;
  std::vector<std::pair<std::uint64_t, std::int32_t>> visited;
  visited.reserve(1024);
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  const int maxRows = kMaxDecodeRows;
  int decodedRows = 0;

  const auto normalizePosition = [&](int pos) {
    int p = pos;
    for (int guard = 0; guard < 512; ++guard) {
      if (p < 0) p = 0;
      if (p >= static_cast<int>(kSequenceBytes)) p = 0;
      const std::uint8_t v = a[base + kModSequence + static_cast<std::size_t>(p)];
      if (v == 254u) {
        ++p;
        continue;
      }
      if (v == 255u) {
        p = 0;
        continue;
      }
      break;
    }
    return p;
  };

  // The currently sounding note's natural end is the next note start / cut / the loop point.  The
  // event's duration and deltaTime both carry that span, the same convention every other source-byte
  // decoder lands (the AKAO encoder adds the driver's own release later).
  const auto finishNote = [&](DecChannel& c, int endTick) {
    if (!c.noteActive) return;
    Track& track = seq.tracks[static_cast<std::size_t>(&c - channels.data())];
    if (c.noteEventIndex < track.events.size()) {
      Event& e = track.events[c.noteEventIndex];
      const int dur = std::max(1, endTick - c.noteStartTick);
      e.deltaTime = dur;
      e.duration = dur;
    }
    c.noteActive = false;
  };

  position = normalizePosition(0);
  const Pattern* pattern = patternAt(static_cast<int>(a[base + kModSequence + static_cast<std::size_t>(position)]));
  int patternRows = pattern != nullptr ? pattern->rows : 0;

  while (tick < kMaxDecodeTicks && decodedRows < maxRows) {
    if (pattern == nullptr || patternRows <= 0 || row >= patternRows) {
      position = normalizePosition(position + 1);
      row = 0;
      const std::uint8_t patId = a[base + kModSequence + static_cast<std::size_t>(position)];
      pattern = patternAt(patId);
      patternRows = pattern != nullptr ? pattern->rows : 0;
      if (pattern == nullptr) {
        stoppedAtLimit = true;
        break;
      }
      continue;
    }

    if (tickInRow == 0) {
      const std::uint64_t stateKey = (static_cast<std::uint64_t>(position) << 16) |
                                     static_cast<std::uint64_t>(row);
      bool seen = false;
      for (const auto& entry : visited) {
        if (entry.first == stateKey) {
          loopStartTick = entry.second;
          loopEndTick = tick;
          seen = true;
          break;
        }
      }
      if (seen) break;
      visited.emplace_back(stateKey, tick);
      ++decodedRows;
      const PatternRow& prow = pattern->data[static_cast<std::size_t>(row)];
      for (int ch = 0; ch < kSnesModChannels; ++ch) {
        DecChannel& c = channels[static_cast<std::size_t>(ch)];
        const PatternCell& cell = prow.cells[static_cast<std::size_t>(ch)];
        if (!cell.present) continue;
        c.flags = cell.flagsLow;
        if (cell.hasNote) c.patNote = cell.note;
        if (cell.hasInstr) c.patInstr = cell.instr;
        if (cell.hasVcmd) c.patVcmd = cell.vcmd;
        if (cell.hasCmd) {
          c.patCmd = cell.cmd;
          c.patParam = cell.param;
        }
      }
    }

    // tickInRow == 0 pattern/instrument commands, then the per-tick volume column and effect for every
    // channel present in this row.
    for (int ch = 0; ch < kSnesModChannels; ++ch) {
      DecChannel& c = channels[static_cast<std::size_t>(ch)];
      Track& track = seq.tracks[static_cast<std::size_t>(ch)];
      c.tickPitchOffset64 = 0;  // transient LFO offset is per-tick, never accumulated
      const bool hasData =
          pattern->data[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(ch)].present;
      // On non-zero ticks the driver processes every channel whose row flag was set, whether or not
      // the row carried new fields.  `ticksEnabled` mirrors that: the row's update bits persist for
      // the whole row.
      bool rowChannelPresent = false;
      if (tickInRow == 0) {
        rowChannelPresent = hasData;
      } else {
        rowChannelPresent =
            pattern->data[static_cast<std::size_t>(row)].cells[static_cast<std::size_t>(ch)].present;
      }
      bool noteStarted = false;
      bool glissandoNoteReset = false;
      int startedNote = -1;
      if (rowChannelPresent) {
      if (tickInRow == 0) {
        // Note column.  A delayed note (SDy) is remembered and started on its tick below.
        const bool noteFlag = (c.flags & 0x01u) != 0u;
        const bool instrFlag = (c.flags & 0x02u) != 0u;
        std::uint8_t resolvedS = (c.flags & 0x08u) != 0u && c.patCmd == 19u
                                     ? (c.patParam == 0u ? c.memS : c.patParam)
                                     : 0u;
        const bool delayedNoteCommand =
            (c.flags & 0x08u) != 0u && c.patCmd == 19u && (resolvedS >> 4) == 13u &&
            (resolvedS & 0x0Fu) != 0u;
        if (!delayedNoteCommand) c.delayNotePending = false;
        if (noteFlag) {
          const std::uint8_t note = c.patNote;
          if (note == 254u) {
            finishNote(c, tick);
            c.volume = 0;
            c.noteActive = false;
          } else if (note == 255u) {
            c.keyOn = false;
            if (c.currentInstrument < 0 ||
                !song.instruments[static_cast<std::size_t>(c.currentInstrument)].present ||
                song.instruments[static_cast<std::size_t>(c.currentInstrument)].envelope.empty()) {
              c.fade = true;
            }
            // A note-off does not shorten the note; its envelope/fade release does, and the volume
            // lane carries that shape.
          } else if (note < 120u) {
            // A note is a glissando row only when THIS row actually carries effect G.  The stored
            // patCmd keeps the last effect for memory/ticks, but an empty effect column is not a
            // command.  Testing patCmd alone treated every later note on a channel as a slur after
            // its first Gxx, dropping the whole following passage (Sandopolis track 1, ticks
            // 132..384, where the channel's later rows have no effect cell).
            const bool glissando = (c.flags & 0x08u) != 0u && c.patCmd == 7u;
            if (delayedNoteCommand) {
              // SCommand_NoteDelay suppresses TF_START until mod_tick == y.  The previous note must
              // keep sounding through the wait; emit the new note only at its delayed tick.
              c.delayNotePending = true;
              c.delayNoteTicks = static_cast<int>(resolvedS & 0x0Fu);
              c.delayNotePitch = static_cast<int>(note);
            } else if (glissando && c.noteActive) {
              // Channel_ProcessData skips Channel_StartNewNote on a note+G row; ch_note becomes the
              // target, while ch_pitch keeps the sounding pitch and Command_Glissando walks it toward
              // the target on the row's non-zero ticks.  The driver still falls through to
              // Channel_ResetVolume, so the software envelope restarts on that row.
              c.glissTargetPitch64 = static_cast<int>(note) * 64;
              glissandoNoteReset = true;
            } else {
              finishNote(c, tick);
              c.noteBasePitch64 = static_cast<int>(note) * 64;
              c.glissTargetPitch64 = c.noteBasePitch64;
              c.pitch64 = c.noteBasePitch64;
              c.noteActive = true;
              c.noteStartTick = tick;
              c.everStarted = true;
              c.soundingNote = static_cast<int>(note);
              noteStarted = true;
              startedNote = static_cast<int>(note);
            }
          }
        }
        // Instrument column.  It loads the instrument's sample, pan, default volume and global volume;
        // a note and an instrument on the same row load the new instrument first.
        if (instrFlag && c.patInstr != 0u) {
          const int instrumentIndex = static_cast<int>(c.patInstr) - 1;
          if (instrumentIndex >= 0 && instrumentIndex < static_cast<int>(kPatternSlots) &&
              song.instruments[static_cast<std::size_t>(instrumentIndex)].present) {
            const SnesModInstrument& ins =
                song.instruments[static_cast<std::size_t>(instrumentIndex)];
            c.currentInstrument = instrumentIndex;
            c.currentSample = static_cast<int>(ins.sampleIndex);
            if (ins.setPanEnabled) {
              c.panning = ins.pan;
              c.surround = false;
            }
          }
        }
        if ((noteFlag || instrFlag) && c.currentInstrument >= 0) {
          const SnesModInstrument& ins =
              song.instruments[static_cast<std::size_t>(c.currentInstrument)];
          const int sampleIndex = c.currentSample >= 0 ? c.currentSample
                                                       : static_cast<int>(ins.sampleIndex);
          if (sampleIndex >= 0 && sampleIndex < static_cast<int>(kPatternSlots) &&
              song.samples[static_cast<std::size_t>(sampleIndex)].present) {
            const SnesModSample& sample = song.samples[static_cast<std::size_t>(sampleIndex)];
            if (instrFlag) c.volume = sample.defaultVolume;
            if (sample.setPanEnabled) {
              c.panning = sample.pan;
              c.surround = false;
            }
          }
        }
        if (noteStarted || glissandoNoteReset || (instrFlag && c.everStarted)) {
          c.fadeout = 255;
          c.envNode = 0;
          c.envTick = 0;
          c.envY = 0;
          c.keyOn = true;
          c.fade = false;
          c.cmem = 0;  // Channel_ResetVolume resets the arpeggio/vibrato phase
        }
        if (instrFlag) c.cmem = 0;
      }

      // Volume column (active every tick while CF_VCMD is set).
      if ((c.flags & 0x04u) != 0u) {
        const int v = c.patVcmd;
        if (v <= 64) {
          if (tickInRow == 0) c.volume = clampVolume(v);
        } else if (v < 75) {
          // The driver's SBC/ADC pairs use the carry from the preceding CMP, so every range's
          // effective rate is `value - rangeStart` (65, 75, 85, 95): 0x41/0x4B/0x55/0x5F are no-ops.
          if (tickInRow == 0) c.volume = clampVolume(c.volume + (v - 65));
        } else if (v < 85) {
          if (tickInRow == 0) c.volume = clampVolume(c.volume - (v - 75));
        } else if (v < 95) {
          if (tickInRow != 0) c.volume = clampVolume(c.volume + (v - 85));
        } else if (v < 105) {
          if (tickInRow != 0) c.volume = clampVolume(c.volume - (v - 95));
        } else if (v >= 128 && v < 193) {
          if (tickInRow == 0) {
            c.panning = clampVolume(v - 128);
            c.surround = false;
          }
        }
      }

      // Effect column.  Only the effects that change tracker state, timing or the lanes are interpreted;
      // every row still lands a descriptive Control event so no tracker command silently disappears.
      if ((c.flags & 0x08u) != 0u && c.patCmd != 0u) {
        const std::uint8_t cmd = c.patCmd;
        std::uint8_t param = c.patParam;
        const bool tick0 = tickInRow == 0;
        if (tick0) {
          // Channel_ProcessCommandMemory (sm_spc.asm), the subset the implemented pitch/LFO
          // commands use.  The resolved parameter is kept in ch_param for the row's other ticks.
          switch (cmd) {
            case 4:   // Dxy volume slide
            case 11:  // Kxy vibrato + volume slide
            case 14:  // Nxy channel volume slide
            case 16:  // Pxy panning slide
              c.memVolSlide = snesModMergeDoubleMemory(c.memVolSlide, param);
              param = c.memVolSlide;
              break;
            case 17:  // Qxy retrigger (both nibbles have their own memory)
              c.memQ = snesModMergeDoubleMemory(c.memQ, param);
              param = c.memQ;
              break;
            case 5:  // Exy
            case 6:  // Fxy
              if (param == 0u) param = c.memPitchSlide;
              else c.memPitchSlide = param;
              break;
            case 7:  // Gxx
              if (param == 0u) param = c.memGliss;
              else c.memGliss = param;
              break;
            case 8:  // Hxy
              c.memVibrato = snesModMergeDoubleMemory(c.memVibrato, param);
              param = c.memVibrato;
              break;
            case 10:  // Jxy
              if (param == 0u) param = c.memArpeggio;
              else c.memArpeggio = param;
              break;
            case 19:  // Sxy
              if (param == 0u) param = c.memS;
              else c.memS = param;
              break;
            default:
              break;
          }
          c.patParam = param;
        }
        switch (cmd) {
          case 1:  // Axx SetSpeed
            if (tick0) {
              const std::uint8_t oldSpeed = static_cast<std::uint8_t>(speed);
              if (param != 0u) speed = param;
              pushTrackEvent(ch, effectEvent(tick, 0xA0u, "SetSpeed", {param, oldSpeed}));
            }
            break;
          case 2:  // Bxx Pattern jump
            if (tick0) {
              pendingJump = static_cast<int>(param);
              pushTrackEvent(ch, effectEvent(tick, 0xA2u, "PatternJump", {param}));
            }
            break;
          case 3:  // Cxx Pattern break (the driver only implements 00)
            if (tick0) {
              if (param == 0u) pendingBreak = true;
              pushTrackEvent(ch, effectEvent(tick, 0xA3u, "PatternBreak", {param}));
            }
            break;
          case 4:  // Dxy Volume slide
            c.volume = clampVolume(volumeSlide(c.volume, 64, param, tickInRow));
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xA4u, "VolumeSlide", {param}));
            break;
          case 5:  // Exy Pitch slide down
          case 6: {  // Fxy Pitch slide up
            const int amount = snesModPitchSlideUnits(param, tickInRow);
            if (amount > 0) {
              if (cmd == 5u) {
                c.pitch64 = std::max(0, c.pitch64 - amount);
              } else {
                c.pitch64 = std::min(0x1A00, c.pitch64 + amount);
              }
            }
            if (tick0) {
              pushTrackEvent(ch, effectEvent(tick, cmd == 5u ? 0xA5u : 0xA6u,
                                             cmd == 5u ? "PitchSlideDown" : "PitchSlideUp", {param}));
            }
            break;
          }
          case 7: {  // Gxy Glissando: on ticks > 0 slide the persistent pitch toward the note base by xx*4
            if (!tick0 && c.noteActive) {
              const int amount = static_cast<int>(param) * 4;
              if (amount > 0) {
                if (c.pitch64 < c.glissTargetPitch64) {
                  c.pitch64 = std::min(c.glissTargetPitch64, c.pitch64 + amount);
                } else if (c.pitch64 > c.glissTargetPitch64) {
                  c.pitch64 = std::max(c.glissTargetPitch64, c.pitch64 - amount);
                }
              }
            }
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xA7u, "Glissando", {param}));
            break;
          }
          case 8:  // Hxy Vibrato: an it-style tick LFO on the transient pitch; speed/depth from memory
            snesModApplyVibrato(c, c.memVibrato);
            if (tick0) {
              pushTrackEvent(ch, effectEvent(tick, 0xA8u, "Vibrato", {param}));
            }
            break;
          case 10:  // Jxy Arpeggio: x semitones / y semitones on the next two ticks, then base
            if (tick0) {
              c.cmem = 0;
              pushTrackEvent(ch, effectEvent(tick, 0xAFu, "Arpeggio", {param}));
            } else if (c.noteActive) {
              const int phase = static_cast<int>((c.cmem + 1u) % 3u);
              c.cmem = static_cast<std::uint8_t>(phase);
              if (phase == 1) {
                c.tickPitchOffset64 += static_cast<int>((param >> 4) & 0x0Fu) * 64;
              } else if (phase == 2) {
                c.tickPitchOffset64 += static_cast<int>(param & 0x0Fu) * 64;
              }
            }
            break;
          case 11:  // Kxy Vibrato (H memory) + volume slide (its own xy)
            snesModApplyVibrato(c, c.memVibrato);
            c.volume = clampVolume(volumeSlide(c.volume, 64, param, tickInRow));
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xABu, "VibratoVolumeSlide", {param}));
            break;
          case 13:  // Mxx: channel volume (00-40), direct gain (7F), or hardware ADSR1 (80-FF)
            if (tick0) {
              if (param <= 0x40u) {
                c.cvolume = clampVolume(param);
                pushTrackEvent(ch, effectEvent(tick, 0xA0u, "ChannelVolume", {param}));
              } else if (param == 0x7Fu) {
                c.hardwareAdsr = false;
                pushTrackEvent(ch, effectEvent(tick, 0xB0u, "AdsrOff", {param}));
              } else if (param >= 0x80u) {
                c.hardwareAdsr = true;
                c.adsr1 = param;
                song.hasAdsrCommands = true;
                pushTrackEvent(ch, effectEvent(tick, 0xB1u, "Adsr1", {param}));
              } else {
                pushTrackEvent(ch, effectEvent(tick, 0xAFu, "Effect", {cmd, param}));
              }
            }
            break;
          case 14:  // Nxy Channel volume slide
            c.cvolume = clampVolume(volumeSlide(c.cvolume, 64, param, tickInRow));
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xAEu, "ChannelVolumeSlide", {param}));
            break;
          case 16: {  // Pxy Panning slide (the driver swaps the nibbles before DoVolumeSlide)
            const std::uint8_t swapped = static_cast<std::uint8_t>(((param & 0x0Fu) << 4) | (param >> 4));
            c.panning = clampVolume(volumeSlide(c.panning, 64, swapped, tickInRow));
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xB0u, "PanSlide", {param}));
            break;
          }
          case 17: {  // Qxy Retrigger (the driver's Rxy/tremolo is deliberately unimplemented)
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xB2u, "Retrigger", {param}));
            // Command_RetriggerNote counts ch_cmem down every tick the Q effect is active.  It arms on
            // the first active tick and retriggers when the count reaches zero, adjusting t_volume by
            // the high nibble and restarting the sample (TF_START) without resetting the software
            // envelope.  The same ch_cmem cell is shared with arpeggio/vibrato in this driver.
            const int interval = std::max(1, static_cast<int>(param & 0x0Fu));
            if (c.cmem == 0u) {
              c.cmem = static_cast<std::uint8_t>(interval);
            } else {
              --c.cmem;
              if (c.cmem == 0u) {
                c.cmem = static_cast<std::uint8_t>(interval);
                c.volume = snesModRetriggerVolume(static_cast<std::uint8_t>(c.volume), param);
                if (c.noteActive && c.soundingNote >= 0) {
                  finishNote(c, tick);
                  noteStarted = true;
                  startedNote = c.soundingNote;
                  c.noteStartTick = tick;
                }
              }
            }
            break;
          }
          case 19: {  // Sxy extended
            const int sub = (param >> 4) & 0x0Fu;
            const int value = param & 0x0Fu;
            if (tick0) {
              switch (sub) {
                case 0: {  // S0x echo routing / pitch modulation / noise
                  if (value == 1 || value == 2) {
                    std::uint8_t mask = runtimeEcho.enableMask;
                    if (value == 1) mask |= static_cast<std::uint8_t>(1u << ch);
                    else mask &= static_cast<std::uint8_t>(~(1u << ch));
                    song.hasEchoCommands = true;
                    updateEchoRouting(tick, mask);
                  } else if (value == 3) {
                    song.hasEchoCommands = true;
                    updateEchoRouting(tick, 0xFFu);
                  } else if (value == 4) {
                    song.hasEchoCommands = true;
                    updateEchoRouting(tick, 0x00u);
                  } else if (value >= 5 && value <= 8) {
                    // S05/S06/S07/S08 (Super SNESMOD): PMON ON for this voice, PMON OFF for this
                    // voice, PMON ON for all voices, PMON OFF for all voices.  As with noise, the
                    // driver's CLRC + SBC #3 subtracts 4 and lands on the same 1/2/3/4 dispatch.
                    song.hasPitchModulation = true;
                    if (value == 5) {
                      pushTrackEvent(ch, controlEvent(tick, 0xC6u, "PitchModOn", {}));
                    } else if (value == 6) {
                      pushTrackEvent(ch, controlEvent(tick, 0xC7u, "PitchModOff", {}));
                    } else if (value == 7) {
                      for (int t = 0; t < kSnesModChannels; ++t) {
                        pushTrackEvent(t, controlEvent(tick, 0xC6u, "PitchModOn", {}));
                      }
                    } else {
                      for (int t = 0; t < kSnesModChannels; ++t) {
                        pushTrackEvent(t, controlEvent(tick, 0xC7u, "PitchModOff", {}));
                      }
                    }
                  } else if (value >= 9 && value <= 12) {
                    // S09/S0A/S0B/S0C (Super SNESMOD): noise ON for this channel, noise OFF for this
                    // channel, noise ON for all, noise OFF for all.  The SPC700's CLRC followed by
                    // SBC #7 subtracts EIGHT (borrow-in is 1), landing on 1/2/3/4 in SCommand_EPN's
                    // enable_one / disable_one / enable_all / disable_all dispatch.  These act on the
                    // S-DSP NON register (one bit per voice).  The model spells them as the standard
                    // NoiseOff/NoiseOn controls so the effect rack, the hub and the Player bridge all
                    // see the same switch; "all" is stated on every track because that is exactly what
                    // the register does.
                    if (value == 9) {
                      song.hasNoise = true;
                      pushTrackEvent(ch, controlEvent(tick, 0xC4u, "NoiseOn", {}));
                    } else if (value == 10) {
                      song.hasNoise = true;
                      pushTrackEvent(ch, controlEvent(tick, 0xC5u, "NoiseOff", {}));
                    } else if (value == 11) {
                      song.hasNoise = true;
                      for (int t = 0; t < kSnesModChannels; ++t) {
                        pushTrackEvent(t, controlEvent(tick, 0xC4u, "NoiseOn", {}));
                      }
                    } else if (value == 12) {
                      song.hasNoise = true;
                      for (int t = 0; t < kSnesModChannels; ++t) {
                        pushTrackEvent(t, controlEvent(tick, 0xC5u, "NoiseOff", {}));
                      }
                    }
                  } else if (value >= 13 && value <= 15) {
                    song.hasEchoCommands = true;
                    if (value == 13) updateEchoDelay(tick, headerEcho.delay);
                    else if (value == 14) updateEchoVolume(tick, headerEcho.volumeLeft, headerEcho.volumeRight);
                    else updateEchoFeedback(tick, headerEcho.feedback);
                    pushTrackEvent(ch, effectEvent(tick, 0xB3u, "EchoReset", {param}));
                  }
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "SCmd", {param}));
                  break;
                }
                case 1:
                case 2: {
                  // S1x / S2x: the chip-wide S-DSP noise clock (FLG bits 0..4).  S1x sets x, S2x sets
                  // x + 16.  0xAC carries the S-DSP NCK with bit 7, the convention every SNES converter
                  // and the Player use (without bit 7 the Player would read the value as a PS1 clock).
                  const int nck = (sub == 2 ? 16 : 0) + value;
                  song.hasNoise = true;
                  pushTrackEvent(ch, controlEvent(tick, 0xACu, "NoiseClock",
                                                  {static_cast<std::uint8_t>(0x80u | (nck & 0x1F))}));
                  break;
                }
                case 4: {  // S4x: echo sweep, swing, wavetable cycle, noise sweep
                  if (value == 4 || value == 5) {
                    pushTrackEvent(ch, effectEvent(tick, 0xB4u, "EchoSweep", {param}));
                  } else if (value == 6 || value == 7) {
                    pushTrackEvent(ch, effectEvent(tick, 0xB4u, "SwingTempo", {param}));
                  } else if (value == 8) {
                    song.wavetableCycleEnabled = true;
                    seq.tracks[0].events.push_back(controlEvent(tick, 0xC8u, "WavetableCycle", {1u}));
                  } else if (value == 9) {
                    song.wavetableCycleEnabled = false;
                    seq.tracks[0].events.push_back(controlEvent(tick, 0xC8u, "WavetableCycle", {0u}));
                  } else {
                    song.hasNoise = true;
                    pushTrackEvent(ch, effectEvent(tick, 0xB4u, "NoiseSweep", {param}));
                  }
                  break;
                }
                case 5:
                  pushTrackEvent(ch, effectEvent(tick, 0xB5u, "PanbrelloNoiseSweep", {param}));
                  break;
                case 3: {  // S3x echo write enable and global echo/filter reset
                  if (value <= 6) {
                    // S30..S36 select the Hxy vibrato waveform (sine / ramp / square / triangle / square2)
                    // and reset the driver's waveform history byte.
                    c.vibWave = static_cast<std::uint8_t>(value);
                    c.vibWaveState = 0;
                  } else if (value == 7) {
                    song.hasEchoCommands = true;
                    updateEchoEnable(tick, false);
                  } else if (value == 8) {
                    song.hasEchoCommands = true;
                    updateEchoEnable(tick, true);
                  } else if (value == 9) {
                    song.hasEchoCommands = true;
                    updateEchoEnable(tick, true);
                    updateEchoRouting(tick, headerEcho.enableMask);
                    updateEchoDelay(tick, headerEcho.delay);
                    updateEchoFeedback(tick, headerEcho.feedback);
                    updateEchoVolume(tick, headerEcho.volumeLeft, headerEcho.volumeRight);
                  }
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "SCmd", {param}));
                  break;
                }
                case 8: {  // S8x coarse pan: (y << 2) + (y >> 2)
                  c.panning = clampVolume((value << 2) + (value >> 2));
                  c.surround = false;
                  pushTrackEvent(ch, effectEvent(tick, 0xB6u, "SetPanCoarse", {param}));
                  break;
                }
                case 9: {  // S9x surround / mute / ZMODE
                  if (value == 1) {
                    c.surround = true;
                    c.panning = 32;
                  } else if (value == 2 || value == 3) {
                    c.muted = (value == 2);
                    pushTrackEvent(ch, effectEvent(tick, 0xB7u,
                                                   value == 2 ? "MuteChannel" : "UnmuteChannel",
                                                   {param}));
                  } else if (value >= 6) {
                    c.zMode = static_cast<std::uint8_t>(0x90u + value);
                    if (c.zMode == 0x96u) {
                      // S96 resets the echo/filter registers to their song-message defaults.
                      updateEchoVolume(tick, headerEcho.volumeLeft, headerEcho.volumeRight);
                      updateEchoFeedback(tick, headerEcho.feedback);
                      updateEchoDelay(tick, headerEcho.delay);
                    }
                    pushTrackEvent(ch, effectEvent(tick, 0xB8u, "SetZMode", {param}));
                  } else {
                    pushTrackEvent(ch, effectEvent(tick, 0xB3u, "SCmd", {param}));
                  }
                  break;
                }
                case 10:
                case 11:  // S Ax / S Bx
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "SCmd", {param}));
                  break;
                case 12: {  // SCx note cut on tick x
                  break;
                }
                case 13: {  // SDx note delay
                  if (value > 0) {
                    c.delayNotePending = true;
                    c.delayNoteTicks = value;
                    c.delayNotePitch = static_cast<int>(c.patNote);
                  }
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "NoteDelay", {param}));
                  break;
                }
                case 14:
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "Cue", {param}));
                  break;
                case 15:
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "SCmd", {param}));
                  break;
                default:
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "SCmd", {param}));
                  break;
              }
            } else {/* S commands act on tick 0 unless handled by a tick-specific handler. */}
            break;
          }
          case 20: {  // Txx tempo
            if (tick0) {
              const int next = static_cast<int>(snesModTempoAfterCommand(
                  static_cast<std::uint8_t>(tempo), param, probe.tempoFloor));
              if (next != tempo) {
                tempo = next;
                seq.tracks[0].events.push_back(tempoEvent(tick, static_cast<std::uint8_t>(tempo)));
              }
              pushTrackEvent(ch, effectEvent(tick, 0xB9u, "TempoCmd", {param}));
            }
            break;
          }
          case 22:  // Vxx Set global volume
            if (tick0) {
              moduleGlobalVolume = std::min<int>(param, 0x80);
              pushTrackEvent(ch, effectEvent(tick, 0xBAu, "GlobalVolume", {param}));
            }
            break;
          case 23:  // Wxy Global volume slide
            moduleGlobalVolume = volumeSlide(moduleGlobalVolume, 128, param, tickInRow);
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xBBu, "GlobalVolumeSlide", {param}));
            break;
          case 24:  // Xxx Set panning (param >> 2)
            if (tick0) {
              c.panning = clampVolume(static_cast<int>(param >> 2));
              c.surround = false;
              pushTrackEvent(ch, effectEvent(tick, 0xBCu, "SetPan", {param}));
            }
            break;
          case 26: {  // Zxx: sustain rate/level, or a ZMODE special parameter
            if (!tick0) break;
            if (c.zMode == 0u) {
              c.adsr2 = param;
              song.hasAdsrCommands = true;
              pushTrackEvent(ch, effectEvent(tick, 0xBDu, "Adsr2", {param}));
            } else {
              switch (c.zMode) {
                case 0x99u: {
                  if (param == 0x80u) moduleGlobalVolume = song.initialVolume;
                  else moduleGlobalVolume = std::min<int>(param, 0x80);
                  pushTrackEvent(ch, effectEvent(tick, 0xBEu, "MasterVolume", {param}));
                  break;
                }
                case 0x9Au: {
                  if (param == 0x80u) {
                    updateEchoVolume(tick, headerEcho.volumeLeft, headerEcho.volumeRight);
                  } else {
                    const std::int8_t level = static_cast<std::int8_t>(param);
                    updateEchoVolume(tick, level, level);
                  }
                  break;
                }
                case 0x9Bu:
                  updateEchoFeedback(tick, param == 0x80u ? headerEcho.feedback
                                                         : static_cast<std::int8_t>(param));
                  break;
                case 0x9Cu: {
                  if (param <= 0x0Fu) {
                    updateEchoDelay(tick, param);
                  } else if (param == 0x10u) {
                    updateEchoDelay(tick, headerEcho.delay);
                    updateEchoFeedback(tick, headerEcho.feedback);
                    updateEchoVolume(tick, headerEcho.volumeLeft, headerEcho.volumeRight);
                    moduleGlobalVolume = song.initialVolume;
                    pushTrackEvent(ch, effectEvent(tick, 0xBFu, "EchoResetAll", {param}));
                  } else {
                    pushTrackEvent(ch, effectEvent(tick, 0xBFu, "WavetableParam", {param}));
                  }
                  break;
                }
                case 0x9Du:
                case 0x9Eu:
                case 0x9Fu:
                  pushTrackEvent(ch, effectEvent(tick, 0xBFu, "SweepParam", {param}));
                  break;
                default:
                  pushTrackEvent(ch, effectEvent(tick, 0xBFu, "ZCmd", {param}));
                  break;
              }
            }
            break;
          }
          default:
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xAFu, "Effect", {cmd, param}));
            break;
        }
      }

      // SCommand_NoteCut zeroes t_volume/ch_volume when mod_tick == x.  It is not a key-off:
      // the envelope and voice continue, which is what creates the short percussive rests.
      if ((c.flags & 0x08u) != 0u && c.patCmd == 19u && (c.patParam >> 4) == 12u &&
          tickInRow == static_cast<int>(c.patParam & 0x0Fu)) {
        c.volume = 0;
        pushTrackEvent(ch, effectEvent(tick, 0xB3u, "NoteCut", {c.patParam}));
      }

      // Delayed note start (SDy): the driver turns TF_START on when mod_tick == y.  We defer the key-on
      // to that tick, keeping the row's other state changes at tick 0.
      if (tickInRow > 0 && c.delayNotePending && tickInRow == c.delayNoteTicks &&
          c.delayNotePitch >= 0 && c.delayNotePitch < 120) {
        finishNote(c, tick);
        c.delayNotePending = false;
        c.noteBasePitch64 = static_cast<int>(c.delayNotePitch) * 64;
        c.glissTargetPitch64 = c.noteBasePitch64;
        c.pitch64 = c.noteBasePitch64;
        c.noteActive = true;
        c.noteStartTick = tick;
        c.everStarted = true;
        c.soundingNote = c.delayNotePitch;
        c.fadeout = 255;
        c.envNode = 0;
        c.envTick = 0;
        c.envY = 0;
        c.keyOn = true;
        c.fade = false;
        c.cmem = 0;
        noteStarted = true;
        startedNote = c.delayNotePitch;
      }

      // Emit the program change before the note so the bank row is resolved first.
      if (c.currentInstrument >= 0 && c.currentInstrument != c.lastEmittedProgram) {
        pushTrackEvent(ch, controlEvent(tick, 0xA1u, "ProgramChange",
                                        {static_cast<std::uint8_t>(c.currentInstrument)}));
        c.lastEmittedProgram = c.currentInstrument;
      }
      // Pan and tuning changes are per tick.
      const int pan7 = std::min(127, c.panning * 2);
      if (pan7 != c.lastEmittedPan && c.everStarted) {
        pushTrackEvent(ch, controlEvent(tick, 0xAAu, "Pan", {static_cast<std::uint8_t>(pan7)}));
        c.lastEmittedPan = pan7;
      }
      }  // rowChannelPresent

      // THE PITCH LANE (persistent slides/glissando plus this tick's transient vibrato/arpeggio offset).
      // It is emitted for every tick after the first note, not only for rows carrying a pattern cell:
      // when a vibrato row ends the driver's t_pitch returns to the unmodified ch_pitch, and the engine
      // must see that reset or the last LFO offset would stick.
      if (c.everStarted) {
        const int tuning64 = std::clamp(
            (c.pitch64 - c.noteBasePitch64) + c.tickPitchOffset64, -32768, 32767);
        // A new note resets the sounding pitch to its own base in Channel_StartNewNote.  Any
        // detune/arpeggio/vibrato offset still in force at that note (for example Continue
        // Earned's repeated EF1 fine detune) must therefore be re-emitted even when its value
        // equals the previous note's last tuning; otherwise the hub pitch lane keeps the old
        // slide and the new note loses the offset after the first note.
        if (!c.tuningEmitted || tuning64 != c.lastEmittedTuning ||
            (noteStarted && tuning64 != 0)) {
          pushTrackEvent(ch, controlEvent(tick, 0xA4u, "Tuning",
                                          {static_cast<std::uint8_t>(tuning64 & 0xFF),
                                           static_cast<std::uint8_t>((tuning64 >> 8) & 0xFF)}));
          c.lastEmittedTuning = tuning64;
          c.tuningEmitted = true;
        }
      }

      // THE DRIVER'S AUDIO STAGE RUNS EVERY TICK FOR EVERY CHANNEL, not only for the channels whose
      // row carries a pattern cell (sm_spc.asm Module_UpdateChannels calls Channel_CopyTemps +
      // Channel_ProcessAudio for all eight channels every tick).  The software envelope, the key-off
      // fade and the GAIN product therefore advance on a channel even while its rows are empty.  The
      // old early `continue` froze them on every row without a cell: envelope levels stayed high, the
      // fade never ran out, and the track sustained where the driver would have decayed (measured
      // against spcplay on Sonic 1 Green Hill, 2026-12-28).
      if (c.everStarted) {
      // Software envelope, key-off fade and the exact volume product for this tick.
      int envelope255 = 255;
      const SnesModInstrument* ins = nullptr;
      const SnesModSample* sample = nullptr;
      if (c.currentInstrument >= 0 && c.currentInstrument < static_cast<int>(kPatternSlots)) {
        ins = &song.instruments[static_cast<std::size_t>(c.currentInstrument)];
        if (!ins->present) ins = nullptr;
      }
      if (c.currentSample >= 0 && c.currentSample < static_cast<int>(kPatternSlots)) {
        sample = &song.samples[static_cast<std::size_t>(c.currentSample)];
        if (!sample->present) sample = nullptr;
      }
      const int instrumentFadeout = ins != nullptr ? static_cast<int>(ins->fadeout) : 0;
      const bool hasEnvelope = ins != nullptr && !ins->envelope.empty();
      if (hasEnvelope) {
        const std::size_t nodeIndex = static_cast<std::size_t>(std::max(0, c.envNode)) / 4u;
        if (nodeIndex < ins->envelope.size()) {
          const SnesModEnvelopeNode& node = ins->envelope[nodeIndex];
          if (c.envTick == 0) {
            c.envY = static_cast<int>(node.level) << 8;
          } else {
            c.envY += static_cast<int>(node.delta);
            c.envY = std::clamp(c.envY, 0, 64 << 8);
          }
          envelope255 = std::min(255, c.envY >> 6);
          const bool hold = c.keyOn && ins->sustain != 0xFFu &&
                            static_cast<int>(ins->sustain) == c.envNode;
          if (!hold) {
            ++c.envTick;
            if (c.envTick >= static_cast<int>(node.duration)) {
              c.envTick = 0;
              bool looped = false;
              if (ins->loopEnd != 0xFFu) {
                if (!c.keyOn) c.fade = true;
                if (static_cast<int>(ins->loopEnd) == c.envNode) {
                  c.envNode = static_cast<int>(ins->loopStart);
                  looped = true;
                }
              }
              if (!looped) {
                if (nodeIndex + 1u >= ins->envelope.size()) {
                  c.fade = true;
                } else {
                  c.envNode += 4;
                }
              }
            }
          }
        } else {
          envelope255 = 0;
          c.fade = true;
        }
      } else {
        envelope255 = 255;
        if (!c.keyOn) c.fade = true;
      }
      if (c.fade) c.fadeout = std::max(0, c.fadeout - instrumentFadeout);

      if (c.everStarted) {
        const int gain7 =
            c.muted ? 0
                    : snesModGain7(c.volume, c.cvolume, sample != nullptr ? sample->globalVolume : 64,
                                   ins != nullptr ? ins->globalVolume : 128, moduleGlobalVolume,
                                   envelope255, c.fadeout, moduleVolume);
        if (gain7 != c.lastEmittedVolume) {
          pushTrackEvent(ch, controlEvent(tick, 0xA8u, "Volume", {static_cast<std::uint8_t>(gain7)}));
          c.lastEmittedVolume = gain7;
        }
      }
      }  // everStarted

      if (noteStarted && startedNote >= 0) {
        Event note = noteEvent(tick, startedNote, 0x01u);
        c.noteEventIndex = track.events.size();
        c.noteStartTick = tick;
        c.noteActive = true;
        pushTrackEvent(ch, note);
      }
    }

    if (tickInRow == 0) rowTicks = speed;  // Axx takes effect on the row's tick 0
    ++tick;
    ++tickInRow;
    if (tickInRow >= rowTicks) {
      tickInRow = 0;
      if (pendingJump >= 0) {
        position = normalizePosition(pendingJump);
        row = 0;
        pendingJump = -1;
      } else if (pendingBreak) {
        position = normalizePosition(position + 1);
        row = 0;
        pendingBreak = false;
      } else {
        int nextPosition = position;
        int nextRow = row + 1;
        const int currentRows = patternRows;
        if (nextRow >= currentRows) {
          nextPosition = position + 1;
          nextRow = 0;
        }
        position = normalizePosition(nextPosition);
        row = nextRow;
      }
      const std::uint8_t patId = a[base + kModSequence + static_cast<std::size_t>(position)];
      pattern = patternAt(patId);
      patternRows = pattern != nullptr ? pattern->rows : 0;
      if (row >= patternRows) row = 0;
      rowTicks = speed;
    }
  }

  if (loopEndTick < 0) loopEndTick = tick;
  if (loopStartTick < 0) loopStartTick = 0;
  if (stoppedAtLimit) {
    song.report.push_back("SNESMOD decoder stopped at the safety limit (tick " + std::to_string(tick) + ")");
  }
  const int totalTicks = std::max(1, loopEndTick);
  for (int ch = 0; ch < kSnesModChannels; ++ch) {
    DecChannel& c = channels[static_cast<std::size_t>(ch)];
    finishNote(c, totalTicks);
    Track& track = seq.tracks[static_cast<std::size_t>(ch)];
    track.endTick = totalTicks;
    track.loops = loopEndTick > loopStartTick;
    track.reachedEnd = false;
    if (track.events.size() < akao::kMaxEventsPerTrack) track.events.push_back(endEvent(totalTicks));
  }
  song.loopStartTick = loopStartTick;
  song.loopEndTick = loopEndTick;
  song.sequence.snesEcho = seq.snesEcho;
  seq.snesEcho.enabled = runtimeEchoEnabled;

  int totalNotes = 0;
  for (const Track& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.category == Category::Note) ++totalNotes;
    }
  }
  seq.noteCount = static_cast<std::size_t>(std::max(0, totalNotes));

  int presentInstruments = 0;
  int presentSamples = 0;
  int envelopeNodes = 0;
  for (const SnesModInstrument& ins : song.instruments) {
    if (ins.present) ++presentInstruments;
    envelopeNodes += static_cast<int>(ins.envelope.size());
  }
  for (const SnesModSample& sample : song.samples) {
    if (sample.present) ++presentSamples;
  }
  song.hasVolumeEnvelope = envelopeNodes > 0;
  char moduleAddress[16];
  std::snprintf(moduleAddress, sizeof(moduleAddress), "$%04X", static_cast<unsigned>(probe.moduleAram));
  song.report.push_back("SNESMOD: " + std::string(snesModVariantName(probe.variant)) +
                        ", module header at ARAM " + moduleAddress + ", " +
                        std::to_string(presentInstruments) + " instrument(s), " +
                        std::to_string(presentSamples) + " sample(s), " + std::to_string(envelopeNodes) +
                        " envelope node(s)");
  song.report.push_back("SNESMOD: " + std::to_string(totalNotes) + " note(s), " +
                        std::to_string(totalTicks) + " tick(s), loop " + std::to_string(loopStartTick) +
                        ".." + std::to_string(loopEndTick) + ", initial tempo " +
                        std::to_string(song.initialTempo) + " (BPM " + std::to_string(snesModBpmFor(song.initialTempo, probe.tickNumerator)) +
                        "), speed " + std::to_string(song.initialSpeed));
  song.report.push_back("SNESMOD: header echo EDL " + std::to_string(headerEcho.delay) + ", EFB " +
                        std::to_string(static_cast<int>(headerEcho.feedback)) + ", EVOL L/R " +
                        std::to_string(static_cast<int>(headerEcho.volumeLeft)) + "/" +
                        std::to_string(static_cast<int>(headerEcho.volumeRight)) + ", EON $" +
                        std::to_string(headerEcho.enableMask) +
                        (song.hasEchoCommands ? "; runtime echo commands present" : ""));
  song.report.push_back(std::string("SNESMOD: ADSR commands ") +
                        (song.hasAdsrCommands ? "present (M80-FF / Zxx)" : "none") +
                        ", wavetable cycle " + (song.wavetableCycleEnabled ? "enabled (S48)" : "not enabled") +
                        ", pitch modulation " + (song.hasPitchModulation ? "present" : "none") + ", noise " +
                        (song.hasNoise ? "present" : "none"));
  for (const std::string& line : song.report) seq.diagnostics.push_back(line);
  seq.tracks[0].events.shrink_to_fit();
  return {std::move(song), base::Error{}};
}

base::Result<SnesModSong> decodeSnesModSpc(std::span<const std::uint8_t> spcBytes) {
  const base::Result<SpcFile> loaded = loadSpc(spcBytes);
  if (!loaded.ok()) return {SnesModSong{}, loaded.error};
  const SpcFile& spc = loaded.value;
  const SnesModProbe probe = probeSnesModSpc(spc.aram, spc.dsp);
  if (!probe.isSnesMod) {
    return {SnesModSong{}, base::Error{base::Code::BadSignature,
                                       "not a SNESMOD SPC: " + probe.reason, 0}};
  }
  base::Result<SnesModSong> decoded = decodeSnesModAram(spc.aram, probe);
  if (decoded.ok()) decoded.value.songName = spc.title;
  return decoded;
}

}  // namespace akseq::codec::snes
