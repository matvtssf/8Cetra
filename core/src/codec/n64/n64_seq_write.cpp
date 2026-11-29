// Akao Sequencer — N64 MML/Audioseq sequence writer (implementation). See n64_seq_write.h for the contract,
// docs/167 §167.10 for the honest export story and docs/168 §168.11.4 for the O2 increment.
//
// THE MODEL'S OPCODE VOCABULARY IS READ HERE, THE TARGET'S IS NOT WRITTEN HERE. The canonical model's opcode
// bytes (0xA1 ProgramChange, 0xA3 Volume, ...) are the model's own documented vocabulary (docs/02 §2.16, the
// table in codec/akao/akao_seq.cpp); the N64 bytes this writer emits are found by reverse lookup of
// `MmlCommandKind`/`MmlNoteForm` in the ABI tables, so no N64 opcode literal appears in this file
// (docs/167 §167.2.2's rule).

#include "akseq/codec/n64/n64_seq_write.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

// =============================================================================================
// The canonical model's opcodes we map (docs/02 §2.16; the decoder's table is akio_seq.cpp:43-140).
// These are MODEL bytes, never target bytes.
// =============================================================================================
constexpr std::uint8_t kModelEnd = 0xA0;
constexpr std::uint8_t kModelProgramChange = 0xA1;
constexpr std::uint8_t kModelVolume = 0xA3;
constexpr std::uint8_t kModelPitchSlide = 0xA4;
constexpr std::uint8_t kModelOctave = 0xA5;
constexpr std::uint8_t kModelOctaveUp = 0xA6;
constexpr std::uint8_t kModelOctaveDown = 0xA7;
constexpr std::uint8_t kModelExpression = 0xA8;
constexpr std::uint8_t kModelExpressionFade = 0xA9;
constexpr std::uint8_t kModelPan = 0xAA;
constexpr std::uint8_t kModelPanFade = 0xAB;
constexpr std::uint8_t kModelAdsrFirst = 0xAD;
constexpr std::uint8_t kModelAdsrLast = 0xB2;
constexpr std::uint8_t kModelVibrato = 0xB4;
constexpr std::uint8_t kModelVibratoDepth = 0xB5;
constexpr std::uint8_t kModelVibratoOff = 0xB6;
constexpr std::uint8_t kModelAdsrAttackMode = 0xB7;
constexpr std::uint8_t kModelTremolo = 0xB8;
constexpr std::uint8_t kModelTremoloDepth = 0xB9;
constexpr std::uint8_t kModelTremoloOff = 0xBA;
constexpr std::uint8_t kModelAdsrSustainMode = 0xBB;
constexpr std::uint8_t kModelAdsrReleaseMode = 0xBF;
constexpr std::uint8_t kModelTranspose = 0xC0;
constexpr std::uint8_t kModelTransposeRel = 0xC1;
constexpr std::uint8_t kModelReverbOn = 0xC2;
constexpr std::uint8_t kModelReverbOff = 0xC3;
constexpr std::uint8_t kModelLoopAgain = 0xCA;
constexpr std::uint8_t kModelSlurOn = 0xCC;
constexpr std::uint8_t kModelSlurOff = 0xCD;
constexpr std::uint8_t kModelLegatoOn = 0xD0;
constexpr std::uint8_t kModelLegatoOff = 0xD1;
constexpr std::uint8_t kModelTuning = 0xD8;
constexpr std::uint8_t kModelTremoloDepthFade = 0xDE;
constexpr std::uint8_t kModelReverbDepth = 0xEA;
constexpr std::uint8_t kModelReverbDepthFade = 0xEB;
constexpr std::uint8_t kModelDrumOn = 0xEC;
constexpr std::uint8_t kModelDrumOff = 0xED;
constexpr std::uint8_t kModelJump = 0xEE;
constexpr std::uint8_t kModelTempo = 0xE8;
constexpr std::uint8_t kModelTempoFade = 0xE9;
constexpr std::uint8_t kModelLoopBranch = 0xF0;
constexpr std::uint8_t kModelLoopBreak = 0xF1;
constexpr std::uint8_t kModelOverlayOn = 0xF4;
constexpr std::uint8_t kModelOverlayOff = 0xF5;
constexpr std::uint8_t kModelOverlayBalance = 0xF6;
constexpr std::uint8_t kModelOverlayBalanceFade = 0xF7;
constexpr std::uint8_t kModelAlternateOn = 0xF8;
constexpr std::uint8_t kModelAlternateOff = 0xF9;
constexpr std::uint8_t kModelTimeSignature = 0xFD;
constexpr std::uint8_t kModelMeasure = 0xFE;
constexpr std::uint8_t kModelLoopStart = 0xC8;
constexpr std::uint8_t kModelLoopUntil = 0xC9;

// The model's tempo law (docs/77 §2, akio_effect_map.h:108): BPM = tempo_operand / 214.998204.
constexpr double kModelTempoDivisor = 214.998204;

// The ABI's inline-pitch space halves the opcode byte: 6 bits (docs/165 §6.3, docs/166 §5.3).
constexpr int kInlinePitchBits = 6;
constexpr int kInlinePitchMax = (1 << kInlinePitchBits) - 1;

// The address operand width every startchannel/startlayer uses: u16 big-endian, sequence-relative
// (docs/165 §5.3, docs/166 §4.2).
constexpr std::uint32_t kAddressLimit = 0xFFFFu;

std::string_view abiLabel(const MmlAbi& abi) noexcept {
  return abi.name.empty() ? std::string_view("unknown") : abi.name;
}

// =============================================================================================
// ABI table lookups — the only place a target command is selected. Deterministic: the lowest byte wins.
// =============================================================================================
struct RuleRef {
  int index = 0;
  const MmlOpRule* rule = nullptr;
  [[nodiscard]] bool ok() const noexcept { return rule != nullptr; }
};

[[nodiscard]] RuleRef findRule(const std::array<MmlOpRule, 256>& table,
                               std::span<const MmlCommandKind> kinds) noexcept {
  for (int i = 0; i < 256; ++i) {
    const MmlOpRule& row = table[static_cast<std::size_t>(i)];
    if (row.kind == MmlCommandKind::Unknown) continue;
    for (const MmlCommandKind kind : kinds) {
      if (row.kind == kind) return RuleRef{i, &row};
    }
  }
  return {};
}

// The same lookup restricted to UNMASKED rows. A value command must be carried as an ordinary operand, so a
// family whose first row is a masked form (OoT/MM CHAN `0x00|lo4 cdelay`, whose tick count is packed into the
// opcode's low nibble) must not win: the ABI also declares the plain `0xFD delay` row, and that is the form a
// writer can emit for an arbitrary tick count. Lowest index still wins among the eligible rows.
[[nodiscard]] RuleRef findUnmaskedRule(const std::array<MmlOpRule, 256>& table,
                                       std::span<const MmlCommandKind> kinds) noexcept {
  for (int i = 0; i < 256; ++i) {
    const MmlOpRule& row = table[static_cast<std::size_t>(i)];
    if (row.kind == MmlCommandKind::Unknown) continue;
    if (row.inlineMask != 0) continue;
    for (const MmlCommandKind kind : kinds) {
      if (row.kind == kind) return RuleRef{i, &row};
    }
  }
  return {};
}

[[nodiscard]] RuleRef findNoteRule(const std::array<MmlOpRule, 256>& table,
                                   std::span<const MmlNoteForm> forms) noexcept {
  for (int i = 0; i < 256; ++i) {
    const MmlOpRule& row = table[static_cast<std::size_t>(i)];
    if (row.noteForm == MmlNoteForm::None) continue;
    for (const MmlNoteForm form : forms) {
      if (row.noteForm == form) return RuleRef{i, &row};
    }
  }
  return {};
}

[[nodiscard]] bool tablesPopulated(const MmlAbi& abi) noexcept {
  for (const auto& table : {abi.sequenceRules, abi.channelRules, abi.layerRules}) {
    for (const MmlOpRule& row : table) {
      if (row.kind != MmlCommandKind::Unknown || row.noteForm != MmlNoteForm::None) return true;
    }
  }
  return false;
}

// =============================================================================================
// Byte emission
// =============================================================================================
[[nodiscard]] bool appendVar(std::vector<std::uint8_t>& out, int value, MmlVarEncoding encoding,
                             std::string* why) {
  if (encoding == MmlVarEncoding::None) {
    *why = "the ABI declares no variable-length operand encoding";
    return false;
  }
  if (value < 0 || value > 0x7FFF) {
    *why = "variable operand " + std::to_string(value) + " does not fit a 15-bit value";
    return false;
  }
  // Both documented encodings are the same byte shape: one byte below 0x80, else (0x80|hi7), lo
  // (docs/165 §5.2, docs/166 §4.2). Kept separate above so a future divergence has a home.
  if (value < 0x80) {
    out.push_back(static_cast<std::uint8_t>(value));
    return true;
  }
  out.push_back(static_cast<std::uint8_t>(0x80 | ((value >> 8) & 0x7F)));
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  return true;
}

// Append one target command: opcode (+ packed inline argument) then operands, validated against the ABI row.
//   argBytes >= 0: either ONE value encoded big-endian in that many bytes (signed values allowed), or exactly
//                  that many separate byte operands;
//   argBytes == -1: exactly one `var` operand.
[[nodiscard]] bool appendCommand(std::vector<std::uint8_t>& out, const MmlAbi& abi, RuleRef ref,
                                 std::uint8_t section, int inlineValue,
                                 std::span<const int> operands, std::string* why) {
  if (!ref.ok()) {
    *why = "the ABI table has no row for the command";
    return false;
  }
  const MmlOpRule& rule = *ref.rule;
  if ((rule.sections & section) == 0) {
    *why = std::string("the ") + rule.mnemonic + " row is not legal in this section";
    return false;
  }
  if (rule.inlineMask != 0) {
    if (inlineValue < 0 ||
        (static_cast<unsigned>(inlineValue) & ~static_cast<unsigned>(rule.inlineMask)) != 0) {
      *why = std::string("inline argument ") + std::to_string(inlineValue) + " does not fit the " +
             rule.mnemonic + " mask";
      return false;
    }
  } else if (inlineValue != 0) {
    *why = std::string("the ") + rule.mnemonic + " row takes no inline argument";
    return false;
  }

  std::vector<std::uint8_t> payload;
  if (rule.argBytes < 0) {
    if (operands.size() != 1) {
      *why = std::string("the ") + rule.mnemonic + " row takes exactly one variable operand";
      return false;
    }
    if (!appendVar(payload, operands[0], abi.varEncoding, why)) return false;
  } else if (rule.argBytes == 0) {
    if (!operands.empty()) {
      *why = std::string("the ") + rule.mnemonic + " row takes no operands";
      return false;
    }
  } else {
    const int width = rule.argBytes;
    if (operands.size() == 1) {
      const int value = operands[0];
      const long long low = width >= 4 ? -(1LL << 31) : -(1LL << (width * 8 - 1));
      const long long high = width >= 4 ? (1LL << 32) - 1 : (1LL << (width * 8)) - 1;
      if (value < low || value > high) {
        *why = std::string("operand ") + std::to_string(value) + " does not fit " + rule.mnemonic;
        return false;
      }
      const long long masked = value < 0 ? (value + (1LL << (width * 8))) : value;
      for (int k = width - 1; k >= 0; --k) {
        payload.push_back(static_cast<std::uint8_t>((masked >> (8 * k)) & 0xFF));
      }
    } else if (static_cast<int>(operands.size()) == width) {
      for (const int value : operands) {
        if (value < -128 || value > 255) {
          *why = std::string("byte operand ") + std::to_string(value) + " does not fit " + rule.mnemonic;
          return false;
        }
        payload.push_back(static_cast<std::uint8_t>(value & 0xFF));
      }
    } else {
      *why = std::string("the ") + rule.mnemonic + " row takes " + std::to_string(width) +
             " operand byte(s)";
      return false;
    }
  }

  std::uint8_t opcode = static_cast<std::uint8_t>(ref.index);
  if (rule.inlineMask != 0) {
    opcode = static_cast<std::uint8_t>(opcode | (inlineValue & rule.inlineMask));
  }
  out.push_back(opcode);
  out.insert(out.end(), payload.begin(), payload.end());
  return true;
}

// Append a note-family command. Note rows are special: their operand layout is declared by `MmlNoteForm`,
// not by `argBytes` (the note commands mix a leading `var` with one or two fixed bytes, docs/165 §6.3 /
// docs/166 §5.3), so the generic `appendCommand` above is not used for them.
[[nodiscard]] bool appendNoteCommand(std::vector<std::uint8_t>& out, const MmlAbi& abi, RuleRef ref,
                                     int inlinePitch, MmlNoteForm form, std::span<const int> operands,
                                     std::string* why) {
  if (!ref.ok()) {
    *why = "the ABI table has no row for the note form";
    return false;
  }
  const MmlOpRule& rule = *ref.rule;
  if (rule.noteForm != form) {
    *why = "the note row's form does not match the requested form";
    return false;
  }
  if ((rule.sections & kMmlSectionLayer) == 0 || rule.inlineMask == 0) {
    *why = "the note row is not a legal masked layer command";
    return false;
  }
  if (inlinePitch < 0 || (static_cast<unsigned>(inlinePitch) & ~static_cast<unsigned>(rule.inlineMask)) != 0) {
    *why = "the note's inline pitch does not fit the opcode mask";
    return false;
  }
  std::vector<std::uint8_t> payload;
  auto pushU8 = [&payload](int value) { payload.push_back(static_cast<std::uint8_t>(value & 0xFF)); };
  if (form == MmlNoteForm::Sm64Notedvg || form == MmlNoteForm::OotNotedvg) {
    if (operands.size() != 3) {
      *why = "the gated note form takes (delay, velocity, gate)";
      return false;
    }
    if (!appendVar(payload, operands[0], abi.varEncoding, why)) return false;
    pushU8(operands[1]);
    pushU8(operands[2]);
  } else if (form == MmlNoteForm::Sm64Notedv || form == MmlNoteForm::OotNotedv) {
    if (operands.size() != 2) {
      *why = "the full-length note form takes (delay, velocity)";
      return false;
    }
    if (!appendVar(payload, operands[0], abi.varEncoding, why)) return false;
    pushU8(operands[1]);
  } else if (form == MmlNoteForm::Sm64Notevg || form == MmlNoteForm::OotNotevg) {
    if (operands.size() != 2) {
      *why = "the no-delay note form takes (velocity, gate)";
      return false;
    }
    pushU8(operands[0]);
    pushU8(operands[1]);
  } else {
    *why = "the writer does not emit this note form";
    return false;
  }
  out.push_back(static_cast<std::uint8_t>(ref.index | (inlinePitch & rule.inlineMask)));
  out.insert(out.end(), payload.begin(), payload.end());
  return true;
}

// =============================================================================================
// Plans — the model is turned into three per-track command lists before a byte is written, so the
// cross-context timing (and the fault injector) is one place.
// =============================================================================================
enum class LayerItemKind : std::uint8_t {
  Note,
  Rest,
  LegatoOn,
  LegatoOff,
  LoopBegin,
  LoopEnd,
};

struct LayerItem {
  LayerItemKind kind = LayerItemKind::Note;
  std::int32_t tick = 0;
  std::int32_t delayToNext = 0;  // Note: ticks until the layer's next command
  int inlinePitch = 0;
  int velocity = 127;
  int gate = 0;                  // 0 = full-length form (the ABI's notedv/`0x40+p`)
  std::int32_t restTicks = 0;
  int loopCount = 0;
};

struct ChannelItem {
  MmlCommandKind kind = MmlCommandKind::Unknown;
  std::int32_t tick = 0;
  int inlineValue = 0;
  std::vector<int> operands;
  bool loopMarker = false;
  int order = 0;  // same-tick ordering: a loop marker opens before and closes after a command at its tick
};

struct TrackPlan {
  std::vector<ChannelItem> channel;
  std::vector<LayerItem> layer;
  std::int32_t layerEndTick = 0;
  std::int32_t channelEndTick = 0;
  int baseTranspose = 0;
};

struct TempoPoint {
  std::int32_t tick = 0;
  int bpm = 120;
};

constexpr std::uint8_t kSeq = kMmlSectionSequence;
constexpr std::uint8_t kChan = kMmlSectionChannel;
constexpr std::uint8_t kLayer = kMmlSectionLayer;

// Which target note forms can carry a full-length note (`gate == 0`) or an explicit gate.
struct NoteFormChoice {
  MmlNoteForm full = MmlNoteForm::None;
  MmlNoteForm gated = MmlNoteForm::None;
};

[[nodiscard]] NoteFormChoice noteFormsFor(const MmlAbi& abi) noexcept {
  switch (abi.id) {
    case MmlAbiId::Sm64:
      return {MmlNoteForm::Sm64Notedv, MmlNoteForm::Sm64Notedvg};
    case MmlAbiId::Oot:
    case MmlAbiId::Mm:
      return {MmlNoteForm::OotNotedv, MmlNoteForm::OotNotedvg};
    case MmlAbiId::Conker:       // no MML writer exists for the compact-sequence family
    case MmlAbiId::GoldenEye:    // (goldeneye.h owns its byte stream)
    case MmlAbiId::BanjoKazooie: // (banjo.h owns its byte stream)
    case MmlAbiId::Dk64:         // (dk64.h owns its byte stream)
    case MmlAbiId::BanjoTooie:   // (banjo_tooie.h owns its byte stream)
    case MmlAbiId::Unknown:
      break;
  }
  return {};
}

// A note's sounding ticks = its own duration plus the ties attached to it. Ties are model events that extend
// the preceding note; the MML form carries one gate, so they are folded.
struct NoteRun {
  std::size_t noteIndex = 0;
  std::int32_t soundingTicks = 0;
};

[[nodiscard]] bool isModelNote(const codec::akao::Event& e) noexcept {
  return e.category == codec::akao::Category::Note;
}
[[nodiscard]] bool isModelTie(const codec::akao::Event& e) noexcept {
  return e.category == codec::akao::Category::Tie;
}
[[nodiscard]] bool isModelRest(const codec::akao::Event& e) noexcept {
  return e.category == codec::akao::Category::Rest;
}
[[nodiscard]] bool isModelLoopStart(const codec::akao::Event& e) noexcept {
  return e.category == codec::akao::Category::Loop && e.opcode == kModelLoopStart;
}
[[nodiscard]] bool isModelLoopUntil(const codec::akao::Event& e) noexcept {
  return e.category == codec::akao::Category::Loop && e.opcode == kModelLoopUntil;
}

[[nodiscard]] int clampInt(int value, int low, int high) noexcept {
  return value < low ? low : (value > high ? high : value);
}

// Convert the model's tempo operand to the MML BPM byte. 0 = the model stated no usable tempo.
[[nodiscard]] int modelTempoToBpm(std::int32_t operand) noexcept {
  if (operand <= 0) return 0;
  const double bpm = static_cast<double>(operand) / kModelTempoDivisor;
  if (!(bpm > 0.0)) return 0;
  return clampInt(static_cast<int>(std::lround(bpm)), 1, 255);
}

// The inverse of the import's squared velocity bake (docs/167 G1): expression 0..127 -> velocity 0..127.
[[nodiscard]] int velocityFromExpression(int expression) noexcept {
  const int clamped = clampInt(expression, 0, 127);
  if (clamped <= 0) return 1;
  const int velocity = static_cast<int>(std::lround(127.0 * std::sqrt(static_cast<double>(clamped) / 127.0)));
  return clampInt(velocity, 1, 127);
}

// =============================================================================================
// Diagnostics: one sentence per class that actually occurred, in a fixed order (deterministic report).
// =============================================================================================
void appendDropDiagnostics(const N64WriteStats& stats, const MmlAbi& abi, N64WriteStats* out) {
  struct Line {
    int count;
    const char* text;
  };
  const std::array<Line, 17> lines{{
      {stats.droppedAdsrEvents,
       "ADSR field event(s) dropped: the envelope is bank data, not sequence data (docs/167 §167.4)"},
      {stats.droppedTremoloEvents, "tremolo event(s) dropped: neither ABI has a tremolo command"},
      {stats.droppedFadeEvents, "fade/depth event(s) dropped: the MML ABIs have no fade command"},
      {stats.droppedJumpEvents, "jump/branch event(s) dropped: the output is a linear script"},
      {stats.droppedDrumKitEvents, "drum-kit select event(s) dropped: the kit lives in the bank"},
      {stats.droppedMeterEvents, "meter event(s) dropped: the MML ABIs have no meter command"},
      {stats.droppedOverlayEvents, "overlay/alternate-voice event(s) dropped: model-only mechanisms"},
      {stats.droppedSlurEvents, "slur event(s) dropped: slur has no MML equivalent (legato is different)"},
      {stats.droppedOtherControlEvents, "control event(s) dropped: no MML command expresses them"},
      {stats.droppedUnknownEvents, "unknown model event(s) dropped (the model is not self-consistent)"},
      {stats.droppedChords, "simultaneous note(s) dropped: one layer is monophonic"},
      {stats.droppedOverlappingNotes,
       "overlapping note(s) shortened: the ABI's gate cannot sound past the next layer command"},
      {stats.droppedOutOfRangeNotes,
       "note(s) dropped: outside the ABI's 6-bit inline pitch space even after transposition"},
      {stats.droppedOrphanTies, "tie event(s) dropped: no preceding note on the track"},
      {stats.droppedUnmatchedLoopMarkers, "unmatched loop marker(s) dropped: the model's loop pair is broken"},
      {stats.droppedLoopChannelEvents,
       "channel event(s) inside a loop stayed single-pass: the channel loop repeats the ones it can express"},
      {0, "unused"},
  }};
  for (const Line& line : lines) {
    if (line.count > 0) {
      out->note(std::string(line.text) + " (" + std::to_string(line.count) + ")");
    }
  }
  out->note("abi: " + std::string(abiLabel(abi)) + "; one channel and one layer per model track");
}

}  // namespace

// =============================================================================================
// The write
// =============================================================================================
Result<std::vector<std::uint8_t>> writeMmlSequenceWithAbi(const codec::akao::Sequence& sequence,
                                                          const MmlAbi& abi,
                                                          const N64WriteOptions& options,
                                                          N64WriteStats* stats) {
  N64WriteStats scratch;
  N64WriteStats* out = (stats != nullptr) ? stats : &scratch;
  *out = N64WriteStats{};

  auto fail = [](Code code, std::string detail) {
    Result<std::vector<std::uint8_t>> result;
    result.error.code = code;
    result.error.detail = std::move(detail);
    return result;
  };

  if (abi.id == MmlAbiId::Unknown) {
    return fail(Code::UnsupportedValue, "the writer needs a known ABI id (Sm64/Oot/Mm)");
  }
  if (!tablesPopulated(abi)) {
    return fail(Code::UnsupportedValue,
                "the " + std::string(abiLabel(abi)) +
                    " ABI opcode tables are empty in this build (docs/168 §168.4 fills them); the writer "
                    "will not invent a byte");
  }
  if (sequence.tracks.empty()) {
    return fail(Code::UnsupportedValue, "the model has no tracks to write");
  }
  const int maxChannels = options.maxChannels > 0 ? options.maxChannels : abi.maxChannels;
  if (maxChannels <= 0) {
    return fail(Code::UnsupportedValue, "the ABI declares no channel limit");
  }
  if (static_cast<int>(sequence.tracks.size()) > maxChannels) {
    return fail(Code::UnsupportedValue,
                "the model has " + std::to_string(sequence.tracks.size()) + " tracks but the " +
                    std::string(abiLabel(abi)) + " ABI can address " + std::to_string(maxChannels) +
                    " channels; nothing was written (a truncated export would be a wrong import)");
  }

  const NoteFormChoice forms = noteFormsFor(abi);
  if (forms.full == MmlNoteForm::None || forms.gated == MmlNoteForm::None) {
    return fail(Code::UnsupportedValue,
                "the " + std::string(abiLabel(abi)) + " ABI table has no full-length/gated note form");
  }

  // ---- the structurally required commands: find every row now, so a missing one is a named refusal
  // before any byte exists rather than a half-written stream.
  struct Required {
    RuleRef muteBehavior;
    RuleRef muteScale;
    RuleRef masterVolume;
    RuleRef tempo;
    RuleRef initChannels;
    RuleRef startChannel;
    RuleRef delay;      // sequence-context Delay (var)
    RuleRef seqEnd;
    RuleRef channelDelay;
    RuleRef startLayer;
    RuleRef largeNotesOn;
    RuleRef channelEnd;
    RuleRef layerDelay;
    RuleRef layerEnd;
    RuleRef loopBegin;
    RuleRef loopEnd;
    RuleRef channelLoopBegin;
    RuleRef channelLoopEnd;
    RuleRef noteFull;
    RuleRef noteGated;
  } r;
  {
    constexpr std::array<MmlCommandKind, 1> kMuteBehavior{MmlCommandKind::MuteBehavior};
    constexpr std::array<MmlCommandKind, 1> kMuteScale{MmlCommandKind::MuteScale};
    constexpr std::array<MmlCommandKind, 1> kVolume{MmlCommandKind::Volume};
    constexpr std::array<MmlCommandKind, 1> kTempo{MmlCommandKind::Tempo};
    constexpr std::array<MmlCommandKind, 1> kInit{MmlCommandKind::InitChannels};
    constexpr std::array<MmlCommandKind, 1> kLoadChannel{MmlCommandKind::LoadChannel};
    constexpr std::array<MmlCommandKind, 1> kDelay{MmlCommandKind::Delay};
    constexpr std::array<MmlCommandKind, 1> kEnd{MmlCommandKind::End};
    constexpr std::array<MmlCommandKind, 1> kLoadLayer{MmlCommandKind::LoadLayer};
    constexpr std::array<MmlCommandKind, 1> kLargeNotes{MmlCommandKind::LargeNotesOn};
    constexpr std::array<MmlCommandKind, 1> kLoopBegin{MmlCommandKind::LoopBegin};
    constexpr std::array<MmlCommandKind, 1> kLoopEnd{MmlCommandKind::LoopEnd};
    r.muteBehavior = findRule(abi.sequenceRules, kMuteBehavior);
    r.muteScale = findRule(abi.sequenceRules, kMuteScale);
    r.masterVolume = findRule(abi.sequenceRules, kVolume);
    r.tempo = findRule(abi.sequenceRules, kTempo);
    r.initChannels = findRule(abi.sequenceRules, kInit);
    r.startChannel = findRule(abi.sequenceRules, kLoadChannel);
    r.delay = findUnmaskedRule(abi.sequenceRules, kDelay);
    r.seqEnd = findRule(abi.sequenceRules, kEnd);
    r.channelDelay = findUnmaskedRule(abi.channelRules, kDelay);
    r.startLayer = findRule(abi.channelRules, kLoadLayer);
    r.largeNotesOn = findRule(abi.channelRules, kLargeNotes);
    r.channelEnd = findRule(abi.channelRules, kEnd);
    r.layerDelay = findUnmaskedRule(abi.layerRules, kDelay);
    r.layerEnd = findRule(abi.layerRules, kEnd);
    r.loopBegin = findRule(abi.layerRules, kLoopBegin);
    r.loopEnd = findRule(abi.layerRules, kLoopEnd);
    r.channelLoopBegin = findRule(abi.channelRules, kLoopBegin);
    r.channelLoopEnd = findRule(abi.channelRules, kLoopEnd);
    r.noteFull = findNoteRule(abi.layerRules, std::span<const MmlNoteForm>(&forms.full, 1));
    r.noteGated = findNoteRule(abi.layerRules, std::span<const MmlNoteForm>(&forms.gated, 1));
  }

  struct Requirement {
    RuleRef ref;
    const char* what;
  };
  const std::array<Requirement, 20> required{{
      {r.muteBehavior, "MuteBehavior (sequence)"},
      {r.muteScale, "MuteScale (sequence)"},
      {r.masterVolume, "Volume (sequence)"},
      {r.tempo, "Tempo (sequence)"},
      {r.initChannels, "InitChannels (sequence)"},
      {r.startChannel, "LoadChannel (sequence)"},
      {r.delay, "Delay (sequence)"},
      {r.seqEnd, "End (sequence)"},
      {r.channelDelay, "Delay (channel)"},
      {r.startLayer, "LoadLayer (channel)"},
      {r.largeNotesOn, "LargeNotesOn (channel)"},
      {r.channelEnd, "End (channel)"},
      {r.channelLoopBegin, "LoopBegin (channel)"},
      {r.channelLoopEnd, "LoopEnd (channel)"},
      {r.layerDelay, "Delay (layer)"},
      {r.layerEnd, "End (layer)"},
      {r.loopBegin, "LoopBegin (layer)"},
      {r.loopEnd, "LoopEnd (layer)"},
      {r.noteFull, "the full-length note form"},
      {r.noteGated, "the gated note form"},
  }};
  for (const Requirement& req : required) {
    if (!req.ref.ok()) {
      return fail(Code::UnsupportedValue,
                  "the " + std::string(abiLabel(abi)) + " ABI table has no row for " + req.what +
                      "; the writer refuses rather than fabricating a byte (docs/167 §167.2.2)");
    }
  }


  // ---- gather the song-level tempo map from every track (tempo is a model-level event, but a track may
  // carry it; the writer's sequence script owns it).
  std::vector<TempoPoint> tempo;
  for (const codec::akao::Track& track : sequence.tracks) {
    for (const codec::akao::Event& e : track.events) {
      if (e.category != codec::akao::Category::Tempo) continue;
      if (e.opcode != kModelTempo) {
        ++out->droppedFadeEvents;  // 0xE9 TempoFade has no MML equivalent
        continue;
      }
      const int bpm = modelTempoToBpm(e.operand);
      if (bpm == 0) continue;
      tempo.push_back(TempoPoint{e.tick, bpm});
    }
  }
  std::stable_sort(tempo.begin(), tempo.end(),
                   [](const TempoPoint& a, const TempoPoint& b) { return a.tick < b.tick; });
  // de-duplicate same-tick points (the first wins, deterministically) and note conflicts
  {
    std::vector<TempoPoint> unique;
    for (const TempoPoint& p : tempo) {
      if (!unique.empty() && unique.back().tick == p.tick) {
        out->note("tempo conflict at tick " + std::to_string(p.tick) + ": kept " +
                  std::to_string(unique.back().bpm) + " BPM, dropped " + std::to_string(p.bpm));
        continue;
      }
      unique.push_back(p);
    }
    tempo.swap(unique);
  }
  if (tempo.empty()) {
    tempo.push_back(TempoPoint{0, clampInt(options.defaultTempoBpm, 1, 255)});
    out->note("no Tempo event in the model: wrote the caller's default " + std::to_string(tempo[0].bpm) +
              " BPM");
  }
  if (!tempo.empty() && tempo.front().tick != 0) {
    out->note("the first Tempo event is at tick " + std::to_string(tempo.front().tick) +
              "; the stream's tempo command is at tick 0");
  }
  for (TempoPoint& p : tempo) {
    if (p.bpm > 255) {
      p.bpm = 255;
      ++out->clampedTempo;
    }
    if (p.bpm < 1) p.bpm = 1;
  }

  // ---- build the per-track plans
  std::vector<TrackPlan> plans(sequence.tracks.size());
  std::int32_t songEndTick = 0;
  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const codec::akao::Track& track = sequence.tracks[trackIndex];
    TrackPlan& plan = plans[trackIndex];

    // copy events in tick order (stable: two events at one tick keep their model order)
    std::vector<const codec::akao::Event*> events;
    events.reserve(track.events.size());
    for (const codec::akao::Event& e : track.events) events.push_back(&e);
    std::stable_sort(events.begin(), events.end(),
                     [](const codec::akao::Event* a, const codec::akao::Event* b) {
                       return a->tick < b->tick;
                     });

    // loop pairing: LoopStart's matching LoopUntil, and the repeat count the model stored on the LoopUntil.
    std::vector<std::size_t> loopUntilFor(events.size(), events.size());
    std::vector<int> loopCountFor(events.size(), 0);
    {
      std::vector<std::size_t> stack;
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (isModelLoopStart(*events[i])) {
          if (static_cast<int>(stack.size()) >= abi.maxLoopDepth) {
            ++out->droppedUnmatchedLoopMarkers;
            continue;
          }
          stack.push_back(i);
        } else if (isModelLoopUntil(*events[i])) {
          if (stack.empty()) {
            ++out->droppedUnmatchedLoopMarkers;
            continue;
          }
          const std::size_t startIndex = stack.back();
          stack.pop_back();
          loopUntilFor[startIndex] = i;
          loopCountFor[startIndex] = clampInt(events[i]->operand, 1, 255);
        }
      }
      if (!stack.empty()) out->droppedUnmatchedLoopMarkers += static_cast<int>(stack.size());
    }

    // ---- first pass: the model's pitch span decides the layer's base transposition. The ABI's inline
    // pitch is 0..63 plus transpositions, so the layer is transposed to end at 63 and the low notes fall
    // into range when they can.
    int maxKey = -1;
    int minKey = 128;
    bool anyNote = false;
    for (const codec::akao::Event* e : events) {
      if (!isModelNote(*e)) continue;
      anyNote = true;
      maxKey = std::max(maxKey, static_cast<int>(e->key));
      minKey = std::min(minKey, static_cast<int>(e->key));
    }
    if (anyNote) {
      if (track.voiceKind == codec::akao::VoiceKind::Percussion) {
        plan.baseTranspose = 0;  // drum keys are indices, not pitches (transposition would change the hit)
      } else {
        // final pitch = inline + transposition, so the transposition that puts the highest note at the top
        // of the ABI's 6-bit field is (maxKey - 63), and inline = key - transposition.
        plan.baseTranspose = clampInt(maxKey - kInlinePitchMax, -128, 127);
        if (maxKey - minKey > kInlinePitchMax) {
          out->note("track " + std::to_string(trackIndex) + " spans " + std::to_string(maxKey - minKey) +
                    " semitones: the ABI's inline pitch field holds 63, so the notes outside the window "
                    "are dropped and counted");
        }
      }
    }

    // ---- expression events can become a note's velocity (the import's bake law, inverted). Build a map
    // tick -> expression value; a consumed entry is not emitted as a channel command.
    std::vector<std::pair<std::int32_t, int>> expressions;
    for (const codec::akao::Event* e : events) {
      if (e->category != codec::akao::Category::Control) continue;
      if (e->opcode != kModelExpression) continue;
      expressions.emplace_back(e->tick, clampInt(e->operand, 0, 127));
    }
    std::vector<std::int32_t> consumedExpressionTicks;
    auto takeExpressionAt = [&expressions](std::int32_t tick) -> std::optional<int> {
      for (std::size_t i = 0; i < expressions.size(); ++i) {
        if (expressions[i].first == tick) {
          const int value = expressions[i].second;
          expressions.erase(expressions.begin() + static_cast<std::ptrdiff_t>(i));
          return value;
        }
      }
      return std::nullopt;
    };

    // ---- second pass: split each event into the context that can express it
    int cumulativeSlide = 0;
    // THE PITCH-OFFSET STATE (the bend carry's export side, 2026-11-10 audit). The model's persistent
    // absolute pitch registers - 0xC0 Transpose, 0xD8 Tuning, and the 0xA4 slide accumulator - all name the
    // SAME frequency multiplier the source's channel freqScale register held. The ABIs have no transpose
    // register, so any movement of the sum is written as one static bend command (v = 127*st/12, the
    // ABI's 2^(v/127) table) or, beyond the bend's one octave, a freqscale command (v/32768 direct).
    // The inverse law of n64_import.cpp's carry: a bend the import wrote round-trips exactly, because
    // round(127 * (12*v/127) / 12) == v.
    int c0Semitones = 0;
    double d8Semitones = 0.0;
    int lastPitchOffsetPayload = -2000000000;  // dedupe: spellings change only when the sum moves
    const auto emitPitchOffset = [&](std::int32_t tick, double totalSt) {
      if (std::fabs(totalSt) <= 12.5) {
        const int bend = clampInt(static_cast<int>(std::lround(127.0 * totalSt / 12.0)), -127, 127);
        if (bend == lastPitchOffsetPayload) return;
        lastPitchOffsetPayload = bend;
        ChannelItem item;
        item.kind = MmlCommandKind::Bend;
        item.tick = tick;
        item.operands.push_back(bend);
        plan.channel.push_back(std::move(item));
      } else {
        const int raw16 =
            clampInt(static_cast<int>(std::lround(32768.0 * std::pow(2.0, totalSt / 12.0))), 1, 65535);
        if (raw16 == lastPitchOffsetPayload) return;
        lastPitchOffsetPayload = raw16;
        ChannelItem item;
        item.kind = MmlCommandKind::FreqScale;
        item.tick = tick;
        item.operands.push_back((raw16 >> 8) & 0xFF);
        item.operands.push_back(raw16 & 0xFF);
        plan.channel.push_back(std::move(item));
      }
      ++out->bendEvents;
    };
    std::size_t previousNote = events.size();

    // A small ordered list of "layer timed things" first (notes/rests/legato/loops), then the deltas are
    // computed once the order is known.
    struct RawLayer {
      LayerItemKind kind = LayerItemKind::Note;
      std::int32_t tick = 0;
      std::int32_t duration = 0;
      int key = 0;
      int velocity = 127;
      int loopCount = 0;
    };
    std::vector<RawLayer> rawLayer;
    std::vector<std::pair<std::int32_t, int>> legatoAt;  // tick, on=1/off=0

    for (std::size_t i = 0; i < events.size(); ++i) {
      const codec::akao::Event& e = *events[i];

      if (isModelNote(e)) {
        previousNote = rawLayer.size();
        RawLayer item;
        item.kind = LayerItemKind::Note;
        item.tick = e.tick;
        item.duration = std::max(1, e.duration);
        item.key = static_cast<int>(e.key);
        const std::optional<int> expression =
            options.deriveVelocityFromExpression ? takeExpressionAt(e.tick) : std::nullopt;
        if (expression.has_value()) {
          item.velocity = velocityFromExpression(*expression);
          ++out->velocityFromExpression;
          consumedExpressionTicks.push_back(e.tick);
        } else {
          item.velocity = clampInt(static_cast<int>(options.defaultVelocity), 1, 127);
        }
        rawLayer.push_back(item);
        continue;
      }
      if (isModelTie(e)) {
        if (previousNote >= rawLayer.size()) {
          ++out->droppedOrphanTies;
          continue;
        }
        rawLayer[previousNote].duration += std::max(1, e.duration);
        ++out->tiesFolded;
        continue;
      }
      if (isModelRest(e)) {
        RawLayer item;
        item.kind = LayerItemKind::Rest;
        item.tick = e.tick;
        item.duration = std::max(1, e.duration);
        rawLayer.push_back(item);
        continue;
      }
      if (isModelLoopStart(e)) {
        if (loopUntilFor[i] == events.size()) continue;  // already counted as unmatched
        RawLayer item;
        item.kind = LayerItemKind::LoopBegin;
        item.tick = e.tick;
        item.loopCount = loopCountFor[i];
        rawLayer.push_back(item);
        continue;
      }
      if (isModelLoopUntil(e)) {
        RawLayer item;
        item.kind = LayerItemKind::LoopEnd;
        item.tick = e.tick;
        rawLayer.push_back(item);
        continue;
      }
      if (e.category == codec::akao::Category::Control) {
        const std::uint8_t op = e.opcode;
        if (op == kModelLegatoOn || op == kModelLegatoOff) {
          legatoAt.emplace_back(e.tick, op == kModelLegatoOn ? 1 : 0);
          ++out->legatoEvents;
          continue;
        }
        if (op == kModelOctave || op == kModelOctaveUp || op == kModelOctaveDown ||
            op == kModelTransposeRel) {
          ++out->transposeFolded;  // the note keys are already absolute; nothing needs emitting
          continue;
        }
        if (op == kModelTranspose) {
          // PITCH STATE, not a fold (2026-11-10): the N64 import writes the bend carry here and a foreign
          // model's 0xC0 (an FF7 driver transpose) is the same register - both must reach the ABI as a
          // bend, or every bent passage exports at the un-bent pitch.
          c0Semitones = static_cast<std::int8_t>(e.raw[0]);
          emitPitchOffset(e.tick, c0Semitones + d8Semitones + cumulativeSlide);
          continue;
        }
        if (op == kModelTuning) {
          d8Semitones = static_cast<double>(static_cast<std::int8_t>(e.raw[0])) * 12.0 / 128.0;
          emitPitchOffset(e.tick, c0Semitones + d8Semitones + cumulativeSlide);
          continue;
        }
        if (op == kModelAdsrFirst + 0 || (op >= kModelAdsrFirst && op <= kModelAdsrLast) ||
            op == kModelAdsrAttackMode || op == kModelAdsrSustainMode || op == kModelAdsrReleaseMode) {
          ++out->droppedAdsrEvents;
          continue;
        }
        if (op == kModelTremolo || op == kModelTremoloDepth || op == kModelTremoloOff ||
            op == kModelTremoloDepthFade) {
          ++out->droppedTremoloEvents;
          continue;
        }
        if (op == kModelSlurOn || op == kModelSlurOff) {
          ++out->droppedSlurEvents;
          continue;
        }
        if (op == kModelDrumOn || op == kModelDrumOff) {
          ++out->droppedDrumKitEvents;
          continue;
        }
        if (op == kModelExpressionFade || op == kModelPanFade || op == kModelReverbDepth ||
            op == kModelReverbDepthFade) {
          ++out->droppedFadeEvents;
          continue;
        }
        if (op == kModelOverlayOn || op == kModelOverlayOff || op == kModelOverlayBalance ||
            op == kModelOverlayBalanceFade || op == kModelAlternateOn || op == kModelAlternateOff ||
            op == kModelLoopAgain) {
          ++out->droppedOverlayEvents;
          continue;
        }
        if (op == kModelProgramChange) {
          ChannelItem item;
          item.kind = MmlCommandKind::Instrument;
          item.tick = e.tick;
          item.operands.push_back(static_cast<int>(e.operand) & 0xFF);
          plan.channel.push_back(std::move(item));
          ++out->programChanges;
          continue;
        }
        if (op == kModelVolume) {
          ChannelItem item;
          item.kind = MmlCommandKind::Volume;
          item.tick = e.tick;
          item.operands.push_back(clampInt(static_cast<int>(e.operand), 0, 127));
          plan.channel.push_back(std::move(item));
          ++out->volumeEvents;
          continue;
        }
        if (op == kModelExpression) {
          // A same-tick note already turned this expression into its velocity; only an expression no note
          // consumed is carried as the ABI's volume-scale command.
          const bool consumed =
              std::find(consumedExpressionTicks.begin(), consumedExpressionTicks.end(), e.tick) !=
              consumedExpressionTicks.end();
          if (consumed) continue;
          ChannelItem item;
          item.kind = MmlCommandKind::VolumeScale;
          item.tick = e.tick;
          item.operands.push_back(clampInt(static_cast<int>(e.operand), 0, 127));
          plan.channel.push_back(std::move(item));
          ++out->expressionEvents;
          continue;
        }
        if (op == kModelPan) {
          ChannelItem item;
          item.kind = MmlCommandKind::Pan;
          item.tick = e.tick;
          item.operands.push_back(clampInt(static_cast<int>(e.operand), 0, 127));
          plan.channel.push_back(std::move(item));
          ++out->panEvents;
          continue;
        }
        if (op == kModelReverbOn || op == kModelReverbOff) {
          ChannelItem item;
          item.kind = MmlCommandKind::Reverb;
          item.tick = e.tick;
          item.operands.push_back(op == kModelReverbOn ? 127 : 0);
          plan.channel.push_back(std::move(item));
          ++out->reverbEvents;
          continue;
        }
        if (op == kModelPitchSlide) {
          // (length, signed semitones): the ABIs' bend is a static frequency multiplier, so the writer
          // keeps the cumulative offset and drops the ramp (a counted approximation, docs/167 §167.4 G5).
          const int semitones = static_cast<std::int8_t>(e.raw[1]);
          if (options.slidesAsBend) {
            cumulativeSlide += semitones;
            emitPitchOffset(e.tick, c0Semitones + d8Semitones + cumulativeSlide);
          } else {
            ++out->droppedOtherControlEvents;
          }
          continue;
        }
        if (op == kModelVibrato) {
          // (duration, rate, shape): the ABI has rate and delay commands; shape has no home.
          ChannelItem delayItem;
          delayItem.kind = MmlCommandKind::VibratoDelay;
          delayItem.tick = e.tick;
          delayItem.operands.push_back(clampInt(static_cast<int>(e.raw[0]), 0, 255));
          ChannelItem rateItem;
          rateItem.kind = MmlCommandKind::VibratoFreq;
          rateItem.tick = e.tick;
          rateItem.operands.push_back(clampInt(static_cast<int>(e.raw[1]), 0, 255));
          plan.channel.push_back(std::move(delayItem));
          plan.channel.push_back(std::move(rateItem));
          ++out->vibratoEvents;
          continue;
        }
        if (op == kModelVibratoDepth) {
          ChannelItem item;
          item.kind = MmlCommandKind::VibratoDepth;
          item.tick = e.tick;
          item.operands.push_back(clampInt(static_cast<int>(e.raw[0]), 0, 255));
          plan.channel.push_back(std::move(item));
          ++out->vibratoEvents;
          continue;
        }
        if (op == kModelVibratoOff) {
          ChannelItem item;
          item.kind = MmlCommandKind::VibratoDepth;
          item.tick = e.tick;
          item.operands.push_back(0);
          plan.channel.push_back(std::move(item));
          ++out->vibratoEvents;
          continue;
        }
        // any other Control opcode: a counted drop, never a silent one
        ++out->droppedOtherControlEvents;
        continue;
      }
      if (e.category == codec::akao::Category::Jump) {
        ++out->droppedJumpEvents;
        continue;
      }
      if (e.category == codec::akao::Category::Meter) {
        ++out->droppedMeterEvents;
        continue;
      }
      if (e.category == codec::akao::Category::Tempo) continue;  // gathered above
      if (e.category == codec::akao::Category::End) continue;    // implicit at section end
      ++out->droppedUnknownEvents;
    }

    // ---- channel loop markers: a loop whose span contains at least one channel command must repeat it,
    // or the repeated section would keep the first pass's volume/pan/etc. Only emit where it has a body.
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (!isModelLoopStart(*events[i])) continue;
      if (loopUntilFor[i] == events.size()) continue;
      const std::int32_t startTick = events[i]->tick;
      const std::int32_t endTick = events[loopUntilFor[i]]->tick;
      bool hasChannelEvent = false;
      for (const ChannelItem& item : plan.channel) {
        if (item.loopMarker) continue;
        if (item.tick >= startTick && item.tick < endTick) {
          hasChannelEvent = true;
          break;
        }
      }
      if (!hasChannelEvent) continue;
      ChannelItem begin;
      begin.kind = MmlCommandKind::LoopBegin;
      begin.tick = startTick;
      begin.inlineValue = 0;
      begin.operands.push_back(clampInt(loopCountFor[i], 1, 255));
      begin.loopMarker = true;
      begin.order = -1;
      ChannelItem end;
      end.kind = MmlCommandKind::LoopEnd;
      end.tick = endTick;
      end.loopMarker = true;
      end.order = 1;
      plan.channel.push_back(std::move(begin));
      plan.channel.push_back(std::move(end));
    }
    std::stable_sort(plan.channel.begin(), plan.channel.end(),
                     [](const ChannelItem& a, const ChannelItem& b) {
                       if (a.tick != b.tick) return a.tick < b.tick;
                       return a.order < b.order;
                     });

    // ---- layer: deltas to the next timed layer item
    std::vector<std::int32_t> itemEnds;  // tick + own length, to compute the track's layer end
    for (std::size_t i = 0; i < rawLayer.size(); ++i) {
      const RawLayer& raw = rawLayer[i];
      LayerItem item;
      item.tick = raw.tick;
      item.kind = raw.kind;
      item.loopCount = raw.loopCount;
      item.restTicks = raw.duration;
      switch (raw.kind) {
        case LayerItemKind::Note: {
          // the pitch must land in the ABI's inline space: final = inline + transposition
          const int pitch = raw.key - plan.baseTranspose;
          if (pitch < 0 || pitch > kInlinePitchMax) {
            ++out->droppedOutOfRangeNotes;
            continue;
          }
          item.inlinePitch = pitch;
          item.velocity = clampInt(raw.velocity, 1, 127);
          // find the next timed layer item (a note/rest/loop marker at a later tick)
          std::int32_t nextTick = -1;
          for (std::size_t j = i + 1; j < rawLayer.size(); ++j) {
            if (rawLayer[j].tick > raw.tick) {
              nextTick = rawLayer[j].tick;
              break;
            }
          }
          std::int32_t delay = 0;
          if (nextTick > raw.tick) {
            delay = nextTick - raw.tick;
          } else {
            delay = std::max<std::int32_t>(1, track.endTick - raw.tick);
            if (delay == 1 && track.endTick <= raw.tick) {
              delay = std::max<std::int32_t>(1, raw.duration);
              ++out->droppedOverlappingNotes;
            }
          }
          // A note with no room to the next layer command cannot sound its written length: shorten it and
          // count the loss (the ABI's gate cannot sound past the next command).
          std::int32_t sounding = raw.duration;
          if (sounding > delay) {
            sounding = delay;
            ++out->droppedOverlappingNotes;
          }
          if (sounding <= 0) sounding = 1;
          if (delay <= 0) delay = sounding;
          item.delayToNext = delay;
          if (sounding >= delay) {
            item.gate = 0;  // full-length form
          } else {
            int gate = static_cast<int>(std::lround(256.0 * static_cast<double>(sounding) /
                                                    static_cast<double>(delay)));
            if (gate < 1) gate = 1;
            if (gate > 255) {
              gate = 255;
              ++out->clampedGates;
            }
            item.gate = gate;
          }
          itemEnds.push_back(raw.tick + sounding);
          ++out->notes;
          break;
        }
        case LayerItemKind::Rest: {
          item.restTicks = raw.duration;
          itemEnds.push_back(raw.tick + raw.duration);
          ++out->rests;
          break;
        }
        case LayerItemKind::LoopBegin: {
          item.loopCount = clampInt(raw.loopCount, 1, 255);
          if (raw.loopCount > 255) ++out->clampedLoopCounts;
          itemEnds.push_back(raw.tick);
          ++out->loopPairs;
          break;
        }
        case LayerItemKind::LoopEnd: {
          itemEnds.push_back(raw.tick);
          break;
        }
        case LayerItemKind::LegatoOn:
        case LayerItemKind::LegatoOff: {
          itemEnds.push_back(raw.tick);
          break;
        }
      }
      plan.layer.push_back(std::move(item));
    }
    // legato events become layer items at their tick
    for (const auto& [tick, on] : legatoAt) {
      LayerItem item;
      item.kind = on != 0 ? LayerItemKind::LegatoOn : LayerItemKind::LegatoOff;
      item.tick = tick;
      plan.layer.push_back(std::move(item));
    }
    std::stable_sort(plan.layer.begin(), plan.layer.end(),
                     [](const LayerItem& a, const LayerItem& b) { return a.tick < b.tick; });

    std::int32_t layerEnd = track.endTick;
    for (const std::int32_t end : itemEnds) layerEnd = std::max(layerEnd, end);
    std::int32_t channelEnd = layerEnd;
    if (!plan.channel.empty()) channelEnd = std::max(channelEnd, plan.channel.back().tick);
    plan.layerEndTick = layerEnd;
    plan.channelEndTick = channelEnd;
    songEndTick = std::max(songEndTick, channelEnd);
  }

  // =============================================================================================
  // Emit. Sections are [sequence][channel 0][layer 0][channel 1][layer 1]...; the sequence-relative start
  // addresses are patched after the sizes are known (fixed 2-byte operands, so sizes do not depend on the
  // values).
  // =============================================================================================
  auto sectionName = [](std::uint8_t section) {
    switch (section) {
      case kSeq: return "sequence";
      case kChan: return "channel";
      case kLayer: return "layer";
      default: return "?";
    }
  };
  auto emit = [&](std::vector<std::uint8_t>& bytes, std::uint8_t section, RuleRef ref, int inlineValue,
                  std::span<const int> operands, bool required, std::string* why) -> bool {
    if (!appendCommand(bytes, abi, ref, section, inlineValue, operands, why)) {
      if (!required) {
        ++out->droppedOtherControlEvents;
        out->note(std::string("dropped an optional ") + sectionName(section) +
                  " command: " + *why);
        return false;
      }
      return false;
    }
    switch (section) {
      case kSeq: ++out->sequenceEvents; break;
      case kChan: ++out->channelEvents; break;
      default: ++out->layerEvents; break;
    }
    return true;
  };

  std::vector<std::uint8_t> seqBytes;
  std::vector<std::size_t> channelStartPatch;
  std::string why;

  // ---- sequence preamble
  {
    const int mute = clampInt(static_cast<int>(options.muteBehavior), 0, 255);
    if (!emit(seqBytes, kSeq, r.muteBehavior, 0, std::span<const int>(&mute, 1), true, &why)) {
      return fail(Code::UnsupportedValue, "sequence MuteBehavior: " + why);
    }
    const int scale = clampInt(static_cast<int>(options.muteScale), -128, 255);
    if (!emit(seqBytes, kSeq, r.muteScale, 0, std::span<const int>(&scale, 1), true, &why)) {
      return fail(Code::UnsupportedValue, "sequence MuteScale: " + why);
    }
    if (options.emitMasterVolume) {
      const int volume = clampInt(static_cast<int>(options.masterVolume), 0, 255);
      if (!emit(seqBytes, kSeq, r.masterVolume, 0, std::span<const int>(&volume, 1), false, &why)) {
        // not a hard fail: the writer reports the drop and continues (a missing master volume is audible
        // but the stream is still valid)
      }
    }
    // initial tempo at tick 0
    const int initialBpm = tempo.front().bpm;
    if (!emit(seqBytes, kSeq, r.tempo, 0, std::span<const int>(&initialBpm, 1), true, &why)) {
      return fail(Code::UnsupportedValue, "sequence Tempo: " + why);
    }
    ++out->tempoEvents;
    const int mask = static_cast<int>((std::uint32_t{1} << sequence.tracks.size()) - 1u);
    if (!emit(seqBytes, kSeq, r.initChannels, 0, std::span<const int>(&mask, 1), true, &why)) {
      return fail(Code::UnsupportedValue, "sequence InitChannels: " + why);
    }
    for (std::size_t i = 0; i < sequence.tracks.size(); ++i) {
      const int address = 0;
      if (!emit(seqBytes, kSeq, r.startChannel, static_cast<int>(i),
                std::span<const int>(&address, 1), true, &why)) {
        return fail(Code::UnsupportedValue, "sequence LoadChannel: " + why);
      }
      channelStartPatch.push_back(seqBytes.size() - 2);  // the address operand is the last two bytes
    }
  }

  // ---- channel + layer scripts
  std::vector<std::vector<std::uint8_t>> channelBytes(sequence.tracks.size());
  std::vector<std::vector<std::uint8_t>> layerBytes(sequence.tracks.size());
  std::vector<std::size_t> layerStartPatch(sequence.tracks.size(), 0);
  for (std::size_t i = 0; i < sequence.tracks.size(); ++i) {
    const TrackPlan& plan = plans[i];

    // layer script: base transposition, then the timed layer items, then a trailing delay and End
    std::vector<std::uint8_t>& layer = layerBytes[i];
    if (plan.baseTranspose != 0) {
      constexpr std::array<MmlCommandKind, 1> kTranspose{MmlCommandKind::Transpose};
      const RuleRef transposeRow = findRule(abi.layerRules, kTranspose);
      if (transposeRow.ok()) {
        const int value = plan.baseTranspose;
        if (!emit(layer, kLayer, transposeRow, 0, std::span<const int>(&value, 1), false, &why)) {
          return fail(Code::UnsupportedValue, "layer Transpose: " + why);
        }
      } else {
        out->note("the ABI has no layer transpose command: the track's notes are written untransposed and "
                  "the ones outside the inline pitch space are dropped");
      }
    }
    std::size_t lastNoteIndex = plan.layer.size();
    for (std::size_t itemIndex = 0; itemIndex < plan.layer.size(); ++itemIndex) {
      if (plan.layer[itemIndex].kind == LayerItemKind::Note) lastNoteIndex = itemIndex;
    }
    std::int32_t cursor = 0;
    for (std::size_t itemIndex = 0; itemIndex < plan.layer.size(); ++itemIndex) {
      const LayerItem& item = plan.layer[itemIndex];
      if (item.tick > cursor) {
        const int delta = item.tick - cursor;
        if (!emit(layer, kLayer, r.layerDelay, 0, std::span<const int>(&delta, 1), true, &why)) {
          return fail(Code::UnsupportedValue, "layer Delay: " + why);
        }
        cursor = item.tick;
      }
      switch (item.kind) {
        case LayerItemKind::Note: {
#ifdef AKSEQ_N64_WRITE_FAULTS
          // Deliberate-break build only (see the header): a fault alters what is emitted, never the ABI
          // lookup, so the structural validator always sees a well-formed stream that is WRONG about the
          // model — exactly what the acceptance check must catch.
          if (options.testFault == N64WriteOptions::TestFault::DropLastNote && itemIndex == lastNoteIndex) {
            break;
          }
          const bool forceFullForm = options.testFault == N64WriteOptions::TestFault::DropNoteGate;
          const int delay =
              item.delayToNext +
              (options.testFault == N64WriteOptions::TestFault::ShiftDelays ? 1 : 0);
#else
          const bool forceFullForm = false;
          const int delay = item.delayToNext;
#endif
          const MmlNoteForm form = (item.gate == 0 || forceFullForm) ? forms.full : forms.gated;
          RuleRef row = (item.gate == 0 || forceFullForm) ? r.noteFull : r.noteGated;
          std::vector<int> operands;
          if (form == MmlNoteForm::Sm64Notedvg || form == MmlNoteForm::OotNotedvg) {
            operands.push_back(delay);
            operands.push_back(item.velocity);
            operands.push_back(item.gate);
          } else {
            operands.push_back(delay);
            operands.push_back(item.velocity);
          }
          if (!appendNoteCommand(layer, abi, row, item.inlinePitch, form, operands, &why)) {
            return fail(Code::UnsupportedValue, "layer note: " + why);
          }
          ++out->layerEvents;
          cursor += delay;
          break;
        }
        case LayerItemKind::Rest: {
          if (!emit(layer, kLayer, r.layerDelay, 0, std::span<const int>(&item.restTicks, 1), true,
                    &why)) {
            return fail(Code::UnsupportedValue, "layer Delay (rest): " + why);
          }
          cursor += item.restTicks;
          break;
        }
        case LayerItemKind::LoopBegin: {
          if (!emit(layer, kLayer, r.loopBegin, 0, std::span<const int>(&item.loopCount, 1), true,
                    &why)) {
            return fail(Code::UnsupportedValue, "layer LoopBegin: " + why);
          }
          break;
        }
        case LayerItemKind::LoopEnd: {
          if (!emit(layer, kLayer, r.loopEnd, 0, {}, true, &why)) {
            return fail(Code::UnsupportedValue, "layer LoopEnd: " + why);
          }
          break;
        }
        case LayerItemKind::LegatoOn:
        case LayerItemKind::LegatoOff: {
          constexpr std::array<MmlCommandKind, 1> kOn{MmlCommandKind::Legato};
          constexpr std::array<MmlCommandKind, 1> kOff{MmlCommandKind::LegatoOff};
          const RuleRef row = findRule(abi.layerRules, item.kind == LayerItemKind::LegatoOn
                                                          ? std::span<const MmlCommandKind>(kOn)
                                                          : std::span<const MmlCommandKind>(kOff));
          if (row.ok()) {
            if (!emit(layer, kLayer, row, 0, {}, false, &why)) {
              out->note("layer legato: " + why);
            }
          } else {
            ++out->droppedOtherControlEvents;
            out->note("dropped a legato command: the ABI has no legato row");
          }
          break;
        }
      }
    }
    if (cursor < plan.layerEndTick) {
      const int tail = plan.layerEndTick - cursor;
      if (!emit(layer, kLayer, r.layerDelay, 0, std::span<const int>(&tail, 1), true, &why)) {
        return fail(Code::UnsupportedValue, "layer Delay (tail): " + why);
      }
      cursor = plan.layerEndTick;
    }
    if (!emit(layer, kLayer, r.layerEnd, 0, {}, true, &why)) {
      return fail(Code::UnsupportedValue, "layer End: " + why);
    }

    // channel script: a Delay to each channel command's tick, the layer start at tick 0, End at the end
    std::vector<std::uint8_t>& channel = channelBytes[i];
    std::int32_t channelCursor = 0;
    {
      // Both ABIs start a channel in SHORT-notes mode and every corpus channel switches to the large-note
      // operand layout before starting its layers (docs/165 §4.7: `chan_largenoteson` 230x; docs/166 §4.5:
      // the OoT corpus is 100% `noshort`). Without this command the layer bytes this writer emits would be
      // read in the wrong operand layout, so it is a REQUIRED row, not an optional one.
      if (!emit(channel, kChan, r.largeNotesOn, 0, {}, true, &why)) {
        return fail(Code::UnsupportedValue, "channel LargeNotesOn: " + why);
      }
      // start the layer at tick 0, then carry the channel commands
      const int address = 0;
      if (!emit(channel, kChan, r.startLayer, 0, std::span<const int>(&address, 1), true, &why)) {
        return fail(Code::UnsupportedValue, "channel LoadLayer: " + why);
      }
      layerStartPatch[i] = channel.size() - 2;  // the address operand is the last two bytes
      for (const ChannelItem& item : plan.channel) {
        if (item.tick > channelCursor) {
          const int delta = item.tick - channelCursor;
          if (!emit(channel, kChan, r.channelDelay, 0, std::span<const int>(&delta, 1), true, &why)) {
            return fail(Code::UnsupportedValue, "channel Delay: " + why);
          }
          channelCursor = item.tick;
        }
        if (item.loopMarker) {
          const RuleRef row = item.kind == MmlCommandKind::LoopBegin ? r.channelLoopBegin
                                                                     : r.channelLoopEnd;
          const std::span<const int> operands =
              item.kind == MmlCommandKind::LoopBegin ? std::span<const int>(item.operands)
                                                     : std::span<const int>();
          if (!emit(channel, kChan, row, item.inlineValue, operands, true, &why)) {
            return fail(Code::UnsupportedValue, "channel loop marker: " + why);
          }
          continue;
        }
        constexpr std::array<MmlCommandKind, 1> kInstrument{MmlCommandKind::Instrument};
        constexpr std::array<MmlCommandKind, 1> kVolume{MmlCommandKind::Volume};
        constexpr std::array<MmlCommandKind, 1> kVolumeScale{MmlCommandKind::VolumeScale};
        constexpr std::array<MmlCommandKind, 1> kPan{MmlCommandKind::Pan};
        constexpr std::array<MmlCommandKind, 1> kReverb{MmlCommandKind::Reverb};
        constexpr std::array<MmlCommandKind, 1> kBend{MmlCommandKind::Bend};
        constexpr std::array<MmlCommandKind, 1> kVibFreq{MmlCommandKind::VibratoFreq};
        constexpr std::array<MmlCommandKind, 1> kVibDepth{MmlCommandKind::VibratoDepth};
        constexpr std::array<MmlCommandKind, 1> kVibDelay{MmlCommandKind::VibratoDelay};
        std::span<const MmlCommandKind> kinds;
        switch (item.kind) {
          case MmlCommandKind::Instrument: kinds = kInstrument; break;
          case MmlCommandKind::Volume: kinds = kVolume; break;
          case MmlCommandKind::VolumeScale: kinds = kVolumeScale; break;
          case MmlCommandKind::Pan: kinds = kPan; break;
          case MmlCommandKind::Reverb: kinds = kReverb; break;
          case MmlCommandKind::Bend: kinds = kBend; break;
          case MmlCommandKind::VibratoFreq: kinds = kVibFreq; break;
          case MmlCommandKind::VibratoDepth: kinds = kVibDepth; break;
          case MmlCommandKind::VibratoDelay: kinds = kVibDelay; break;
          default: kinds = {}; break;
        }
        RuleRef row;
        if (!kinds.empty()) row = findRule(abi.channelRules, kinds);
        if (!row.ok()) {
          ++out->droppedOtherControlEvents;
          out->note(std::string("dropped an optional channel command: the ABI has no row for ") +
                    sectionName(kChan) + " kind " + std::to_string(static_cast<int>(item.kind)));
          continue;
        }
        std::vector<int> operands = item.operands;
        if (!emit(channel, kChan, row, item.inlineValue, operands, false, &why)) {
          out->note(std::string("dropped an optional channel command: ") + why);
          ++out->droppedOtherControlEvents;
        }
      }
      if (channelCursor < plan.channelEndTick) {
        const int tail = plan.channelEndTick - channelCursor;
        if (!emit(channel, kChan, r.channelDelay, 0, std::span<const int>(&tail, 1), true, &why)) {
          return fail(Code::UnsupportedValue, "channel Delay (tail): " + why);
        }
        channelCursor = plan.channelEndTick;
      }
      if (!emit(channel, kChan, r.channelEnd, 0, {}, true, &why)) {
        return fail(Code::UnsupportedValue, "channel End: " + why);
      }
    }
  }

  // ---- remaining tempo changes in the sequence script, then the end-of-song delay + End
  {
    std::int32_t sequenceCursor = 0;
    for (std::size_t t = 1; t < tempo.size(); ++t) {
      if (tempo[t].tick <= sequenceCursor) continue;
      const int delta = tempo[t].tick - sequenceCursor;
      if (!emit(seqBytes, kSeq, r.delay, 0, std::span<const int>(&delta, 1), true, &why)) {
        return fail(Code::UnsupportedValue, "sequence Delay (tempo): " + why);
      }
      sequenceCursor = tempo[t].tick;
      const int bpm = tempo[t].bpm;
      if (!emit(seqBytes, kSeq, r.tempo, 0, std::span<const int>(&bpm, 1), true, &why)) {
        return fail(Code::UnsupportedValue, "sequence Tempo: " + why);
      }
      ++out->tempoEvents;
    }
    if (sequenceCursor < songEndTick) {
      const int tail = songEndTick - sequenceCursor;
      if (!emit(seqBytes, kSeq, r.delay, 0, std::span<const int>(&tail, 1), true, &why)) {
        return fail(Code::UnsupportedValue, "sequence Delay (tail): " + why);
      }
      sequenceCursor = songEndTick;
    }
    if (!emit(seqBytes, kSeq, r.seqEnd, 0, {}, true, &why)) {
      return fail(Code::UnsupportedValue, "sequence End: " + why);
    }
  }

  // ---- assemble and patch
  std::uint64_t total = seqBytes.size();
  for (std::size_t i = 0; i < sequence.tracks.size(); ++i) {
    total += channelBytes[i].size() + layerBytes[i].size();
  }
  if (total > kAddressLimit || total > options.maxBytes) {
    return fail(Code::EventLimit,
                "the assembled stream is " + std::to_string(total) +
                    " bytes; the N64 address operands are 16-bit (limit " +
                    std::to_string(std::min<std::uint64_t>(kAddressLimit, options.maxBytes)) +
                    "), so the export is refused rather than truncated");
  }
  std::vector<std::uint32_t> channelStart(sequence.tracks.size(), 0);
  std::vector<std::uint32_t> layerStart(sequence.tracks.size(), 0);
  {
    std::uint32_t offset = static_cast<std::uint32_t>(seqBytes.size());
    for (std::size_t i = 0; i < sequence.tracks.size(); ++i) {
      channelStart[i] = offset;
      offset += static_cast<std::uint32_t>(channelBytes[i].size());
      layerStart[i] = offset;
      offset += static_cast<std::uint32_t>(layerBytes[i].size());
    }
  }
  std::vector<std::uint8_t> stream;
  stream.reserve(static_cast<std::size_t>(total));
  stream.insert(stream.end(), seqBytes.begin(), seqBytes.end());
  for (std::size_t i = 0; i < sequence.tracks.size(); ++i) {
    stream.insert(stream.end(), channelBytes[i].begin(), channelBytes[i].end());
    stream.insert(stream.end(), layerBytes[i].begin(), layerBytes[i].end());
  }
  auto patchAddress = [&stream](std::size_t position, std::uint32_t address) {
    stream[position] = static_cast<std::uint8_t>((address >> 8) & 0xFF);
    stream[position + 1] = static_cast<std::uint8_t>(address & 0xFF);
  };
  for (std::size_t i = 0; i < sequence.tracks.size(); ++i) {
    // the sequence script's start-channel patches live in seqBytes, i.e. at the front of the stream
    patchAddress(channelStartPatch[i], channelStart[i]);
    // the channel script's layer-start patch lives at its own absolute offset
    patchAddress(channelBytes[i].size() > 0 ? channelStart[i] + layerStartPatch[i] : 0, layerStart[i]);
    out->channels += 1;
    out->layers += 1;
    (void)layerBytes;
  }
  out->bytes = static_cast<int>(stream.size());
  appendDropDiagnostics(*out, abi, out);
  Result<std::vector<std::uint8_t>> result;
  result.value = std::move(stream);
  return result;
}

bool n64WriteFaultInjectionAvailable() noexcept {
#ifdef AKSEQ_N64_WRITE_FAULTS
  return true;
#else
  return false;
#endif
}

Result<std::vector<std::uint8_t>> writeMmlSequence(const codec::akao::Sequence& sequence, MmlAbiId abi,
                                                   const N64WriteOptions& options, N64WriteStats* stats) {
  const MmlAbi* table = mmlAbi(abi);
  Result<std::vector<std::uint8_t>> result;
  if (table == nullptr) {
    result.error.code = Code::UnsupportedValue;
    result.error.detail = "the writer does not know the ABI id " +
                          std::to_string(static_cast<int>(abi)) +
                          " (Sm64/Oot/Mm are the supported ids)";
    return result;
  }
  return writeMmlSequenceWithAbi(sequence, *table, options, stats);
}

// =============================================================================================
// O1 — the source-bytes passthrough anchor
// =============================================================================================
std::uint64_t mmlFnv1a64(std::span<const std::uint8_t> bytes) noexcept {
  std::uint64_t hash = 1469598103934665603ull;
  for (const std::uint8_t byte : bytes) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash;
}

Result<std::vector<std::uint8_t>> passthroughAnchor(std::span<const std::uint8_t> anchor,
                                                    const N64AnchorOptions& options,
                                                    std::string* detail) {
  auto fail = [](Code code, std::string text) {
    Result<std::vector<std::uint8_t>> result;
    result.error.code = code;
    result.error.detail = std::move(text);
    return result;
  };
  if (options.maxBytes == 0) {
    return fail(Code::UnsupportedValue, "N64AnchorOptions::maxBytes is zero: no anchor can be verified");
  }
  if (anchor.empty()) {
    return fail(Code::UnsupportedValue, "the anchor is empty: there is no source sequence to pass through");
  }
  if (anchor.size() > options.maxBytes) {
    return fail(Code::UnsupportedValue,
                "the anchor is " + std::to_string(anchor.size()) + " bytes, above the " +
                    std::to_string(options.maxBytes) + "-byte limit for a sequence");
  }
  if (options.expectedLength != 0 && anchor.size() != options.expectedLength) {
    return fail(Code::CorruptHeader,
                "the anchor is " + std::to_string(anchor.size()) + " bytes but the import recorded " +
                    std::to_string(options.expectedLength) +
                    "; a truncated or replaced anchor is refused, not exported");
  }
  if (options.expectedFnv1a64 != 0 && mmlFnv1a64(anchor) != options.expectedFnv1a64) {
    return fail(Code::CrcMismatch,
                "the anchor's FNV-1a 64 digest does not match the one recorded at import: the bytes have "
                "changed, so the passthrough would export something the document is not");
  }

  std::string verification = "verified: non-empty, ";
  verification += options.expectedLength != 0 ? "length matches" : "length unchecked";
  verification += ", ";
  verification += options.expectedFnv1a64 != 0 ? "digest matches" : "digest unchecked";
  if (options.abi != MmlAbiId::Unknown) {
    const MmlAbi* abi = mmlAbi(options.abi);
    if (abi == nullptr) {
      return fail(Code::UnsupportedValue, "N64AnchorOptions::abi names an ABI this build does not know");
    }
    if (!tablesPopulated(*abi)) {
      verification += "; the ABI tables are not populated yet, so the first-command structural check was "
                      "unavailable (length/digest only)";
    } else {
      // The family's prologue convention: the first byte is a legal sequence-context command
      // (docs/166 §1 measured every retail sequence opening with mutebhv).
      const std::uint8_t first = anchor[0];
      bool legal = false;
      for (int i = 0; i < 256 && !legal; ++i) {
        const MmlOpRule& row = abi->sequenceRules[static_cast<std::size_t>(i)];
        if (row.kind == MmlCommandKind::Unknown || (row.sections & kSeq) == 0) continue;
        if (row.inlineMask == 0) {
          legal = (first == static_cast<std::uint8_t>(i));
        } else {
          legal = ((first & static_cast<std::uint8_t>(~row.inlineMask)) == static_cast<std::uint8_t>(i));
        }
      }
      if (!legal) {
        return fail(Code::UnsupportedValue,
                    "the anchor's first byte 0x" + std::to_string(first) +
                        " is not a legal sequence-context command for the " + std::string(abiLabel(*abi)) +
                        " ABI; the anchor is not an MML stream");
      }
      verification += "; the first command is legal in the sequence context";
    }
  } else {
    verification += "; no ABI given, so the structural check was skipped";
  }
  if (detail != nullptr) *detail = verification;
  Result<std::vector<std::uint8_t>> result;
  result.value.assign(anchor.begin(), anchor.end());
  return result;
}

}  // namespace akseq::codec::n64
