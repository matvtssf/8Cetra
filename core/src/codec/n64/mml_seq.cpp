// Akao Sequencer — N64 MML sequence walker (implementation).
//
// THE WALK LAW IS `mml_seq.h`'s top comment; this file restates only what the code does about it. The
// decoder is a pure function of the bytes: it walks the sequence script, discovering channels from the
// sequence's start-channel commands and layers from each channel's layer commands, expands flow with the
// ABI's depth bound, and linearises every script onto its own tick clock (a script's clock starts at the
// master tick at which its parent starts it). Nothing is guessed: the per-context opcode tables in
// `mml_abi.cpp` say what every byte is, and a byte whose row is a hole in the current context is handed to
// the totality rule below.
//
// TOTALLITY, PRECISELY (docs/167 §167.2.3 item 7):
//   * a byte with NO row in the current context but a DOCUMENTED row in another context (e.g. SM64 0xF6
//     `break` is a channel command seen in a sequence script) has a known operand width: consume that width,
//     count `unknownCommands`, name the (section, offset, byte) in the diagnostics and keep walking;
//   * a byte with no row in ANY context (e.g. SM64 0xF4/0xF0 per docs/165 §6.5) has unknown width: count it,
//     name it, and STOP that script — a stream whose next boundary cannot be found must not be guessed at;
//   * the first command of a sequence script is special: if it is not legal in the sequence section the
//     stream is refused with `Code::UnsupportedValue` and the byte/ABI/offset in the detail (this is the
//     wrong-ABI test, docs/168 N1 item 3).
//
// CONDITIONAL BRANCHES ARE RECORDED, NEVER FOLLOWED. TR (`value`) is tick-local and data-dependent
// (docs/165 §4.6, docs/166 §4.1), so a static linearisation cannot decide a `beqz`/`rbltz`; the walker
// records the command with its resolved target and falls through, which is deterministic and keeps the
// timeline single-valued. A backward `Jump` to an offset this script already executed is the song's loop
// back edge: the Jump command is emitted (its `target` is the loop start) and the script's walk stops there,
// instead of replaying the body until an event limit. Counted `loop`/`loopend` pairs are unrolled properly.
//
// STATEFUL NOTE LAWS. A note's key is its 6-bit pitch plus the sequence, channel and layer transposition in
// force at the note's tick. The sequence and channel scripts run on their own clocks, and their state changes
// are recorded as (tick, value) history so a layer note answered at a later tick sees the value that was in
// force then, not the value at spawn (both retail corpora never change sequence transposition and change
// channel transposition only a handful of times — docs/165 §13.6, docs/166 §5.2 — so this is exactness, not
// a workaround). The layer's own transposition/gate/default-delay are direct script state.
//
// NO HANG. Every script start has an event budget (`MmlDecodeOptions::maxEventsPerChannel`), the whole decode
// has a 4x global backstop, loops are unrolled at most `maxLoopPasses` times (the excess is reported and
// dropped), call/loop depth is the ABI's `stack[4]`, channel starts are bounded, and every followed branch
// target is validated against `length`. A malformed stream therefore terminates with a named diagnostic or a
// named Result error; there is no path that spins.

#include "akseq/codec/n64/mml_seq.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

// Runaway backstops for malformed streams. The retail corpora decode in ~1,200 commands and ~20 channel
// starts per sequence (docs/165 §13.2, docs/166 §10.2), so these never fire on valid data.
constexpr int kMaxChannelSpawns = 256;
int globalBudgetFor(const MmlDecodeOptions& options) {
  return options.maxEventsPerChannel > 0 ? options.maxEventsPerChannel * 4 : 0;
}

// `0x1a` / `0x00003f` — diagnostic spelling; no iostream and no locale in a codec (docs/83 §2).
std::string hexValue(std::uint32_t value, int minDigits) {
  constexpr char kDigits[] = "0123456789abcdef";
  std::string out = "0x";
  int shift = 28;
  while (shift > 0 && shift / 4 >= minDigits && ((value >> shift) & 0xFu) == 0) shift -= 4;
  for (; shift >= 0; shift -= 4) out.push_back(kDigits[(value >> shift) & 0xFu]);
  return out;
}

std::string hexByte(std::uint8_t value) { return hexValue(value, 2); }

const char* sectionName(std::uint8_t section) {
  if (section == kMmlSectionSequence) return "sequence";
  if (section == kMmlSectionChannel) return "channel";
  if (section == kMmlSectionLayer) return "layer";
  return "?";
}

// One transposition/flag change, so a layer note at tick T can be answered "what was in force then?".
struct ValuePoint {
  std::int32_t tick = 0;
  int value = 0;
};

int stateAt(const std::vector<ValuePoint>& points, std::int32_t tick) {
  int value = 0;
  for (const ValuePoint& point : points) {
    if (point.tick > tick) break;
    value = point.value;
  }
  return value;
}

struct Frame {
  std::uint32_t returnPc = 0;
  int remaining = 0;  // loop iterations left (1 = last pass); 0 for a call frame
  bool isLoop = false;
};

// Per-layer script state the note laws read (docs/165 §6.3/§7.2, docs/166 §4.6/§5.3). Reset every time the
// channel starts the layer, which is what the engine's layer init does.
struct LayerRuntime {
  int transposition = 0;
  std::int32_t lastDelay = 0;     // previous note's delay (SM64 playPercentage / OoT lastDelay)
  std::int32_t defaultDelay = 0;  // short-note default duration (SM64 C3 / OoT shortdelay)
  std::int32_t gate = 0x80;       // SM64 noteDuration / OoT gateTime, default 0x80
  int unrollPasses = 0;
};

struct ChannelRuntime {
  MmlChannel* channel = nullptr;
  bool initialized = false;  // channel state persists across a restart; only `initchannels` re-inits it
  bool largeNotes = false;  // both engines start a channel in short-note mode (docs/165 §4.7, docs/166 §4.5)
  int transposition = 0;
  int budget = 0;
  std::array<LayerRuntime, 4> layers{};
  std::vector<ValuePoint> transposeHistory;
  std::vector<ValuePoint> largeNotesHistory;
};

struct ChannelSpawn {
  int index = 0;
  std::uint32_t offset = 0;
  std::int32_t tick = 0;
};

struct LayerSpawn {
  int index = 0;
  std::uint32_t offset = 0;
  std::int32_t tick = 0;
};

// A script being walked: the sequence script, one channel start, or one layer start.
struct Script {
  std::uint8_t section = kMmlSectionSequence;
  std::uint32_t pc = 0;
  std::int32_t tick = 0;
  int* budget = nullptr;
  std::vector<Frame> frames;
  std::vector<std::uint32_t> jumpTargets;
  // TR (`value`) and the offsets this script has executed at call/loop depth 0. TR is an 8-bit script register;
  // `valueKnown` says whether the walker can prove its value (a `ldi`-shaped set does, a random/table read does
  // not). `visitedTopLevelOffsets` is what makes a backward jump to an offset reached by FALL-THROUGH (not by an
  // earlier jump) a loop back edge instead of a replay.
  bool valueKnown = false;
  std::int8_t value = 0;
  std::vector<std::uint32_t> visitedTopLevelOffsets;
  std::unordered_map<std::uint32_t, std::int32_t> topLevelTickByOffset;
  std::vector<MmlCommand>* out = nullptr;
  ChannelRuntime* channel = nullptr;
  LayerRuntime* layer = nullptr;
  bool truncated = false;
  bool stop = false;
};

class Walker {
 public:
  Walker(const MmlAbi& abi, std::span<const std::uint8_t> stream, const MmlDecodeOptions& options,
         MmlDecodeStats& stats)
      : abi_(abi),
        data_(stream),
        length_(options.length),
        options_(options),
        stats_(stats),
        globalBudget_(globalBudgetFor(options)) {
    out_.abi = abi.id;
    out_.channels.resize(static_cast<std::size_t>(abi.maxChannels));
    for (int i = 0; i < abi.maxChannels; ++i) {
      out_.channels[static_cast<std::size_t>(i)].index = i;
    }
    // N64 default short-note duration and velocity tables (SM64 data.c / OoT playback.c):
    static constexpr std::uint8_t kDefaultShortGateTable[16] = {
        229, 203, 177, 151, 139, 126, 113, 100, 87, 74, 61, 48, 36, 23, 10, 0};
    static constexpr std::uint8_t kDefaultShortVelocityTable[16] = {
        12, 25, 38, 51, 57, 64, 71, 76, 83, 89, 96, 102, 109, 115, 121, 127};
    std::copy_n(kDefaultShortGateTable, 16, shortGateTable_.begin());
    std::copy_n(kDefaultShortVelocityTable, 16, shortVelocityTable_.begin());
    shortGateTableValid_ = true;
    shortVelocityTableValid_ = true;
    seqIo_.fill(-1);  // N64 SEQ_IO_VAL_NONE
    seqIoKnown_.fill(true);
  }

  Result<MmlSequence> run();

 private:
  // ---- reading: a read past `length` is always reported; the caller decides refuse-vs-stop ----
  bool readByte(Script& script, std::uint8_t& value);
  bool readVar(Script& script, std::uint16_t& value, std::uint8_t (&raw)[2], int& rawCount);
  void reportTruncation(Script& script, std::uint32_t attemptedOffset);

  // ---- the two-phase walk ----
  bool walkScript(Script& script);
  bool walkKnownCommand(Script& script, std::uint8_t opcode, const MmlOpRule& rule);
  bool walkUnknownCommand(Script& script, std::uint8_t opcode);
  void drainChannelSpawns();
  void walkChannelSpawn(const ChannelSpawn& spawn);
  void walkLayerSpawns(ChannelRuntime& runtime);

  // ---- decoding helpers ----
  const std::array<MmlOpRule, 256>& tableFor(std::uint8_t section) const;
  const MmlOpRule* coldRowFor(std::uint8_t opcode, std::uint8_t section) const;
  bool decodeNote(Script& script, std::uint8_t opcode, const MmlOpRule& rule, MmlCommand& command);
  bool decodeShortNote(Script& script, std::uint8_t opcode, MmlCommand& command);
  bool decodeGeneric(Script& script, std::uint8_t opcode, const MmlOpRule& rule,
                     MmlCommand& command);
  bool resolveTarget(Script& script, MmlCommand& command, const MmlOpRule& rule);
  void applyState(Script& script, const MmlCommand& command, const MmlOpRule& rule);
  void applyFlow(Script& script, const MmlCommand& command, const MmlOpRule& rule,
                 std::uint32_t afterInstruction);
  void pushLoop(Script& script, int passes, std::uint32_t afterInstruction);

  // ---- state and output ----
  void emit(Script& script, const MmlCommand& command);
  void diagnostic(const std::string& text) { out_.diagnostics.push_back(text); }
  void fail(Code code, const std::string& detail, std::uint64_t offset);
  void sortHistory(std::vector<ValuePoint>& points);
  std::int32_t sequenceTransposeAt(std::int32_t tick) const { return stateAt(sequenceTranspose_, tick); }
  int channelTransposeAt(const ChannelRuntime& runtime, std::int32_t tick) const {
    return stateAt(runtime.transposeHistory, tick);
  }
  bool channelLargeNotesAt(const ChannelRuntime& runtime, std::int32_t tick) const {
    return stateAt(runtime.largeNotesHistory, tick) != 0;
  }
  MmlChannel& channelFor(int index);
  MmlLayer& layerFor(MmlChannel& channel, int index);
  int noteKey(std::int32_t tick, const ChannelRuntime& runtime, const LayerRuntime& layer,
              int pitch) const;
  int layerIndexFor(const MmlOpRule& rule, std::uint8_t inlineArg) const;
  static std::uint32_t operand16(const MmlCommand& command) {
    return (static_cast<std::uint32_t>(command.args[0]) << 8) |
           static_cast<std::uint32_t>(command.args[1]);
  }

  const MmlAbi& abi_;
  std::span<const std::uint8_t> data_;
  std::uint32_t length_;
  MmlDecodeOptions options_;
  MmlDecodeStats& stats_;
  int globalBudget_ = 0;
  MmlSequence out_;
  std::array<ChannelRuntime, 16> channelRuntime_{};
  std::deque<ChannelSpawn> channelSpawns_;
  std::vector<LayerSpawn> layerSpawns_;
  std::vector<ValuePoint> sequenceTranspose_;
  std::array<std::uint8_t, 16> shortGateTable_{};
  std::array<std::uint8_t, 16> shortVelocityTable_{};
  bool shortGateTableValid_ = false;
  bool shortVelocityTableValid_ = false;
  // THE SEQUENCE'S EIGHT IO PORTS (N64 `SEQ_IO_VAL_NONE = -1`). They are player-wide: a `stio` in a channel
  // script is visible to a sequence or layer script, exactly as the engine's seqPlayer->seqIo[] is. `Known`
  // is false once a port receives a value the walker cannot prove.
  std::array<std::int8_t, 8> seqIo_{};
  std::array<bool, 8> seqIoKnown_{};
  bool globalExhausted_ = false;
  bool failed_ = false;
  Error error_;
};

// ============================================================================================================
// Reading.
// ============================================================================================================

bool Walker::readByte(Script& script, std::uint8_t& value) {
  if (script.pc >= length_) {
    reportTruncation(script, script.pc);
    return false;
  }
  value = data_[static_cast<std::size_t>(script.pc)];
  ++script.pc;
  return true;
}

// SM64's m64_read_compressed_u16 and OoT's AudioSeq_ScriptReadCompressedU16 are the same arithmetic:
// (first & 0x7f) << 8 | second when bit 7 of the first byte is set (docs/165 §5.2, docs/166 §4.2).
bool Walker::readVar(Script& script, std::uint16_t& value, std::uint8_t (&raw)[2], int& rawCount) {
  rawCount = 0;
  std::uint8_t first = 0;
  if (!readByte(script, first)) return false;
  raw[0] = first;
  rawCount = 1;
  if ((first & 0x80u) == 0) {
    value = first;
    return true;
  }
  std::uint8_t second = 0;
  if (!readByte(script, second)) return false;
  raw[1] = second;
  rawCount = 2;
  value = static_cast<std::uint16_t>((static_cast<std::uint16_t>(first & 0x7Fu) << 8) | second);
  return true;
}

void Walker::reportTruncation(Script& script, std::uint32_t attemptedOffset) {
  script.truncated = true;
  ++stats_.truncatedReads;
  diagnostic("read past the end of the stream at offset " + hexValue(attemptedOffset, 4) + " in section '" +
             sectionName(script.section) + "' (length " + std::to_string(length_) + ")");
  if (script.section == kMmlSectionSequence) {
    fail(Code::TooSmall,
         "N64 MML stream truncated: the sequence script reads past the declared length " +
             std::to_string(length_) + " at offset " + hexValue(attemptedOffset, 4),
         attemptedOffset);
  } else {
    script.stop = true;
  }
}

// ============================================================================================================
// Table helpers.
// ============================================================================================================

const std::array<MmlOpRule, 256>& Walker::tableFor(std::uint8_t section) const {
  if (section == kMmlSectionSequence) return abi_.sequenceRules;
  if (section == kMmlSectionChannel) return abi_.channelRules;
  return abi_.layerRules;
}

// A byte that has no row in the current context but does have a documented row in another context: that row
// gives the operand width the totality rule consumes (see the file comment).
const MmlOpRule* Walker::coldRowFor(std::uint8_t opcode, std::uint8_t section) const {
  const std::array<MmlOpRule, 256>* tables[3] = {&abi_.sequenceRules, &abi_.channelRules,
                                                 &abi_.layerRules};
  const std::uint8_t bits[3] = {kMmlSectionSequence, kMmlSectionChannel, kMmlSectionLayer};
  for (int i = 0; i < 3; ++i) {
    if (bits[i] == section) continue;
    const MmlOpRule& row = (*tables[i])[static_cast<std::size_t>(opcode)];
    if (row.sections == 0) continue;
    if ((row.sections & section) != 0) continue;  // belongs in this context's table, not a cold one
    return &row;
  }
  return nullptr;
}

MmlChannel& Walker::channelFor(int index) {
  return out_.channels[static_cast<std::size_t>(index)];
}

MmlLayer& Walker::layerFor(MmlChannel& channel, int index) {
  for (MmlLayer& layer : channel.layers) {
    if (layer.index == index) return layer;
  }
  channel.layers.push_back(MmlLayer{});
  MmlLayer& layer = channel.layers.back();
  layer.index = index;
  return layer;
}

int Walker::noteKey(std::int32_t tick, const ChannelRuntime& runtime, const LayerRuntime& layer,
                    int pitch) const {
  return pitch + sequenceTransposeAt(tick) + channelTransposeAt(runtime, tick) + layer.transposition;
}

// OoT/MM fold a bit-packed layer-management command's inline index >= 4 back to layer 0: the channel's
// `layers` array holds 4 entries and the handler does `if (lowBits >= 4) lowBits = 0;` for the 0x70-block
// (OoT seqplayer.c, the `cmd >= 0x70` branch; docs/166 §5.2 lists the `|lo3` rows, which can encode 4-7).
// The retail OoT corpus does use layer 4/5 here (seq_52, seq_63), so a decoder that drops them loses notes.
int Walker::layerIndexFor(const MmlOpRule& rule, std::uint8_t inlineArg) const {
  if (abi_.id != MmlAbiId::Oot && abi_.id != MmlAbiId::Mm) return inlineArg;
  switch (rule.kind) {
    case MmlCommandKind::LoadLayer:
    case MmlCommandKind::LoadLayerRelative:
    case MmlCommandKind::TestLayer:
    case MmlCommandKind::FreeLayer:
    case MmlCommandKind::DynamicLayer:
      if (static_cast<int>(inlineArg) >= abi_.maxLayers) return 0;
      break;
    default:
      break;
  }
  return inlineArg;
}

// ============================================================================================================
// Output and bookkeeping.
// ============================================================================================================

void Walker::emit(Script& script, const MmlCommand& command) {
  if (script.budget != nullptr) --*script.budget;
  --globalBudget_;
  ++stats_.commands;
  if (script.out != nullptr) script.out->push_back(command);
}

void Walker::fail(Code code, const std::string& detail, std::uint64_t offset) {
  if (failed_) return;
  failed_ = true;
  error_.code = code;
  error_.detail = detail;
  error_.offset = offset;
}

void Walker::sortHistory(std::vector<ValuePoint>& points) {
  std::stable_sort(points.begin(), points.end(),
                   [](const ValuePoint& a, const ValuePoint& b) { return a.tick < b.tick; });
}

void Walker::pushLoop(Script& script, int passes, std::uint32_t afterInstruction) {
  if (static_cast<int>(script.frames.size()) >= abi_.maxCallDepth) {
    ++stats_.depthRefusals;
    diagnostic("loop at offset " + hexValue(afterInstruction, 4) + " in section '" +
               sectionName(script.section) + "' exceeds the ABI call/loop depth " +
               std::to_string(abi_.maxCallDepth) + "; the loop is dropped and the script stopped");
    script.truncated = true;
    script.stop = true;
    return;
  }
  int expanded = passes;
  if (expanded > options_.maxLoopPasses) {
    expanded = options_.maxLoopPasses;
    diagnostic("loop at offset " + hexValue(afterInstruction, 4) + " in section '" +
               sectionName(script.section) + "' runs " + std::to_string(passes) +
               " passes; expanded the first " + std::to_string(expanded) +
               " and dropped the rest (maxLoopPasses)");
    script.truncated = true;
  }
  stats_.loopPasses += expanded;
  if (script.layer != nullptr) script.layer->unrollPasses += expanded;
  Frame frame;
  frame.returnPc = afterInstruction;
  frame.remaining = expanded;
  frame.isLoop = true;
  script.frames.push_back(frame);
}

// ============================================================================================================
// Operand decoding. Note rows use `noteForm`; the `portamento` row is data-dependent; everything else is a
// fixed byte count or one `var`.
// ============================================================================================================

bool Walker::decodeNote(Script& script, std::uint8_t opcode, const MmlOpRule& rule,
                        MmlCommand& command) {
  if (script.channel == nullptr || script.layer == nullptr) return false;
  ChannelRuntime& channel = *script.channel;
  LayerRuntime& layer = *script.layer;
  const int pitch = static_cast<int>(opcode) & static_cast<int>(rule.inlineMask);
  std::int32_t delay = 0;
  std::int32_t velocity = -1;
  std::int32_t gate = layer.gate;

  switch (rule.noteForm) {
    case MmlNoteForm::Sm64Notedvg:
    case MmlNoteForm::OotNotedvg: {
      std::uint16_t value = 0;
      std::uint8_t raw[2] = {0, 0};
      int rawCount = 0;
      if (!readVar(script, value, raw, rawCount)) return false;
      std::uint8_t vel = 0;
      if (!readByte(script, vel)) return false;
      std::uint8_t gateByte = 0;
      if (!readByte(script, gateByte)) return false;
      for (int i = 0; i < rawCount; ++i) command.args[static_cast<std::size_t>(i)] = raw[i];
      command.args[static_cast<std::size_t>(rawCount)] = vel;
      command.args[static_cast<std::size_t>(rawCount) + 1] = gateByte;
      command.argCount = static_cast<std::uint8_t>(rawCount + 2);
      command.value = value;
      delay = value;
      velocity = vel;
      gate = gateByte;
      layer.gate = gateByte;
      layer.lastDelay = delay;
      break;
    }
    case MmlNoteForm::Sm64Notedv:
    case MmlNoteForm::OotNotedv: {
      std::uint16_t value = 0;
      std::uint8_t raw[2] = {0, 0};
      int rawCount = 0;
      if (!readVar(script, value, raw, rawCount)) return false;
      std::uint8_t vel = 0;
      if (!readByte(script, vel)) return false;
      for (int i = 0; i < rawCount; ++i) command.args[static_cast<std::size_t>(i)] = raw[i];
      command.args[static_cast<std::size_t>(rawCount)] = vel;
      command.argCount = static_cast<std::uint8_t>(rawCount + 1);
      command.value = value;
      delay = value;
      velocity = vel;
      gate = 0;
      layer.gate = 0;  // the gate-0 form: full length, release when the next command runs
      layer.lastDelay = delay;
      break;
    }
    case MmlNoteForm::Sm64Notevg:
    case MmlNoteForm::OotNotevg: {
      std::uint8_t vel = 0;
      if (!readByte(script, vel)) return false;
      std::uint8_t gateByte = 0;
      if (!readByte(script, gateByte)) return false;
      command.args[0] = vel;
      command.args[1] = gateByte;
      command.argCount = 2;
      delay = layer.lastDelay;
      velocity = vel;
      gate = gateByte;
      layer.gate = gateByte;
      break;
    }
    case MmlNoteForm::None:
      return false;
  }
  command.key = noteKey(script.tick, channel, layer, pitch);
  command.velocity = velocity;
  command.gateTicks =
      gate == 0 ? delay : std::max<std::int32_t>(1, delay - ((gate * delay) / 256));
  if (delay == 0) {
    // OoT/MM: a delay-0 note's duration is synthesised from the sample's loop end (docs/166 §4.6), which a
    // byte decoder cannot know; report it rather than inventing a duration.
    command.gateTicks = 0;
    ++stats_.sampleDerivedNotes;
  }
  if (command.key >= 0x80) ++stats_.suppressedNotes;
  ++stats_.notes;
  script.tick += delay;
  return true;
}

// Short-note mode: the same three base bytes, short operand layout (docs/165 §4.7, docs/166 §4.5/§5.3). The
// short-note velocity/gate table index law is not established in docs/165-166, so `velocity` stays -1 and the
// gate uses the layer's current gate fraction (default 0x80); the -1 reports the gap, nothing is invented.
bool Walker::decodeShortNote(Script& script, std::uint8_t opcode, MmlCommand& command) {
  if (script.channel == nullptr || script.layer == nullptr) return false;
  ChannelRuntime& channel = *script.channel;
  LayerRuntime& layer = *script.layer;
  const std::uint8_t family = static_cast<std::uint8_t>(opcode & 0xC0u);
  const int pitch = static_cast<int>(opcode & 0x3Fu);
  std::int32_t delay = 0;
  if (family == 0x00u) {
    std::uint16_t value = 0;
    std::uint8_t raw[2] = {0, 0};
    int rawCount = 0;
    if (!readVar(script, value, raw, rawCount)) return false;
    for (int i = 0; i < rawCount; ++i) command.args[static_cast<std::size_t>(i)] = raw[i];
    command.argCount = static_cast<std::uint8_t>(rawCount);
    command.value = value;
    delay = value;
    layer.lastDelay = delay;
  } else if (family == 0x40u) {
    delay = layer.defaultDelay;  // SM64 shortNoteDefaultPlayPercentage / OoT shortNoteDefaultDelay
  } else {
    delay = layer.lastDelay;
  }
  command.key = noteKey(script.tick, channel, layer, pitch);
  command.gateTicks =
      layer.gate == 0 ? delay : std::max<std::int32_t>(1, delay - ((layer.gate * delay) / 256));
  if (delay == 0) {
    command.gateTicks = 0;
    ++stats_.sampleDerivedNotes;
  }
  if (command.key >= 0x80) ++stats_.suppressedNotes;
  ++stats_.notes;
  script.tick += delay;
  return true;
}

bool Walker::decodeGeneric(Script& script, std::uint8_t opcode, const MmlOpRule& rule,
                           MmlCommand& command) {
  (void)opcode;
  // Portamento is the one documented data-dependent layout: mode:u8, target:u8, then time:var, or time:u8
  // when bit 0x80 of mode is set (docs/165 §5.4, docs/166 §5.3).
  if (rule.kind == MmlCommandKind::Portamento) {
    std::uint8_t mode = 0;
    if (!readByte(script, mode)) return false;
    std::uint8_t target = 0;
    if (!readByte(script, target)) return false;
    command.args[0] = mode;
    command.args[1] = target;
    command.argCount = 2;
    if ((mode & 0x80u) != 0) {
      std::uint8_t time = 0;
      if (!readByte(script, time)) return false;
      command.args[2] = time;
      command.argCount = 3;
      command.value = time;
    } else {
      std::uint16_t time = 0;
      std::uint8_t raw[2] = {0, 0};
      int rawCount = 0;
      if (!readVar(script, time, raw, rawCount)) return false;
      for (int i = 0; i < rawCount; ++i) command.args[static_cast<std::size_t>(2 + i)] = raw[i];
      command.argCount = static_cast<std::uint8_t>(2 + rawCount);
      command.value = time;
    }
    return true;
  }
  if (rule.argBytes == -1) {
    std::uint16_t value = 0;
    std::uint8_t raw[2] = {0, 0};
    int rawCount = 0;
    if (!readVar(script, value, raw, rawCount)) return false;
    for (int i = 0; i < rawCount; ++i) command.args[static_cast<std::size_t>(i)] = raw[i];
    command.argCount = static_cast<std::uint8_t>(rawCount);
    command.value = value;
    return true;
  }
  if (rule.argBytes < 0) return false;
  for (int i = 0; i < rule.argBytes; ++i) {
    std::uint8_t byte = 0;
    if (!readByte(script, byte)) return false;
    if (i < 4) command.args[static_cast<std::size_t>(i)] = byte;
    command.argCount = static_cast<std::uint8_t>(i + 1);
  }
  return true;
}

bool Walker::resolveTarget(Script& script, MmlCommand& command, const MmlOpRule& rule) {
  const std::uint32_t afterInstruction = script.pc;
  const bool relative = rule.kind == MmlCommandKind::JumpRelative ||
                        rule.kind == MmlCommandKind::BranchIfRelative ||
                        rule.kind == MmlCommandKind::LoadChannelRelative ||
                        rule.kind == MmlCommandKind::LoadLayerRelative;
  const bool addressBearing =
      rule.kind == MmlCommandKind::Jump || rule.kind == MmlCommandKind::JumpRelative ||
      rule.kind == MmlCommandKind::BranchIf || rule.kind == MmlCommandKind::BranchIfRelative ||
      rule.kind == MmlCommandKind::Call || rule.kind == MmlCommandKind::LoadChannel ||
      rule.kind == MmlCommandKind::LoadChannelRelative || rule.kind == MmlCommandKind::LoadLayer ||
      rule.kind == MmlCommandKind::LoadLayerRelative;
  if (!addressBearing) return true;
  if (!relative) {
    command.target = operand16(command);
  } else if (rule.argBytes == 1) {
    const auto delta = static_cast<std::int32_t>(static_cast<std::int8_t>(command.args[0]));
    command.target =
        static_cast<std::uint32_t>(static_cast<std::int64_t>(afterInstruction) + delta);
  } else {
    const auto raw = static_cast<std::int16_t>(
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(command.args[0]) << 8) |
                                   static_cast<std::uint16_t>(command.args[1])));
    command.target =
        static_cast<std::uint32_t>(static_cast<std::int64_t>(afterInstruction) + raw);
  }
  if (command.target >= length_) {
    fail(Code::TrackOutOfRange,
         "N64 MML " + std::string(rule.mnemonic) + " at offset " + hexValue(command.offset, 4) +
             " in section '" + sectionName(script.section) + "' targets offset " +
             hexValue(command.target, 4) + ", outside the stream length " + std::to_string(length_),
         command.offset);
    return false;
  }
  return true;
}

// ============================================================================================================
// Semantics: what the walker itself must interpret (flow, timing, the state the note laws read, spawns).
// Every other kind is recorded for the consumer and changes no walker state.
// ============================================================================================================

void Walker::applyState(Script& script, const MmlCommand& command, const MmlOpRule& rule) {
  ChannelRuntime* channel = script.channel;
  const std::uint8_t inlineArg =
      rule.inlineMask != 0 ? static_cast<std::uint8_t>(command.opcode & rule.inlineMask) : 0;
  switch (rule.kind) {
    case MmlCommandKind::Transpose:
      if (script.section == kMmlSectionSequence) {
        sequenceTranspose_.push_back(
            ValuePoint{script.tick, static_cast<int>(static_cast<std::int8_t>(command.args[0]))});
      } else if (script.section == kMmlSectionChannel && channel != nullptr) {
        channel->transposition = static_cast<int>(static_cast<std::int8_t>(command.args[0]));
        channel->transposeHistory.push_back(ValuePoint{script.tick, channel->transposition});
      } else if (script.layer != nullptr) {
        script.layer->transposition = static_cast<int>(static_cast<std::int8_t>(command.args[0]));
      }
      break;
    case MmlCommandKind::Rtranspose:
      if (script.section == kMmlSectionSequence) {
        const int previous = sequenceTranspose_.empty() ? 0 : sequenceTranspose_.back().value;
        sequenceTranspose_.push_back(ValuePoint{
            script.tick,
            previous + static_cast<int>(static_cast<std::int8_t>(command.args[0]))});
      }
      break;
    case MmlCommandKind::LargeNotesOn:
      if (channel != nullptr) {
        channel->largeNotes = true;
        channel->largeNotesHistory.push_back(ValuePoint{script.tick, 1});
      }
      break;
    case MmlCommandKind::LargeNotesOff:
      if (channel != nullptr) {
        channel->largeNotes = false;
        channel->largeNotesHistory.push_back(ValuePoint{script.tick, 0});
      }
      break;
    case MmlCommandKind::Tempo:
      // SEQUENCE CONTEXT ONLY (docs/200 §200.14). `0xDD` is `tempo` in SEQUENCE context and `pan` in CHANNEL context
      // (docs/166 §6), and 30 Kakariko's 204 "tempo" points are its per-bar PAN commands: "BPM" 100/104/105/94/85 are
      // the pan operands 0x64/0x68/0x69/0x5E/0x55. Guarding on `script.section` did NOT stop them - the walker records
      // those commands with `command.section == kMmlSectionChannel` while `script.section` is still the sequence, so the
      // COMMAND's own recorded context is the honest test. With this guard the map holds only the song's real tempi.
      if (command.section == kMmlSectionSequence) {
        out_.tempo.push_back(MmlTempo{script.tick, static_cast<int>(command.args[0])});
      }
      break;
    case MmlCommandKind::InitChannels:
      if (script.section == kMmlSectionSequence) {
        // `initchannels` disables the old channel objects and allocates fresh, initialised ones
        // (docs/165 §6.1, docs/166 §5.1): their decode state starts over at this tick.
        const std::uint32_t bits = operand16(command);
        for (int i = 0; i < abi_.maxChannels; ++i) {
          if ((bits & (1u << i)) == 0) continue;
          ChannelRuntime& runtime = channelRuntime_[static_cast<std::size_t>(i)];
          runtime.initialized = true;
          runtime.largeNotes = false;
          runtime.transposition = 0;
          runtime.transposeHistory.clear();
          runtime.largeNotesHistory.clear();
          runtime.transposeHistory.push_back(ValuePoint{script.tick, 0});
          runtime.largeNotesHistory.push_back(ValuePoint{script.tick, 0});
        }
      }
      break;
    case MmlCommandKind::Instrument:
      if (script.section == kMmlSectionChannel && channel != nullptr) {
        channel->channel->program = command.args[0];
      }
      break;
    case MmlCommandKind::Soundfont:
      if (script.section == kMmlSectionChannel && channel != nullptr) {
        channel->channel->soundfont = command.args[0];
      }
      break;
    case MmlCommandKind::FontInstrument:
      if (script.section == kMmlSectionChannel && channel != nullptr) {
        channel->channel->soundfont = command.args[0];
        channel->channel->program = command.args[1];
      }
      break;
    case MmlCommandKind::NotePriority:
      if (script.section == kMmlSectionChannel && channel != nullptr) {
        channel->channel->priority =
            rule.inlineMask != 0 ? static_cast<int>(inlineArg)
                                 : static_cast<int>(command.args[0] & 0x0Fu);
      }
      break;
    case MmlCommandKind::SetShortGateTable:
    case MmlCommandKind::SetShortVelocityTable: {
      if (script.section != kMmlSectionSequence) break;
      const std::uint32_t address = operand16(command);
      if (address + 16u > length_) {
        diagnostic("short-note table at offset " + hexValue(address, 4) +
                   " is outside the stream; the default table stays in force");
        break;
      }
      const bool gate = rule.kind == MmlCommandKind::SetShortGateTable;
      std::array<std::uint8_t, 16>& table = gate ? shortGateTable_ : shortVelocityTable_;
      for (int i = 0; i < 16; ++i) table[static_cast<std::size_t>(i)] = data_[address + i];
      (gate ? shortGateTableValid_ : shortVelocityTableValid_) = true;
      break;
    }
    // TR AND THE SEQUENCE IO PORTS. `ldi`/`sub`/`and` are the only operations whose value the walker can
    // prove; `ldio`/`subio`/`stio` move that value through the engine's eight player-wide ports. The branch
    // dispatcher below reads `valueKnown` and `value`, so a conditional branch can be followed deterministically
    // when (and only when) the value was built from these operations.
    case MmlCommandKind::LoadImmediate:
      script.value = static_cast<std::int8_t>(command.args[0]);
      script.valueKnown = true;
      break;
    case MmlCommandKind::Subtract:
      if (script.valueKnown) {
        script.value = static_cast<std::int8_t>(static_cast<int>(script.value) -
                                                static_cast<int>(command.args[0]));
      }
      break;
    case MmlCommandKind::And:
      if (script.valueKnown) {
        script.value = static_cast<std::int8_t>(static_cast<std::uint8_t>(script.value) &
                                                static_cast<std::uint8_t>(command.args[0]));
      }
      break;
    case MmlCommandKind::LoadIo: {
      // `0x80|lo3 ldio` names one of the eight ports; `0x40|lo4 ldcio` is the two-byte channel form whose port
      // number comes from an operand the walker does not decode here. Only the 3-bit form is provable.
      if (rule.inlineMask == 0x07) {
        const std::size_t port = static_cast<std::size_t>(inlineArg & 7);
        script.value = seqIo_[port];
        script.valueKnown = seqIoKnown_[port];
      } else {
        script.valueKnown = false;
      }
      break;
    }
    case MmlCommandKind::SubIo: {
      if (rule.inlineMask == 0x07) {
        const std::size_t port = static_cast<std::size_t>(inlineArg & 7);
        if (script.valueKnown && seqIoKnown_[port]) {
          script.value = static_cast<std::int8_t>(static_cast<int>(script.value) -
                                                  static_cast<int>(seqIo_[port]));
        } else {
          script.valueKnown = false;
        }
      }
      break;
    }
    case MmlCommandKind::StoreIo: {
      if (rule.inlineMask == 0x07) {
        const std::size_t port = static_cast<std::size_t>(inlineArg & 7);
        seqIo_[port] = script.value;
        seqIoKnown_[port] = script.valueKnown;
      }
      break;
    }
    // A source of TR the walker cannot prove: a value read from a random number, memory, a dynamic table, the
    // script counter or a variation. Every following conditional branch in this script falls through.
    case MmlCommandKind::Random:
    case MmlCommandKind::RandomPtr:
    case MmlCommandKind::DynamicTableLookup:
    case MmlCommandKind::ValueFromTable:
    case MmlCommandKind::ScriptCounter:
    case MmlCommandKind::MemRead:
    case MmlCommandKind::GetVariation:
      script.valueKnown = false;
      break;
    case MmlCommandKind::MemWrite:
    case MmlCommandKind::StoreSequence:
    case MmlCommandKind::StorePtrToSequence:
      // docs/167 §167.2.10 G7: a self-modifying stream cannot be expanded statically; count it for the
      // import report instead of pretending the bytes are immutable.
      ++stats_.selfModifyingWrites;
      break;
    default:
      break;
  }
  if (script.section == kMmlSectionLayer && script.layer != nullptr) {
    LayerRuntime& layer = *script.layer;
    switch (rule.kind) {
      case MmlCommandKind::ShortDuration:
        layer.defaultDelay = command.value;
        break;
      case MmlCommandKind::ShortGate:
        if (rule.inlineMask != 0) {
          if (shortGateTableValid_) layer.gate = shortGateTable_[static_cast<std::size_t>(inlineArg)];
        } else {
          layer.gate = command.args[0];
        }
        break;
      case MmlCommandKind::ShortVelocity:
        // The short-note velocity path only changes the engine's squared level, and the note command carries
        // no velocity operand in short mode: MmlCommand::velocity stays -1 (reported, never invented).
        break;
      default:
        break;
    }
  }
}

void Walker::applyFlow(Script& script, const MmlCommand& command, const MmlOpRule& rule,
                       std::uint32_t afterInstruction) {
  const std::uint8_t inlineArg =
      rule.inlineMask != 0 ? static_cast<std::uint8_t>(command.opcode & rule.inlineMask) : 0;
  // THE LOOP BACK EDGE. A target already taken is a loop; a BACKWARD target this script already executed at
  // depth 0 is one too, even when no earlier jump named it. The second case is what makes a Jump that falls
  // through into `jump <earlier offset>` stop after one pass instead of replaying the body.
  const auto isBackEdge = [&](std::uint32_t target) {
    if (std::find(script.jumpTargets.begin(), script.jumpTargets.end(), target) !=
        script.jumpTargets.end()) {
      return true;
    }
    return script.frames.empty() && target <= command.offset &&
           std::find(script.visitedTopLevelOffsets.begin(), script.visitedTopLevelOffsets.end(),
                     target) != script.visitedTopLevelOffsets.end();
  };
  // The song loop span: only a top-level back edge in the sequence script defines it, and only the first one
  // (the outermost loop). The target offset's tick comes from the offset->tick map built during the walk.
  const auto recordLoopSpan = [&](std::uint32_t target) {
    if (script.section != kMmlSectionSequence || !script.frames.empty() || out_.loopStartTick >= 0) {
      return;
    }
    const auto it = script.topLevelTickByOffset.find(target);
    if (it != script.topLevelTickByOffset.end() && script.tick > it->second) {
      out_.loopStartTick = it->second;
      out_.loopEndTick = script.tick;
    }
  };
  switch (rule.kind) {
    case MmlCommandKind::End:
    case MmlCommandKind::Return:
      if (script.frames.empty()) {
        script.stop = true;  // end of script at depth 0
      } else {
        script.pc = script.frames.back().returnPc;
        script.frames.pop_back();
      }
      break;
    case MmlCommandKind::Delay:
      // Time advances by the delay operand; for OoT's inline `0x00|lo4 cdelay` the operand is in the opcode.
      script.tick += rule.inlineMask != 0 ? static_cast<std::int32_t>(inlineArg) : command.value;
      break;
    case MmlCommandKind::DelayOne:
      script.tick += 1;
      break;
    case MmlCommandKind::Jump:
    case MmlCommandKind::JumpRelative: {
      const std::uint32_t target = command.target;
      if (isBackEdge(target)) {
        recordLoopSpan(target);
        diagnostic("loop back edge at " + hexByte(command.opcode) + " offset " +
                   hexValue(command.offset, 4) + " in section '" + sectionName(script.section) +
                   "': target " + hexValue(target, 4) +
                   " was already executed; the script ends there (the song loops)");
        script.stop = true;
        break;
      }
      script.jumpTargets.push_back(target);
      ++stats_.jumpsFollowed;
      script.pc = target;
      break;
    }
    case MmlCommandKind::BranchIf:
    case MmlCommandKind::BranchIfRelative: {
      // TR is data-dependent in general, so a branch whose value the walker cannot prove falls through (the
      // historical behaviour, and the reason a static linearisation stays single-valued). When `ldi`/`sub`/
      // `and`/the IO ports DID build the value, the engine's three branch conditions are decidable: beqz/rbeqz
      // take when TR == 0, bltz/rbltz when TR < 0, bgez when TR >= 0.
      if (!script.valueKnown) {
        script.pc = afterInstruction;
        break;
      }
      bool taken = false;
      const std::string_view mnemonic(rule.mnemonic);
      if (mnemonic == "beqz" || mnemonic == "rbeqz") {
        taken = script.value == 0;
      } else if (mnemonic == "bltz" || mnemonic == "rbltz") {
        taken = script.value < 0;
      } else if (mnemonic == "bgez") {
        taken = script.value >= 0;
      }
      if (!taken) {
        script.pc = afterInstruction;
        break;
      }
      const std::uint32_t target = command.target;
      if (isBackEdge(target)) {
        recordLoopSpan(target);
        diagnostic("loop back edge at " + hexByte(command.opcode) + " offset " +
                   hexValue(command.offset, 4) + " in section '" + sectionName(script.section) +
                   "': target " + hexValue(target, 4) +
                   " was already executed; the script ends there (the song loops)");
        script.stop = true;
        break;
      }
      script.jumpTargets.push_back(target);
      ++stats_.jumpsFollowed;
      script.pc = target;
      break;
    }
    case MmlCommandKind::Call:
      if (!options_.expandCalls) {
        // Research mode: leave the Call command in the stream, do not inline the callee.
        script.pc = afterInstruction;
        break;
      }
      if (static_cast<int>(script.frames.size()) >= abi_.maxCallDepth) {
        ++stats_.depthRefusals;
        diagnostic("call at offset " + hexValue(command.offset, 4) + " in section '" +
                   sectionName(script.section) + "' exceeds the ABI call/loop depth " +
                   std::to_string(abi_.maxCallDepth) + "; the branch is dropped");
        script.truncated = true;
        script.pc = afterInstruction;
        break;
      }
      {
        Frame frame;
        frame.returnPc = afterInstruction;
        frame.remaining = 0;
        frame.isLoop = false;
        script.frames.push_back(frame);
      }
      ++stats_.callExpansions;
      script.pc = command.target;
      break;
    case MmlCommandKind::LoopBegin: {
      const int passes = command.args[0] == 0 ? 256 : static_cast<int>(command.args[0]);
      pushLoop(script, passes, afterInstruction);
      if (!script.stop) script.pc = afterInstruction;
      break;
    }
    case MmlCommandKind::LoopEnd: {
      if (script.frames.empty() || !script.frames.back().isLoop) {
        diagnostic("loopend at offset " + hexValue(command.offset, 4) + " in section '" +
                   sectionName(script.section) + "' has no matching loop frame; the script is stopped");
        script.truncated = true;
        script.stop = true;
        break;
      }
      Frame& frame = script.frames.back();
      --frame.remaining;
      if (frame.remaining > 0) {
        script.pc = frame.returnPc;
      } else {
        script.frames.pop_back();
        script.pc = afterInstruction;
      }
      break;
    }
    case MmlCommandKind::BreakLoop:
      if (script.frames.empty()) {
        diagnostic("break at offset " + hexValue(command.offset, 4) + " in section '" +
                   sectionName(script.section) + "' has no call/loop frame; the script is stopped");
        script.truncated = true;
        script.stop = true;
      } else {
        script.frames.pop_back();
        script.pc = afterInstruction;
      }
      break;
    case MmlCommandKind::Hang:
      diagnostic("channel script hangs at offset " + hexValue(command.offset, 4) +
                 " (its layers keep running)");
      script.stop = true;
      break;
    case MmlCommandKind::LoadChannel:
    case MmlCommandKind::LoadChannelRelative: {
      const int index = static_cast<int>(inlineArg);
      if (index < 0 || index >= abi_.maxChannels) {
        diagnostic("channel start at offset " + hexValue(command.offset, 4) + " names channel " +
                   std::to_string(index) + ", outside 0.." + std::to_string(abi_.maxChannels - 1) +
                   "; dropped");
        script.pc = afterInstruction;
        break;
      }
      channelSpawns_.push_back(ChannelSpawn{index, command.target, script.tick});
      script.pc = afterInstruction;
      break;
    }
    case MmlCommandKind::LoadLayer:
    case MmlCommandKind::LoadLayerRelative: {
      const int index = static_cast<int>(layerIndexFor(rule, inlineArg));
      if (index < 0 || index >= abi_.maxLayers) {
        diagnostic("layer start at offset " + hexValue(command.offset, 4) + " names layer " +
                   std::to_string(index) + ", outside 0.." + std::to_string(abi_.maxLayers - 1) +
                   "; dropped");
        script.pc = afterInstruction;
        break;
      }
      layerSpawns_.push_back(LayerSpawn{index, command.target, script.tick});
      script.pc = afterInstruction;
      break;
    }
    default:
      script.pc = afterInstruction;
      break;
  }
}

// ============================================================================================================
// The walk itself.
// ============================================================================================================

bool Walker::walkKnownCommand(Script& script, std::uint8_t opcode, const MmlOpRule& rule) {
  MmlCommand command;
  command.offset = script.pc - 1u;  // the opcode byte was already consumed
  command.opcode = opcode;
  command.kind = rule.kind;
  command.tick = script.tick;
  command.section = script.section;

  bool decoded = false;
  if (rule.noteForm != MmlNoteForm::None && script.channel != nullptr) {
    // The layer tables carry the large-note layout; a channel that has not switched large notes on uses the
    // short-note layout on the same bytes (docs/165 §4.7, docs/166 §4.5).
    if (channelLargeNotesAt(*script.channel, script.tick)) {
      decoded = decodeNote(script, opcode, rule, command);
    } else {
      decoded = decodeShortNote(script, opcode, command);
    }
  } else {
    decoded = decodeGeneric(script, opcode, rule, command);
    if (decoded) {
      if (rule.kind == MmlCommandKind::SetShortGateTable ||
          rule.kind == MmlCommandKind::SetShortVelocityTable) {
        command.target = operand16(command);
      } else if (!resolveTarget(script, command, rule)) {
        decoded = false;
      }
    }
  }
  if (!decoded) return !failed_;  // a truncation inside a spawned script stops that script, not the decode

  emit(script, command);
  if (script.frames.empty()) {
    script.visitedTopLevelOffsets.push_back(command.offset);
    script.topLevelTickByOffset.try_emplace(command.offset, script.tick);
  }
  applyState(script, command, rule);
  applyFlow(script, command, rule, script.pc);
  return true;
}

bool Walker::walkUnknownCommand(Script& script, std::uint8_t opcode) {
  const std::uint32_t commandOffset = script.pc - 1u;
  // The wrong-ABI refusal: a first command that is not legal in the sequence section means this stream is
  // not written for the requested ABI (docs/168 N1 item 3).
  if (script.section == kMmlSectionSequence && commandOffset == 0 && script.tick == 0 &&
      script.frames.empty()) {
    fail(Code::UnsupportedValue,
         "command " + hexByte(opcode) + " at offset 0 is not legal in section 'sequence' (abi " +
             std::string(abi_.name) + ")",
         0);
    return false;
  }
  const MmlOpRule* cold = coldRowFor(opcode, script.section);
  std::int8_t width = -2;
  if (cold != nullptr && cold->argBytes >= -1 && cold->noteForm == MmlNoteForm::None &&
      cold->kind != MmlCommandKind::Portamento) {
    width = cold->argBytes;
  }
  if (width == -2) {
    ++stats_.unknownCommands;
    diagnostic("undefined command " + hexByte(opcode) + " at offset " + hexValue(commandOffset, 4) +
               " in section '" + sectionName(script.section) +
               "': operand width unknown; the script is stopped");
    script.truncated = true;
    script.stop = true;
    return true;
  }
  // The width is known: consume the operands, count the byte as unknown-in-context and keep walking (a byte
  // this ABI documents in another section — docs/167 §167.2.3 item 7).
  if (width >= 0) {
    for (int i = 0; i < width; ++i) {
      std::uint8_t discarded = 0;
      if (!readByte(script, discarded)) return !failed_;
    }
  } else {
    std::uint16_t discarded = 0;
    std::uint8_t raw[2] = {0, 0};
    int rawCount = 0;
    if (!readVar(script, discarded, raw, rawCount)) return !failed_;
  }
  ++stats_.unknownCommands;
  diagnostic("unknown command " + hexByte(opcode) + " at offset " + hexValue(commandOffset, 4) +
             " in section '" + sectionName(script.section) +
             "': not legal in this section; " + std::to_string(static_cast<int>(width)) +
             " operand bytes consumed");
  return true;
}

bool Walker::walkScript(Script& script) {
  while (!script.stop) {
    if (script.pc >= length_) {
      if (script.section == kMmlSectionSequence) {
        reportTruncation(script, script.pc);
        return false;
      }
      diagnostic("script in section '" + std::string(sectionName(script.section)) +
                 "' runs past the stream end at offset " + hexValue(script.pc, 4) +
                 "; script stopped");
      script.truncated = true;
      ++stats_.truncatedReads;
      return true;
    }
    if (globalBudget_ <= 0) {
      if (!globalExhausted_) {
        globalExhausted_ = true;
        diagnostic("global command backstop reached; decoding stopped (the stream expands boundlessly)");
      }
      script.truncated = true;
      script.stop = true;
      break;
    }
    if (script.budget != nullptr && *script.budget <= 0) {
      diagnostic("event limit (" + std::to_string(options_.maxEventsPerChannel) + ") reached in section '" +
                 sectionName(script.section) + "'; script stopped");
      script.truncated = true;
      script.stop = true;
      break;
    }
    std::uint8_t opcode = 0;
    if (!readByte(script, opcode)) return !failed_;
    const MmlOpRule& rule = tableFor(script.section)[static_cast<std::size_t>(opcode)];
    if ((rule.sections & script.section) == 0) {
      if (!walkUnknownCommand(script, opcode)) return false;
      continue;
    }
    if (!walkKnownCommand(script, opcode, rule)) return false;
  }
  return !failed_;
}

// ============================================================================================================
// Spawn processing: channels are discovered from the sequence (and from channel-context starts), layers from
// each channel's own layer commands. A channel's layers are walked only after its script walk completes, so a
// layer note's key sees the channel state that is in force at the note's tick.
// ============================================================================================================

void Walker::walkChannelSpawn(const ChannelSpawn& spawn) {
  MmlChannel& channel = channelFor(spawn.index);
  channel.present = true;
  ChannelRuntime& runtime = channelRuntime_[static_cast<std::size_t>(spawn.index)];
  runtime.channel = &channel;
  if (!runtime.initialized) {
    // A channel is initialised once (the sequence's initchannels command allocates it); a RESTART only
    // replaces the program counter, its delay and its layers, so `largeNotes` and the transposition state
    // PERSIST across the restart (SM64 sequence_channel_enable and OoT AudioSeq_SequenceChannelEnable both
    // only reset enabled/finished/depth/pc/delay and free the layers). Resetting them here makes a restarted
    // channel's layers decode in short-note mode and desynchronises the whole stream.
    runtime.initialized = true;
    runtime.largeNotes = false;
    runtime.transposition = 0;
    runtime.transposeHistory.push_back(ValuePoint{spawn.tick, 0});
    runtime.largeNotesHistory.push_back(ValuePoint{spawn.tick, 0});
    sortHistory(runtime.transposeHistory);
    sortHistory(runtime.largeNotesHistory);
  }
  runtime.budget = options_.maxEventsPerChannel;

  Script script;
  script.section = kMmlSectionChannel;
  script.pc = spawn.offset;
  script.tick = spawn.tick;
  script.budget = &runtime.budget;
  script.out = &channel.commands;
  script.channel = &runtime;
  if (!walkScript(script)) return;
  channel.endTick = std::max(channel.endTick, script.tick);
  sortHistory(runtime.transposeHistory);
  sortHistory(runtime.largeNotesHistory);
  walkLayerSpawns(runtime);
  for (const MmlLayer& layer : channel.layers) {
    channel.endTick = std::max(channel.endTick, layer.endTick);
  }
}

void Walker::walkLayerSpawns(ChannelRuntime& runtime) {
  for (const LayerSpawn& spawn : layerSpawns_) {
    MmlChannel& channel = *runtime.channel;
    MmlLayer& layer = layerFor(channel, spawn.index);
    LayerRuntime& layerRuntime = runtime.layers[static_cast<std::size_t>(spawn.index)];
    layerRuntime = LayerRuntime{};  // the engine re-inits a layer when the channel starts it

    Script script;
    script.section = kMmlSectionLayer;
    script.pc = spawn.offset;
    script.tick = spawn.tick;
    script.budget = &runtime.budget;
    script.out = &layer.commands;
    script.channel = &runtime;
    script.layer = &layerRuntime;
    if (!walkScript(script)) return;
    layer.endTick = std::max(layer.endTick, script.tick);
    layer.unrollPasses += layerRuntime.unrollPasses;
    if (script.truncated) layer.truncated = true;
  }
  layerSpawns_.clear();
}

void Walker::drainChannelSpawns() {
  int spawnCount = 0;
  while (!channelSpawns_.empty()) {
    if (spawnCount >= kMaxChannelSpawns) {
      ++stats_.depthRefusals;
      diagnostic("channel-spawn backstop (" + std::to_string(kMaxChannelSpawns) +
                 ") reached; further channel starts are dropped");
      break;
    }
    ++spawnCount;
    const ChannelSpawn spawn = channelSpawns_.front();
    channelSpawns_.pop_front();
    walkChannelSpawn(spawn);
    if (failed_) return;
  }
}

// ============================================================================================================
// The entry point.
// ============================================================================================================

Result<MmlSequence> Walker::run() {
  int sequenceBudget = options_.maxEventsPerChannel;
  Script script;
  script.section = kMmlSectionSequence;
  script.pc = 0;
  script.tick = 0;
  script.budget = &sequenceBudget;
  script.out = &out_.commands;
  if (!walkScript(script)) {
    Result<MmlSequence> result;
    result.error = error_;
    return result;
  }
  const std::int32_t sequenceEnd = script.tick;
  sortHistory(sequenceTranspose_);
  drainChannelSpawns();
  if (failed_) {
    Result<MmlSequence> result;
    result.error = error_;
    return result;
  }
  out_.endTick = sequenceEnd;
  const auto byTickThenOffset = [](const MmlCommand& a, const MmlCommand& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.offset < b.offset;
  };
  std::stable_sort(out_.commands.begin(), out_.commands.end(), byTickThenOffset);
  for (MmlChannel& channel : out_.channels) {
    out_.endTick = std::max(out_.endTick, channel.endTick);
    std::stable_sort(channel.commands.begin(), channel.commands.end(), byTickThenOffset);
    for (MmlLayer& layer : channel.layers) {
      std::stable_sort(layer.commands.begin(), layer.commands.end(), byTickThenOffset);
    }
  }
  Result<MmlSequence> result;
  result.value = std::move(out_);
  return result;
}

}  // namespace

Result<MmlSequence> decodeMmlSequence(std::span<const std::uint8_t> stream, MmlAbiId abi,
                                      const MmlDecodeOptions& options, MmlDecodeStats* stats) {
  Result<MmlSequence> result;
  if (stats != nullptr) *stats = MmlDecodeStats{};
  const MmlAbi* table = mmlAbi(abi);
  if (table == nullptr) {
    result.error.code = Code::UnsupportedValue;
    result.error.detail = "N64 MML: unknown ABI id (choose sm64, oot or mm)";
    result.error.offset = 0;
    return result;
  }
  if (options.length == 0) {
    result.error.code = Code::TooSmall;
    result.error.detail = "N64 MML: MmlDecodeOptions::length is required (the stream is not self-delimiting)";
    result.error.offset = 0;
    return result;
  }
  if (static_cast<std::size_t>(options.length) > stream.size()) {
    result.error.code = Code::TooSmall;
    result.error.detail = "N64 MML: declared length " + std::to_string(options.length) +
                          " exceeds the supplied span (" + std::to_string(stream.size()) + " bytes)";
    result.error.offset = 0;
    return result;
  }
  MmlDecodeStats localStats;
  MmlDecodeStats& statsRef = stats != nullptr ? *stats : localStats;
  Walker walker(*table, stream, options, statsRef);
  return walker.run();
}

}  // namespace akseq::codec::n64
