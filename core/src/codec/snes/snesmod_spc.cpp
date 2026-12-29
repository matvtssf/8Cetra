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

// The pattern row format (`sm_spc.asm` Module_ReadPattern): each row is a hint byte and an update-bits
// byte, then for each set channel a mask byte whose HIGH nibble says which fields are newly read and
// whose LOW nibble says which fields are active this row.  A low bit with no high bit reuses the
// channel's previous value.
[[nodiscard]] bool parsePattern(const std::uint8_t* aram, std::size_t aramSize, std::size_t ptr,
                                Pattern* out) noexcept {
  if (out == nullptr) return false;
  *out = Pattern{};
  if (ptr < 0x200u || ptr >= kModuleDataLimit || ptr >= aramSize) return false;
  const int rows = static_cast<int>(aram[ptr]) + 1;
  if (rows < 1 || rows > 256) return false;
  std::size_t pos = ptr + 1u;
  out->rows = rows;
  out->data.reserve(static_cast<std::size_t>(rows));
  for (int rowIndex = 0; rowIndex < rows; ++rowIndex) {
    if (pos + 2u > aramSize || pos + 2u > kModuleDataLimit) return false;
    PatternRow row;
    row.hint = aram[pos++];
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
[[nodiscard]] bool moduleLooksValid(const std::uint8_t* aram, std::size_t aramSize, std::size_t base) {
  if (base < 0x200u || base + kModuleHeaderBytes > aramSize || base + kModuleHeaderBytes > kModuleDataLimit) {
    return false;
  }
  if (aram[base + kModInitialVolume] > 128u || aram[base + kModInitialTempo] == 0u ||
      aram[base + kModInitialSpeed] == 0u) {
    return false;
  }
  bool patternRef = false;
  bool terminator = false;
  for (std::size_t i = 0; i < kSequenceBytes; ++i) {
    const std::uint8_t v = aram[base + kModSequence + i];
    if (v == 254u) continue;
    if (v == 255u) {
      terminator = true;
      break;
    }
    if (v >= kPatternSlots) return false;
    patternRef = true;
  }
  if (!patternRef || !terminator) return false;
  int presentPatterns = 0;
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(aram, base, kModPatternLow, kModPatternHigh, i);
    if (ptr == 0xFFFFu) continue;
    Pattern parsed;
    if (!parsePattern(aram, aramSize, ptr, &parsed)) return false;
    ++presentPatterns;
  }
  if (presentPatterns == 0) return false;
  int presentSamples = 0;
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(aram, base, kModSampleLow, kModSampleHigh, i);
    if (ptr == 0xFFFFu) continue;
    if (ptr < 0x200u || ptr + 6u > kModuleDataLimit || ptr + 6u > aramSize) return false;
    if (aram[ptr] > 64u || aram[ptr + 1u] > 64u) return false;
    ++presentSamples;
  }
  if (presentSamples == 0) return false;
  for (std::size_t i = 0; i < kPatternSlots; ++i) {
    const std::uint16_t ptr = modulePointer(aram, base, kModInstrumentLow, kModInstrumentHigh, i);
    if (ptr == 0xFFFFu) continue;
    if (ptr < 0x200u || ptr + 5u > kModuleDataLimit || ptr + 5u > aramSize) return false;
    const std::uint8_t envLen = aram[ptr + 4u];
    if (envLen != 0u) {
      if ((envLen & 0x03u) != 0u || ptr + 5u + envLen > kModuleDataLimit ||
          ptr + 5u + envLen > aramSize) {
        return false;
      }
    }
  }
  return true;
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
  sample.pitchBase = rd16Le(aram + ptr + 2u);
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
  int pitch64 = 0;
  int currentInstrument = -1;
  int currentSample = -1;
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
  if (target == 0u) target = 256u;  // a zero target is the SPC700's 256-tick period
  if (target > 256u) {
    // The timer target is an 8-bit register on the SPC700.
    target = 256u;
  }
  const double tickRate = 8000.0 / static_cast<double>(target);
  return 2.5 * tickRate;  // PPQN 24: BPM = tickRate * 60 / 24
}

SnesModProbe probeSnesModSpc(std::span<const std::uint8_t> aram,
                             std::span<const std::uint8_t> dsp) {
  SnesModProbe out;
  if (aram.size() < kAramSize) {
    out.reason = "SPC ARAM is shorter than 64 KiB";
    return out;
  }
  const std::uint8_t* a = aram.data();
  const ProbeSearch sig = findTimerSignature(aram);
  std::uint16_t base = 0;
  const std::size_t preferred = sig.numerator == kSnesModModifiedTickNumerator ? 0x1AC1u : 0x1A00u;
  const std::size_t alternate = preferred == 0x1AC1u ? 0x1A00u : 0x1AC1u;
  if (moduleLooksValid(a, aram.size(), preferred)) {
    base = static_cast<std::uint16_t>(preferred);
  } else if (moduleLooksValid(a, aram.size(), alternate)) {
    base = static_cast<std::uint16_t>(alternate);
  } else {
    // A converter with a different driver build may place the module elsewhere; the packed module itself
    // is the signature, so scan the data region rather than hard-coding a second address.
    for (std::size_t candidate = 0x1000u; candidate + kModuleHeaderBytes <= kModuleDataLimit; ++candidate) {
      if (a[candidate] > 128u || a[candidate + 1u] == 0u || a[candidate + 2u] == 0u) continue;
      if (moduleLooksValid(a, aram.size(), candidate)) {
        base = static_cast<std::uint16_t>(candidate);
        break;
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
  if (base + kModuleHeaderBytes > aram.size() || !moduleLooksValid(a, aram.size(), base)) {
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
      if (!parsePattern(a, aram.size(), ptr, &patterns[i])) patterns[i].valid = false;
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

  const auto pitchSlideAmount = [](std::uint8_t param, int tick) -> int {
    if (param >= 0xF0u) {
      if (tick != 0) return 0;
      return (param & 0x0Fu) * 4;
    }
    if (param >= 0xE0u) {
      if (tick != 0) return 0;
      return param & 0x0Fu;
    }
    if (tick == 0) return 0;
    return static_cast<int>(param) * 4;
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
      if (!rowChannelPresent) continue;

      bool noteStarted = false;
      int startedNote = -1;
      if (tickInRow == 0) {
        // Note column.  A delayed note (SDy) is remembered and started on its tick below.
        const bool noteFlag = (c.flags & 0x01u) != 0u;
        const bool instrFlag = (c.flags & 0x02u) != 0u;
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
            const bool glissando = c.patCmd == 7u;
            if (glissando && c.noteActive) {
              c.pitch64 = static_cast<int>(note) * 64;
              c.noteBasePitch64 = c.pitch64;
            } else {
              finishNote(c, tick);
              c.noteBasePitch64 = static_cast<int>(note) * 64;
              c.pitch64 = c.noteBasePitch64;
              c.noteActive = true;
              c.noteStartTick = tick;
              c.everStarted = true;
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
        if (noteStarted) {
          c.fadeout = 255;
          c.envNode = 0;
          c.envTick = 0;
          c.envY = 0;
          c.keyOn = true;
          c.fade = false;
        }
      }

      // Volume column (active every tick while CF_VCMD is set).
      if ((c.flags & 0x04u) != 0u) {
        const int v = c.patVcmd;
        if (v <= 64) {
          if (tickInRow == 0) c.volume = clampVolume(v);
        } else if (v < 75) {
          if (tickInRow == 0) c.volume = clampVolume(c.volume + (v - 64));
        } else if (v < 85) {
          if (tickInRow == 0) c.volume = clampVolume(c.volume - (v - 74));
        } else if (v < 95) {
          if (tickInRow != 0) c.volume = clampVolume(c.volume + (v - 84));
        } else if (v < 105) {
          if (tickInRow != 0) c.volume = clampVolume(c.volume - (v - 94));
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
        const std::uint8_t param = c.patParam;
        const bool tick0 = tickInRow == 0;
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
            const int amount = pitchSlideAmount(param, tickInRow);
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
          case 7:  // Gxy Glissando
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xA7u, "Glissando", {param}));
            break;
          case 8:  // Hxy Vibrato
            if (tick0) {
              pushTrackEvent(ch, effectEvent(tick, 0xA8u, "Vibrato", {param}));
            }
            break;
          case 11:  // Kxy Vibrato + volume slide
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
          case 18:  // Rxy Retrigger
            if (tick0) pushTrackEvent(ch, effectEvent(tick, 0xB2u, "Retrigger", {param}));
            break;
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
                    song.hasPitchModulation = true;
                    pushTrackEvent(ch, effectEvent(tick, 0xB3u, "PitchMod", {param}));
                  } else if (value >= 9 && value <= 12) {
                    song.hasNoise = true;
                    pushTrackEvent(ch, effectEvent(tick, 0xB3u, "Noise", {param}));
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
                  if (value == 7) {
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
                case 9: {  // S9x surround / pitchmod mute / ZMODE
                  if (value == 1) {
                    c.surround = true;
                    c.panning = 32;
                  } else if (value == 2 || value == 3) {
                    pushTrackEvent(ch, effectEvent(tick, 0xB7u, "PitchModMute", {param}));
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
                  pushTrackEvent(ch, effectEvent(tick, 0xB3u, "NoteCut", {param}));
                  break;
                }
                case 13: {  // SDx note delay
                  if (value > 0) {
                    c.delayNotePending = true;
                    c.delayNoteTicks = value;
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
              int next = tempo;
              if (param >= 0x20u) {
                next = std::max<int>(next, 0x80);
                next = std::clamp(static_cast<int>(param), 0x80, 200);
              } else if (param >= 0x10u) {
                next = std::min(200, tempo + static_cast<int>(param & 0x0Fu));
              } else if (param != 0u) {
                next = tempo - static_cast<int>(param);
                if (next < 0x80) next = 0x80;
              }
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

      // Delayed note start (SDy): the driver turns TF_START on when mod_tick == y.  We defer the key-on
      // to that tick, keeping the row's other state changes at tick 0.
      if (tickInRow > 0 && c.delayNotePending && tickInRow == c.delayNoteTicks && c.patNote < 120u) {
        finishNote(c, tick);
        c.delayNotePending = false;
        c.noteBasePitch64 = static_cast<int>(c.patNote) * 64;
        c.pitch64 = c.noteBasePitch64;
        c.noteActive = true;
        c.noteStartTick = tick;
        c.everStarted = true;
        c.fadeout = 255;
        c.envNode = 0;
        c.envTick = 0;
        c.envY = 0;
        c.keyOn = true;
        c.fade = false;
        noteStarted = true;
        startedNote = static_cast<int>(c.patNote);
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
      if (c.everStarted) {
        const int tuning64 = std::clamp(c.pitch64 - c.noteBasePitch64, -32768, 32767);
        if (!c.tuningEmitted || tuning64 != c.lastEmittedTuning) {
          pushTrackEvent(ch, controlEvent(tick, 0xA4u, "Tuning",
                                          {static_cast<std::uint8_t>(tuning64 & 0xFF),
                                           static_cast<std::uint8_t>((tuning64 >> 8) & 0xFF)}));
          c.lastEmittedTuning = tuning64;
          c.tuningEmitted = true;
        }
      }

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
        const int gain7 = snesModGain7(
            c.volume, c.cvolume, sample != nullptr ? sample->globalVolume : 64,
            ins != nullptr ? ins->globalVolume : 128, moduleGlobalVolume, envelope255, c.fadeout,
            moduleVolume);
        if (gain7 != c.lastEmittedVolume) {
          pushTrackEvent(ch, controlEvent(tick, 0xA8u, "Volume", {static_cast<std::uint8_t>(gain7)}));
          c.lastEmittedVolume = gain7;
        }
      }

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
