// Akao Sequencer — N64 MML sequence-walker tests (docs/168 N1).
//
// WHAT THIS IS. The synthetic-fixture gate for `decodeMmlSequence` (docs/167 §167.9.1). Every fixture is
// assembled HERE, from the same ABI tables the decoder reads: an opcode is looked up by its mnemonic in
// `mmlAbi(id)`'s per-context table, so a test cannot silently disagree with the decoder about an opcode or
// an operand width. The expected values are hand-computed from the format docs (docs/165 §4/§6/§9,
// docs/166 §4/§5); no game data, no .m64, no fixtures on disk — CI-runnable on a clean clone.
//
// WHAT EACH SECTION WOULD CATCH IF IT WERE ABSENT (AGENTS §5, docs/167 §167.9.5):
//   [1] minimal SM64 song: a walker that mis-parses channel/layer discovery, a note form's operand layout,
//       the gate law, or the note-key transposition chain. The pinned (tick,key,gate,velocity) multiset is
//       the one that goes red if time advances by a note's GATE instead of by the DELAY command: ticks would
//       become 0,6,12 instead of 0,12,24 and the same asserts fail with a named FAIL line.
//   [2] wrong-ABI refusal: decoding the OoT fixture with the SM64 table must be a named `UnsupportedValue`
//       refusal at offset 0, not a garbage value. Catches a probe that guesses an ABI by order.
//   [3] truncation refusal: a read past `length` in the sequence script must be `TooSmall`, not a clamp.
//   [4] depth bound: a self-recursive call chain must stop at depth 4, report `depthRefusals == 1` and the
//       rest of the fixture must decode — a decoder that recurses without a bound hangs here.
//   [5] totality: an unknown byte of KNOWN width (a channel-context command in a sequence script) is
//       consumed and counted; a byte of UNKNOWN width stops that script and is named. Catches a decoder that
//       guesses operand widths and desynchronises, and one that silently gives up.
//   [6] loop expansion: a counted loop unrolls exactly N passes with the right tick grid; a 256-pass loop
//       is capped at `maxLoopPasses` and reported. Catches an unroll that loses the loop-back tick or hangs.
//   [7] short-note vs large-note mode: the SAME layer bytes decode to 3 notes in a short-mode channel and to
//       1 note in a large-mode channel. Catches a decoder that ignores the `largeNotes` flag.
//   [8] layer discovery: a channel that starts only layer 2 yields exactly one layer with index 2 (the
//       decoder must not assume the fixed four-layer table).
//   [9] tempo map: tempo commands are collected at the sequence clock's ticks, in order.
//   [10] conditional branch: a recorded-but-not-followed branch (TR is data-dependent). If the walker
//        followed a `beqz` it would emit the second tempo and the pinned tempo map fails.
//   [11] spawned-script truncation: a layer stream without `layer_end` stops at EOF with `truncated` set,
//        which is a VALUE, not a decode failure (docs/165 §4.1).
//   [12] entry-point refusals: unknown ABI id, missing `length`, `length` larger than the supplied span.
//
// Exit 0 = every check passed; exit 1 = at least one failed. Prints one PASS/FAIL line per check.

#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/mml_seq.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::n64::MmlAbi;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::MmlChannel;
using akseq::codec::n64::MmlCommand;
using akseq::codec::n64::MmlCommandKind;
using akseq::codec::n64::MmlDecodeOptions;
using akseq::codec::n64::MmlDecodeStats;
using akseq::codec::n64::MmlLayer;
using akseq::codec::n64::MmlOpRule;
using akseq::codec::n64::MmlSequence;
using akseq::codec::n64::Result;

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long got, long long want, const std::string& what) {
  check(got == want, what + " (got " + std::to_string(got) + ", want " + std::to_string(want) + ")");
}

std::string describe(const MmlCommand& command) {
  return "tick=" + std::to_string(command.tick) + " kind=" +
         std::to_string(static_cast<int>(command.kind)) + " key=" + std::to_string(command.key) +
         " gate=" + std::to_string(command.gateTicks) + " vel=" + std::to_string(command.velocity);
}

// "tick,key,gate,velocity" for every note-family command of a layer, in walk order.
std::vector<std::string> noteMultiset(const MmlLayer& layer) {
  std::vector<std::string> out;
  for (const MmlCommand& command : layer.commands) {
    if (command.kind == MmlCommandKind::Note || command.kind == MmlCommandKind::NoteVelocityGate ||
        command.kind == MmlCommandKind::ShortNote) {
      out.push_back(std::to_string(command.tick) + "," + std::to_string(command.key) + "," +
                    std::to_string(command.gateTicks) + "," + std::to_string(command.velocity));
    }
  }
  return out;
}

std::string join(const std::vector<std::string>& values) {
  std::string out;
  for (const std::string& value : values) {
    if (!out.empty()) out += " ";
    out += value;
  }
  return out.empty() ? "(none)" : out;
}

void checkMultiset(const std::vector<std::string>& got, const std::vector<std::string>& want,
                   const std::string& what) {
  check(got == want, what + " (got " + join(got) + ", want " + join(want) + ")");
}

bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

bool anyDiagnosticContains(const MmlSequence& sequence, const std::string& needle) {
  for (const std::string& diagnostic : sequence.diagnostics) {
    if (contains(diagnostic, needle)) return true;
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------
// Fixtures are assembled from the ABI's own tables (docs/167 §167.9.1).
// ------------------------------------------------------------------------------------------------------------

struct Writer {
  std::vector<std::uint8_t> bytes;
  std::uint32_t mark() const { return static_cast<std::uint32_t>(bytes.size()); }
  void put(std::uint8_t value) { bytes.push_back(value); }
  void put16(std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
  void var(std::uint16_t value) {
    if (value < 0x80u) {
      bytes.push_back(static_cast<std::uint8_t>(value));
    } else {
      bytes.push_back(static_cast<std::uint8_t>(0x80u | (value >> 8)));
      bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    }
  }
  void patch16(std::uint32_t at, std::uint32_t value) {
    bytes[at] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFFu);
  }
};

const std::array<MmlOpRule, 256>& tableFor(const MmlAbi& abi, std::uint8_t section) {
  if (section == akseq::codec::n64::kMmlSectionSequence) return abi.sequenceRules;
  if (section == akseq::codec::n64::kMmlSectionChannel) return abi.channelRules;
  return abi.layerRules;
}

// The opcode byte whose row has this mnemonic in this context; for a masked family the family base with a
// zero inline argument (callers OR in the inline value they want).
std::uint8_t opcode(const MmlAbi& abi, std::uint8_t section, const char* mnemonic) {
  const std::array<MmlOpRule, 256>& table = tableFor(abi, section);
  for (std::size_t i = 0; i < table.size(); ++i) {
    const MmlOpRule& row = table[i];
    if ((row.sections & section) == 0) continue;
    if (std::strcmp(row.mnemonic, mnemonic) != 0) continue;
    if (row.inlineMask != 0 && (i & row.inlineMask) != 0) continue;
    return static_cast<std::uint8_t>(i);
  }
  return 0;
}

// First byte that is not a documented command in ANY context of this ABI (a table hole everywhere).
std::uint8_t undefinedByte(const MmlAbi& abi) {
  for (std::size_t i = 0; i < 256; ++i) {
    const bool known = (abi.sequenceRules[i].sections != 0) || (abi.channelRules[i].sections != 0) ||
                       (abi.layerRules[i].sections != 0);
    if (!known) return static_cast<std::uint8_t>(i);
  }
  return 0xFF;
}

const MmlAbi& abi(MmlAbiId id) { return *akseq::codec::n64::mmlAbi(id); }

struct Decoded {
  bool ok = false;
  Code code = Code::Ok;
  std::string detail;
  std::uint64_t offset = 0;
  MmlSequence sequence;
  MmlDecodeStats stats;
};

Decoded decode(const std::vector<std::uint8_t>& bytes, MmlAbiId id) {
  Decoded decoded;
  MmlDecodeOptions options;
  options.length = static_cast<std::uint32_t>(bytes.size());
  Result<MmlSequence> result = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(bytes.data(), bytes.size()), id, options, &decoded.stats);
  decoded.ok = result.ok();
  decoded.code = result.error.code;
  decoded.detail = result.error.detail;
  decoded.offset = result.error.offset;
  if (result.ok()) decoded.sequence = *result;
  return decoded;
}

const MmlChannel& channelAt(const MmlSequence& sequence, int index) {
  return sequence.channels[static_cast<std::size_t>(index)];
}

// ------------------------------------------------------------------------------------------------------------
// [1] The minimal SM64 fixture: two channels, one layer each, a transposition-free melody, a tempo.
// Layout (hand-computed; every opcode comes from the table):
//   seq 0:  seq_setmutebhv 0x60, seq_setmutescale 0x01, seq_settempo 120, seq_initchannels 0x0003,
//           startchannel 0, startchannel 1, delay 48, end
//   ch0:    largenoteson, setinstr 1, setlayer 0 -> layer0, delay 24, end
//   layer0: notedvg p0 delay12 vel64 gate128; notevg p0 vel64 gate128; end
//   ch1:    largenoteson, setinstr 2, setlayer 0 -> layer1, delay 48, end
//   layer1: notedv p0 delay24 vel64; end
// Expected: tempo {0,120}; tick grid 48; layer0 ticks 0,12 (gate 128*delay/256 = 6); layer1 tick 0
// (notedv gate 0 = full length 24); endTick = 48; stats.commands = 23, notes = 3.
// ------------------------------------------------------------------------------------------------------------
std::vector<std::uint8_t> makeSm64Minimal() {
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  Writer writer;

  writer.put(opcode(sm64, seq, "seq_setmutebhv"));
  writer.put(0x60);
  writer.put(opcode(sm64, seq, "seq_setmutescale"));
  writer.put(0x01);
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(0x78);  // 120 BPM
  writer.put(opcode(sm64, seq, "seq_initchannels"));
  writer.put16(0x0003);
  const std::uint32_t start0Patch = writer.mark();
  writer.put(opcode(sm64, seq, "seq_startchannel"));
  writer.put16(0);
  const std::uint32_t start1Patch = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcode(sm64, seq, "seq_startchannel") | 1u));
  writer.put16(0);
  writer.put(opcode(sm64, seq, "delay"));
  writer.put(0x30);
  writer.put(opcode(sm64, seq, "end"));

  const std::uint32_t ch0 = writer.mark();
  writer.put(opcode(sm64, chan, "chan_largenoteson"));
  writer.put(opcode(sm64, chan, "chan_setinstr"));
  writer.put(0x01);
  const std::uint32_t layer0Patch = writer.mark();
  writer.put(opcode(sm64, chan, "chan_setlayer"));
  writer.put16(0);
  writer.put(opcode(sm64, chan, "delay"));
  writer.put(0x18);
  writer.put(opcode(sm64, chan, "end"));

  const std::uint32_t ch1 = writer.mark();
  writer.put(opcode(sm64, chan, "chan_largenoteson"));
  writer.put(opcode(sm64, chan, "chan_setinstr"));
  writer.put(0x02);
  const std::uint32_t layer1Patch = writer.mark();
  writer.put(opcode(sm64, chan, "chan_setlayer"));
  writer.put16(0);
  writer.put(opcode(sm64, chan, "delay"));
  writer.put(0x30);
  writer.put(opcode(sm64, chan, "end"));

  const std::uint32_t layer0 = writer.mark();
  writer.put(opcode(sm64, layer, "layer_note0"));  // pitch 0 inline
  writer.var(12);
  writer.put(64);   // velocity
  writer.put(128);  // gate
  writer.put(opcode(sm64, layer, "layer_note2"));
  writer.put(64);
  writer.put(128);
  writer.put(opcode(sm64, layer, "end"));

  const std::uint32_t layer1 = writer.mark();
  writer.put(opcode(sm64, layer, "layer_note1"));
  writer.var(24);
  writer.put(64);
  writer.put(opcode(sm64, layer, "end"));

  writer.patch16(start0Patch + 1, ch0);
  writer.patch16(start1Patch + 1, ch1);
  writer.patch16(layer0Patch + 1, layer0);
  writer.patch16(layer1Patch + 1, layer1);
  return writer.bytes;
}

void testSm64Minimal() {
  std::printf("[1] SM64 minimal song: discovery, note forms, gate law, tick grid\n");
  const Decoded decoded = decode(makeSm64Minimal(), MmlAbiId::Sm64);
  check(decoded.ok, "the minimal SM64 fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;

  const MmlSequence& sequence = decoded.sequence;
  check(sequence.abi == MmlAbiId::Sm64, "sequence.abi is sm64");
  checkEq(sequence.tempo.size(), 1, "tempo map length");
  if (!sequence.tempo.empty()) {
    checkEq(sequence.tempo[0].tick, 0, "tempo point 0 tick");
    checkEq(sequence.tempo[0].bpm, 120, "tempo point 0 bpm");
  }
  checkEq(sequence.endTick, 48, "sequence endTick (longest channel)");
  checkEq(decoded.stats.commands, 23, "stats.commands");
  checkEq(decoded.stats.notes, 3, "stats.notes");
  checkEq(decoded.stats.callExpansions, 0, "stats.callExpansions");
  checkEq(decoded.stats.loopPasses, 0, "stats.loopPasses");
  checkEq(decoded.stats.jumpsFollowed, 0, "stats.jumpsFollowed");
  checkEq(decoded.stats.unknownCommands, 0, "stats.unknownCommands");
  checkEq(decoded.stats.truncatedReads, 0, "stats.truncatedReads");
  checkEq(decoded.stats.depthRefusals, 0, "stats.depthRefusals");
  check(sequence.diagnostics.empty(), "no diagnostics on a clean retail-shaped fixture");
  checkEq(sequence.commands.size(), 8, "sequence-context commands");
  for (const MmlCommand& command : sequence.commands) {
    check(command.section == akseq::codec::n64::kMmlSectionSequence,
          "sequence command is tagged sequence-context (" + describe(command) + ")");
  }

  check(channelAt(sequence, 0).present, "channel 0 present");
  check(channelAt(sequence, 1).present, "channel 1 present");
  check(!channelAt(sequence, 2).present, "channel 2 absent");
  checkEq(channelAt(sequence, 0).endTick, 24, "channel 0 endTick");
  checkEq(channelAt(sequence, 1).endTick, 48, "channel 1 endTick");
  checkEq(channelAt(sequence, 0).program, 1, "channel 0 last instrument");
  checkEq(channelAt(sequence, 1).program, 2, "channel 1 last instrument");
  checkEq(channelAt(sequence, 0).commands.size(), 5, "channel 0 command count");
  checkEq(channelAt(sequence, 1).commands.size(), 5, "channel 1 command count");
  for (const MmlCommand& command : channelAt(sequence, 0).commands) {
    check(command.section == akseq::codec::n64::kMmlSectionChannel,
          "channel command is tagged channel-context (" + describe(command) + ")");
  }

  checkEq(channelAt(sequence, 0).layers.size(), 1, "channel 0 layer count");
  checkEq(channelAt(sequence, 1).layers.size(), 1, "channel 1 layer count");
  if (channelAt(sequence, 0).layers.empty() || channelAt(sequence, 1).layers.empty()) return;
  const MmlLayer& layer0 = channelAt(sequence, 0).layers[0];
  const MmlLayer& layer1 = channelAt(sequence, 1).layers[0];
  checkEq(layer0.index, 0, "channel 0 layer index");
  checkEq(layer1.index, 0, "channel 1 layer index");
  checkEq(layer0.endTick, 24, "layer 0 endTick");
  checkEq(layer1.endTick, 24, "layer 1 endTick");
  checkEq(layer0.commands.size(), 3, "layer 0 command count");
  checkEq(layer1.commands.size(), 2, "layer 1 command count");

  // THE TICK-GRID PIN. Time advances on the delay operands (12 then the notevg's re-used 12, then 24 for
  // channel 1's notedv), never on a note's gate. A walker that adds gateTicks here reads 0,6,12 and fails
  // with this named line.
  const std::vector<std::string> want0{"0,0,6,64", "12,0,6,64"};
  const std::vector<std::string> want1{"0,0,24,64"};
  checkMultiset(noteMultiset(layer0), want0, "layer 0 (tick,key,gate,velocity) multiset");
  checkMultiset(noteMultiset(layer1), want1, "layer 1 (tick,key,gate,velocity) multiset");
  for (const MmlCommand& command : layer0.commands) {
    check(command.section == akseq::codec::n64::kMmlSectionLayer,
          "layer command is tagged layer-context (" + describe(command) + ")");
  }
  check(layer0.commands[2].kind == MmlCommandKind::End, "layer 0 ends with End");
}

// ------------------------------------------------------------------------------------------------------------
// [2]+[3]+[4] OoT full fixture: two channels, layer forms, an inline channel delay, tempo, a relative-branch
// byte that is legal in OoT and not in SM64 (the wrong-ABI probe).
// Layout: seq runseq(0,0), tempo 120, initchan 0x0003, ldchan 0 -> ch0, ldchan 1 -> ch1, delay1, end
//         ch0: noshort, instr 5, ldlayer 0 -> layer0, cdelay 3 (inline), end
//         ch1: noshort, instr 6, ldlayer 1 -> layer1, delay 24, end
//         layer0: notedvg p0 d12 v64 g128; notedv p0 d12 v64; notevg p0 v64 g128; end
//         layer1: notedvg p0 d24 v64 g128; end
// Expected: tempo {0,120}; ch0 command ticks 0,0,0,0,3 (cdelay advances 3); layer0 ticks 0,12,24 gates
// 6,12,6 (notedv's gate 0 = full 12); layer1 tick 0 gate 12; endTick = 36; stats.commands 23, notes 4.
// ------------------------------------------------------------------------------------------------------------
std::vector<std::uint8_t> makeOotFixture() {
  const MmlAbi& oot = abi(MmlAbiId::Oot);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  Writer writer;

  writer.put(opcode(oot, seq, "runseq"));
  writer.put(0x00);
  writer.put(0x00);
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(0x78);
  writer.put(opcode(oot, seq, "initchan"));
  writer.put16(0x0003);
  const std::uint32_t chan0Patch = writer.mark();
  writer.put(opcode(oot, seq, "ldchan"));
  writer.put16(0);
  const std::uint32_t chan1Patch = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcode(oot, seq, "ldchan") | 1u));
  writer.put16(0);
  writer.put(opcode(oot, seq, "delay1"));
  writer.put(opcode(oot, seq, "end"));

  const std::uint32_t ch0 = writer.mark();
  writer.put(opcode(oot, chan, "noshort"));
  writer.put(opcode(oot, chan, "instr"));
  writer.put(0x05);
  const std::uint32_t layer0Patch = writer.mark();
  writer.put(opcode(oot, chan, "ldlayer"));
  writer.put16(0);
  writer.put(static_cast<std::uint8_t>(opcode(oot, chan, "cdelay") | 3u));  // inline 3-tick delay
  writer.put(opcode(oot, chan, "end"));

  const std::uint32_t ch1 = writer.mark();
  writer.put(opcode(oot, chan, "noshort"));
  writer.put(opcode(oot, chan, "instr"));
  writer.put(0x06);
  const std::uint32_t layer1Patch = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcode(oot, chan, "ldlayer") | 1u));
  writer.put16(0);
  writer.put(opcode(oot, chan, "delay"));
  writer.var(24);
  writer.put(opcode(oot, chan, "end"));

  const std::uint32_t layer0 = writer.mark();
  writer.put(opcode(oot, layer, "notedvg"));
  writer.var(12);
  writer.put(64);
  writer.put(128);
  writer.put(opcode(oot, layer, "notedv"));
  writer.var(12);
  writer.put(64);
  writer.put(opcode(oot, layer, "notevg"));
  writer.put(64);
  writer.put(128);
  writer.put(opcode(oot, layer, "end"));

  const std::uint32_t layer1 = writer.mark();
  writer.put(opcode(oot, layer, "notedvg"));
  writer.var(24);
  writer.put(64);
  writer.put(128);
  writer.put(opcode(oot, layer, "end"));

  writer.patch16(chan0Patch + 1, ch0);
  writer.patch16(chan1Patch + 1, ch1);
  writer.patch16(layer0Patch + 1, layer0);
  writer.patch16(layer1Patch + 1, layer1);
  return writer.bytes;
}

void testOotFixture() {
  std::printf("[2] OoT fixture + wrong-ABI refusal + MM delta compatibility\n");
  const std::vector<std::uint8_t> bytes = makeOotFixture();
  const Decoded oot = decode(bytes, MmlAbiId::Oot);
  check(oot.ok, "the OoT fixture decodes with the OoT ABI (detail: " + oot.detail + ")");
  if (!oot.ok) return;
  checkEq(oot.sequence.tempo.size(), 1, "OoT tempo map length");
  if (!oot.sequence.tempo.empty()) checkEq(oot.sequence.tempo[0].bpm, 120, "OoT tempo bpm");
  checkEq(oot.sequence.endTick, 36, "OoT sequence endTick (longest layer)");
  checkEq(oot.stats.commands, 23, "OoT stats.commands");
  checkEq(oot.stats.notes, 4, "OoT stats.notes");
  checkEq(oot.stats.unknownCommands, 0, "OoT stats.unknownCommands");
  check(channelAt(oot.sequence, 0).present, "OoT channel 0 present");
  checkEq(channelAt(oot.sequence, 0).program, 5, "OoT channel 0 instrument");
  checkEq(channelAt(oot.sequence, 0).layers.size(), 1, "OoT channel 0 layer count");
  if (!channelAt(oot.sequence, 0).commands.empty()) {
    const MmlCommand& cdelay = channelAt(oot.sequence, 0).commands[3];
    check(cdelay.kind == MmlCommandKind::Delay, "OoT cdelay row decodes as Delay");
    checkEq(cdelay.tick, 0, "OoT cdelay executes at tick 0");
    check(cdelay.opcode == static_cast<std::uint8_t>(opcode(abi(MmlAbiId::Oot),
                                                           akseq::codec::n64::kMmlSectionChannel,
                                                           "cdelay") |
                                                     3u),
          "OoT cdelay carries its tick count inline");
    if (channelAt(oot.sequence, 0).commands.size() > 4) {
      checkEq(channelAt(oot.sequence, 0).commands[4].tick, 3, "OoT cdelay advances 3 ticks");
    }
  }
  if (!channelAt(oot.sequence, 0).layers.empty()) {
    checkMultiset(noteMultiset(channelAt(oot.sequence, 0).layers[0]),
                  {"0,0,6,64", "12,0,12,64", "24,0,6,64"},
                  "OoT layer 0 (tick,key,gate,velocity) multiset");
  }
  if (!channelAt(oot.sequence, 1).layers.empty()) {
    checkMultiset(noteMultiset(channelAt(oot.sequence, 1).layers[0]), {"0,0,12,64"},
                  "OoT layer 1 (tick,key,gate,velocity) multiset");
  }
  // The MM delta table does not touch any byte in this fixture, so the MM ABI must decode it identically
  // (docs/166 §6.2: "Everything else in §5 is OOT+MM and byte-compatible").
  const Decoded mm = decode(bytes, MmlAbiId::Mm);
  check(mm.ok, "the same fixture decodes with the MM ABI (detail: " + mm.detail + ")");
  if (mm.ok) {
    checkEq(mm.sequence.endTick, 36, "MM endTick matches OoT");
    checkEq(mm.stats.commands, 23, "MM stats.commands matches OoT");
    checkEq(mm.stats.notes, 4, "MM stats.notes matches OoT");
  }
  // Wrong ABI: byte 0 is OoT `runseq`; in the SM64 sequence table that byte is not legal, so this is the
  // named offset-0 refusal, not a silently wrong table (docs/168 N1 item 3).
  const Decoded wrong = decode(bytes, MmlAbiId::Sm64);
  check(!wrong.ok, "the OoT fixture is REFUSED by the SM64 ABI");
  check(wrong.code == Code::UnsupportedValue, "wrong-ABI refusal code is UnsupportedValue");
  check(contains(wrong.detail, "offset 0"), "wrong-ABI detail names offset 0 (" + wrong.detail + ")");
  check(contains(wrong.detail, "not legal in section 'sequence'"),
        "wrong-ABI detail names the sequence section");
}

void testTruncation() {
  std::printf("[3] truncation refusal\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(sm64, seq, "seq_setmutebhv"));
  writer.put(0x60);
  writer.put(opcode(sm64, seq, "delay"));  // var operand byte missing -> reads past length
  const Decoded truncated = decode(writer.bytes, MmlAbiId::Sm64);
  check(!truncated.ok, "a truncated sequence script is a refusal");
  check(truncated.code == Code::TooSmall, "truncation refusal code is TooSmall");
  checkEq(truncated.stats.truncatedReads, 1, "truncation is counted in stats.truncatedReads");
  check(contains(truncated.detail, "truncated"), "truncation detail says the stream is truncated");

  MmlDecodeOptions options;
  const std::uint8_t oneByte[] = {0xFF};
  options.length = 1;
  Result<MmlSequence> exact = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(oneByte, 1), MmlAbiId::Sm64, options, nullptr);
  check(exact.ok(), "a 1-byte [end] stream with a matching length decodes");

  options.length = 0;
  Result<MmlSequence> noLength = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(oneByte, 1), MmlAbiId::Sm64, options, nullptr);
  check(!noLength.ok() && noLength.error.code == Code::TooSmall, "length == 0 is refused with TooSmall");

  options.length = 2;
  Result<MmlSequence> tooLong = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(oneByte, 1), MmlAbiId::Sm64, options, nullptr);
  check(!tooLong.ok() && tooLong.error.code == Code::TooSmall,
        "length larger than the supplied span is refused with TooSmall");

  Result<MmlSequence> unknownAbi = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(oneByte, 1), MmlAbiId::Unknown, options, nullptr);
  check(!unknownAbi.ok() && unknownAbi.error.code == Code::UnsupportedValue,
        "an unknown ABI id is refused with UnsupportedValue");
}

void testDepthBound() {
  std::printf("[4] call-depth bound: reported and dropped, never hung\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(sm64, seq, "call"));
  writer.put16(0);  // recursive self-call: depth 4 allowed, the 5th is refused
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(0x78);
  writer.put(opcode(sm64, seq, "end"));
  const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
  check(decoded.ok, "the recursive-call fixture terminates and decodes (detail: " + decoded.detail + ")");
  checkEq(decoded.stats.depthRefusals, 1, "stats.depthRefusals pins the 5th recursive call");
  checkEq(decoded.stats.callExpansions, 4, "stats.callExpansions pins the 4 allowed calls");
  check(anyDiagnosticContains(decoded.sequence, "exceeds the ABI call/loop depth"),
        "the dropped call is named in diagnostics");
  // The end pops the four frames; each pop returns after the call and re-runs the tempo. Bounded and fast.
  checkEq(decoded.sequence.tempo.size(), 5, "the rest of the script is walked after the refusal");
}

void testTotality() {
  std::printf("[5] totality: unknown known-width consumed+counted; unknown width stops the script\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  {
    Writer writer;
    writer.put(opcode(sm64, seq, "seq_setmutebhv"));
    writer.put(0x60);
    writer.put(opcode(sm64, chan, "chan_break"));  // 0xF6: a channel command seen in a sequence script
    writer.put(opcode(sm64, seq, "seq_settempo"));
    writer.put(0x78);
    writer.put(opcode(sm64, seq, "end"));
    const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
    check(decoded.ok, "a known-width unknown byte does not refuse the stream");
    checkEq(decoded.stats.unknownCommands, 1, "the known-width unknown byte is counted");
    checkEq(decoded.stats.commands, 3, "walking continues after the known-width unknown byte");
    checkEq(decoded.sequence.tempo.size(), 1, "the commands after the unknown byte are decoded");
    check(anyDiagnosticContains(decoded.sequence, "unknown command") &&
              anyDiagnosticContains(decoded.sequence, "offset 0x0002"),
          "the unknown byte is named with its offset");
  }
  {
    Writer writer;
    writer.put(opcode(sm64, seq, "seq_setmutebhv"));
    writer.put(0x60);
    writer.put(opcode(sm64, seq, "seq_settempo"));
    writer.put(0x78);
    writer.put(undefinedByte(sm64));  // no row in ANY context: the width is unknown
    writer.put(opcode(sm64, seq, "end"));
    const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
    check(decoded.ok, "an unknown-width byte stops the script but not the decode");
    checkEq(decoded.stats.unknownCommands, 1, "the unknown-width byte is counted");
    checkEq(decoded.sequence.tempo.size(), 1, "commands before the unknown-width byte were decoded");
    checkEq(decoded.stats.commands, 2, "the script stops at the unknown-width byte");
    check(anyDiagnosticContains(decoded.sequence, "operand width unknown"),
          "the unknown-width stop is named");
    // The first command being illegal in the sequence section is the wrong-ABI refusal, not a value.
    const std::uint8_t oneUnknown[] = {undefinedByte(sm64)};
    MmlDecodeOptions options;
    options.length = 1;
    Result<MmlSequence> refused = akseq::codec::n64::decodeMmlSequence(
        std::span<const std::uint8_t>(oneUnknown, 1), MmlAbiId::Sm64, options, nullptr);
    check(!refused.ok() && refused.error.code == Code::UnsupportedValue,
          "a first command not legal in the sequence section is refused");
  }
}

// A channel whose only layer runs a counted loop around one note. Loop count 3 -> notes at ticks 0,12,24.
std::vector<std::uint8_t> makeSm64LoopFixture(std::uint8_t loopCount) {
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  Writer writer;
  const std::uint32_t ch0Patch = writer.mark();
  writer.put(opcode(sm64, seq, "seq_startchannel"));
  writer.put16(0);
  writer.put(opcode(sm64, seq, "end"));

  const std::uint32_t ch0 = writer.mark();
  writer.put(opcode(sm64, chan, "chan_largenoteson"));
  const std::uint32_t layer0Patch = writer.mark();
  writer.put(opcode(sm64, chan, "chan_setlayer"));
  writer.put16(0);
  writer.put(opcode(sm64, chan, "end"));

  const std::uint32_t layer0 = writer.mark();
  writer.put(opcode(sm64, layer, "loop"));
  writer.put(loopCount);
  writer.put(opcode(sm64, layer, "layer_note0"));
  writer.var(12);
  writer.put(64);
  writer.put(128);
  writer.put(opcode(sm64, layer, "loopend"));
  writer.put(opcode(sm64, layer, "end"));

  writer.patch16(ch0Patch + 1, ch0);
  writer.patch16(layer0Patch + 1, layer0);
  return writer.bytes;
}

void testLoops() {
  std::printf("[6] counted-loop expansion and the unroll cap\n");
  const Decoded three = decode(makeSm64LoopFixture(3), MmlAbiId::Sm64);
  check(three.ok, "loop fixture decodes (detail: " + three.detail + ")");
  if (three.ok && !channelAt(three.sequence, 0).layers.empty()) {
    const MmlLayer& layer = channelAt(three.sequence, 0).layers[0];
    checkEq(three.stats.loopPasses, 3, "stats.loopPasses = 3 for a 3-pass loop");
    checkEq(layer.unrollPasses, 3, "layer.unrollPasses = 3");
    checkEq(three.stats.notes, 3, "the loop body's note is expanded 3 times");
    checkMultiset(noteMultiset(layer), {"0,0,6,64", "12,0,6,64", "24,0,6,64"},
                  "loop body ticks 0,12,24 (the loop-back costs the body's delay)");
    checkEq(layer.endTick, 36, "layer endTick after the loop");
  }
  // Count 0 means 256 passes (u8 decrement, docs/165 §4.4); maxLoopPasses caps the expansion and reports it.
  const Decoded capped = decode(makeSm64LoopFixture(0), MmlAbiId::Sm64);
  check(capped.ok, "the 256-pass loop fixture decodes (detail: " + capped.detail + ")");
  if (capped.ok && !channelAt(capped.sequence, 0).layers.empty()) {
    const MmlLayer& layer = channelAt(capped.sequence, 0).layers[0];
    checkEq(capped.stats.loopPasses, 64, "stats.loopPasses is capped at maxLoopPasses (64)");
    checkEq(capped.stats.notes, 64, "the capped loop expands 64 notes");
    check(layer.truncated, "the capped layer is marked truncated");
    check(anyDiagnosticContains(capped.sequence, "maxLoopPasses"),
          "the dropped loop passes are named in diagnostics");
  }
}

// [7] Short-note vs large-note mode: the SAME layer bytes (00 0C 40 80) mean three short notes in a channel
// that never switched large notes on, and one large note in a channel that did (docs/165 §4.7).
void testNoteModes() {
  std::printf("[7] short-note mode vs large-note mode on the same layer bytes\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  const auto build = [&](bool largeNotes) {
    Writer writer;
    const std::uint32_t ch0Patch = writer.mark();
    writer.put(opcode(sm64, seq, "seq_startchannel"));
    writer.put16(0);
    writer.put(opcode(sm64, seq, "end"));
    const std::uint32_t ch0 = writer.mark();
    if (largeNotes) writer.put(opcode(sm64, chan, "chan_largenoteson"));
    const std::uint32_t layer0Patch = writer.mark();
    writer.put(opcode(sm64, chan, "chan_setlayer"));
    writer.put16(0);
    writer.put(opcode(sm64, chan, "end"));
    const std::uint32_t layer0 = writer.mark();
    writer.put(opcode(sm64, layer, "layer_note0"));  // family 0x00 + pitch 0
    writer.put(0x0C);                                // short: the whole operand; large: var delay
    writer.put(opcode(sm64, layer, "layer_note1"));  // 0x40
    writer.put(opcode(sm64, layer, "layer_note2"));  // 0x80
    writer.put(opcode(sm64, layer, "end"));
    writer.patch16(ch0Patch + 1, ch0);
    writer.patch16(layer0Patch + 1, layer0);
    return writer.bytes;
  };
  const Decoded shortMode = decode(build(false), MmlAbiId::Sm64);
  check(shortMode.ok, "short-mode fixture decodes (detail: " + shortMode.detail + ")");
  if (shortMode.ok && !channelAt(shortMode.sequence, 0).layers.empty()) {
    checkEq(shortMode.stats.notes, 3, "short mode: 3 notes from 00 0C 40 80");
    checkMultiset(noteMultiset(channelAt(shortMode.sequence, 0).layers[0]), {"0,0,6,-1", "12,0,0,-1", "12,0,6,-1"},
                  "short mode note ticks (note1 uses the short default delay 0)");
  }
  const Decoded largeMode = decode(build(true), MmlAbiId::Sm64);
  check(largeMode.ok, "large-mode fixture decodes (detail: " + largeMode.detail + ")");
  if (largeMode.ok && !channelAt(largeMode.sequence, 0).layers.empty()) {
    checkEq(largeMode.stats.notes, 1, "large mode: 1 note from 00 0C 40 80");
    checkMultiset(noteMultiset(channelAt(largeMode.sequence, 0).layers[0]), {"0,0,6,64"},
                  "large mode note tick");
  }
}

void testLayerDiscovery() {
  std::printf("[8] layer discovery from the channel's own layer command\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  Writer writer;
  const std::uint32_t ch0Patch = writer.mark();
  writer.put(opcode(sm64, seq, "seq_startchannel"));
  writer.put16(0);
  writer.put(opcode(sm64, seq, "end"));
  const std::uint32_t ch0 = writer.mark();
  writer.put(opcode(sm64, chan, "chan_largenoteson"));
  const std::uint32_t layer2Patch = writer.mark();
  writer.put(static_cast<std::uint8_t>(opcode(sm64, chan, "chan_setlayer") | 2u));
  writer.put16(0);
  writer.put(opcode(sm64, chan, "end"));
  const std::uint32_t layer2 = writer.mark();
  writer.put(opcode(sm64, layer, "layer_note0"));
  writer.var(6);
  writer.put(64);
  writer.put(128);
  writer.put(opcode(sm64, layer, "end"));
  writer.patch16(ch0Patch + 1, ch0);
  writer.patch16(layer2Patch + 1, layer2);
  const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
  check(decoded.ok, "layer-discovery fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  const MmlChannel& channel = channelAt(decoded.sequence, 0);
  checkEq(channel.layers.size(), 1, "only the started layer exists");
  if (channel.layers.empty()) return;
  checkEq(channel.layers[0].index, 2, "the discovered layer keeps its inline index 2");
  checkEq(decoded.stats.notes, 1, "the layer's note is decoded");
}

void testTempoMap() {
  std::printf("[9] tempo map collection\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(120);
  writer.put(opcode(sm64, seq, "delay"));
  writer.put(24);
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(90);
  writer.put(opcode(sm64, seq, "delay1"));
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(140);
  writer.put(opcode(sm64, seq, "end"));
  const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
  check(decoded.ok, "tempo fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  checkEq(decoded.sequence.tempo.size(), 3, "three tempo points");
  if (decoded.sequence.tempo.size() == 3) {
    checkEq(decoded.sequence.tempo[0].tick, 0, "tempo 0 tick");
    checkEq(decoded.sequence.tempo[0].bpm, 120, "tempo 0 bpm");
    checkEq(decoded.sequence.tempo[1].tick, 24, "tempo 1 tick after delay 24");
    checkEq(decoded.sequence.tempo[1].bpm, 90, "tempo 1 bpm");
    checkEq(decoded.sequence.tempo[2].tick, 25, "tempo 2 tick after delay1");
    checkEq(decoded.sequence.tempo[2].bpm, 140, "tempo 2 bpm");
  }
  checkEq(decoded.sequence.endTick, 25, "sequence endTick with no channels");
}

void testConditionalBranchNotFollowed() {
  std::printf("[10] conditional branch is recorded but not followed\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(sm64, seq, "seq_setmutebhv"));
  writer.put(0x60);
  const std::uint32_t branchAt = writer.mark();
  writer.put(opcode(sm64, seq, "beqz"));
  writer.put16(0);  // patched to the "skipped" tempo below
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(120);
  writer.put(opcode(sm64, seq, "end"));
  const std::uint32_t skippedTempo = writer.mark();
  writer.put(opcode(sm64, seq, "seq_settempo"));
  writer.put(130);
  writer.put(opcode(sm64, seq, "end"));
  writer.patch16(branchAt + 1, skippedTempo);
  const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
  check(decoded.ok, "branch fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  checkEq(decoded.sequence.tempo.size(), 1, "the fall-through path is taken, not the branch");
  if (!decoded.sequence.tempo.empty()) {
    checkEq(decoded.sequence.tempo[0].bpm, 120, "the fall-through tempo is the one recorded");
  }
  checkEq(decoded.stats.jumpsFollowed, 0, "a conditional branch is not counted as a followed jump");
  check(decoded.sequence.commands.size() >= 4, "the branch command itself is recorded");
  bool branchRecorded = false;
  for (const MmlCommand& command : decoded.sequence.commands) {
    if (command.kind == MmlCommandKind::BranchIf) {
      branchRecorded = true;
      checkEq(command.target, skippedTempo, "the branch records its resolved target");
    }
  }
  check(branchRecorded, "the conditional branch is present in the command stream");
}

// [10b] THE OoT/MM KOKIRI/HYRULE DISPATCH. `ldi`/`sub` make TR provable, so `rbeqz` must take its target and
// skip the fallback tempo+jump. An implementation that records every conditional branch but never follows it
// leaves the fallback path in the tempo map (the intro's music is skipped and the wrong section plays).
void testConditionalBranchDispatch() {
  std::printf("[10b] OoT rbeqz dispatch after ldi/sub skips the fallback jump\n");
  const MmlAbi& oot = abi(MmlAbiId::Oot);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(oot, seq, "ldi"));
  writer.put(1);
  writer.put(opcode(oot, seq, "sub"));
  writer.put(1);  // TR = 1 - 1 = 0
  const std::uint32_t branchAt = writer.mark();
  writer.put(opcode(oot, seq, "rbeqz"));
  writer.put(0);  // patched below
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(120);  // the fallback path: must NOT be executed
  const std::uint32_t fallbackJump = writer.mark();
  writer.put(opcode(oot, seq, "jump"));
  writer.put16(0);
  const std::uint32_t goodPath = writer.mark();
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(130);
  writer.put(opcode(oot, seq, "end"));
  const std::uint32_t fallbackEnd = writer.mark();
  writer.put(opcode(oot, seq, "end"));
  writer.bytes[branchAt + 1] =
      static_cast<std::uint8_t>(goodPath - (branchAt + 2));  // rbeqz is relative to the next instruction
  writer.patch16(fallbackJump + 1, fallbackEnd);

  const Decoded decoded = decode(writer.bytes, MmlAbiId::Oot);
  check(decoded.ok, "rbeqz dispatch fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  checkEq(decoded.sequence.tempo.size(), 1, "rbeqz dispatch: only the taken branch's tempo exists");
  if (!decoded.sequence.tempo.empty()) {
    checkEq(decoded.sequence.tempo[0].bpm, 130, "rbeqz dispatch: TR == 0 takes the branch target");
  }
  checkEq(decoded.stats.jumpsFollowed, 1, "rbeqz dispatch: the branch counts as one followed jump");
  bool branchSeen = false;
  for (const MmlCommand& command : decoded.sequence.commands) {
    if (command.offset == branchAt && command.kind == MmlCommandKind::BranchIfRelative) {
      branchSeen = true;
      checkEq(command.target, goodPath, "rbeqz dispatch: the branch resolves to the good path");
    }
  }
  check(branchSeen, "rbeqz dispatch: the conditional branch is in the command stream");
}

// [10c] `stio`/`ldio` carry a value between scripts; `sub` makes it negative, so `rbltz` takes its target. This is
// the same dispatch through the sequence's IO ports (Kokiri Forest's intro pattern), not just ldi/sub immediates.
void testConditionalBranchViaIoPorts() {
  std::printf("[10c] OoT rbltz dispatch through stio/ldio + sub skips the fallback jump\n");
  const MmlAbi& oot = abi(MmlAbiId::Oot);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(oot, seq, "ldi"));
  writer.put(5);
  writer.put(static_cast<std::uint8_t>(opcode(oot, seq, "stio") | 2u));  // io[2] = 5
  writer.put(opcode(oot, seq, "ldi"));
  writer.put(0);
  writer.put(static_cast<std::uint8_t>(opcode(oot, seq, "ldio") | 2u));  // TR = io[2] = 5
  writer.put(opcode(oot, seq, "sub"));
  writer.put(8);  // TR = 5 - 8 = -3
  const std::uint32_t branchAt = writer.mark();
  writer.put(opcode(oot, seq, "rbltz"));
  writer.put(0);  // patched below
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(120);
  const std::uint32_t fallbackJump = writer.mark();
  writer.put(opcode(oot, seq, "jump"));
  writer.put16(0);
  const std::uint32_t goodPath = writer.mark();
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(140);
  writer.put(opcode(oot, seq, "end"));
  const std::uint32_t fallbackEnd = writer.mark();
  writer.put(opcode(oot, seq, "end"));
  writer.bytes[branchAt + 1] = static_cast<std::uint8_t>(goodPath - (branchAt + 2));
  writer.patch16(fallbackJump + 1, fallbackEnd);

  const Decoded decoded = decode(writer.bytes, MmlAbiId::Oot);
  check(decoded.ok, "rbltz dispatch fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  checkEq(decoded.sequence.tempo.size(), 1, "rbltz dispatch: only the taken branch's tempo exists");
  if (!decoded.sequence.tempo.empty()) {
    checkEq(decoded.sequence.tempo[0].bpm, 140, "rbltz dispatch: TR < 0 takes the branch target");
  }
  checkEq(decoded.stats.jumpsFollowed, 1, "rbltz dispatch: the branch counts as one followed jump");
}

// [10d] A top-level Jump that falls through into a backward Jump must stop after ONE pass. The backward target
// (0x0050 in a Kokiri-shaped script) was reached by fall-through, not named by the earlier jump; without the
// visited-offset guard the walker replays 0x0050..0x00A6 and the intro's tempo/notes appear twice.
void testTopLevelFallthroughLoopStops() {
  std::printf("[10d] top-level fall-through back-edge jump stops after one pass\n");
  const MmlAbi& oot = abi(MmlAbiId::Oot);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(oot, seq, "jump"));
  writer.put16(6);  // skip the fallback (offsets 3..5) to the body at 6
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(90);  // not executed
  writer.put(opcode(oot, seq, "end"));  // offset 5
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(100);  // offset 6
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(110);  // offset 8
  writer.put(opcode(oot, seq, "jump"));
  writer.put16(8);  // offset 10: backward to 8, reached by fall-through
  writer.put(opcode(oot, seq, "tempo"));
  writer.put(120);  // offset 13: must never replay
  writer.put(opcode(oot, seq, "end"));

  const Decoded decoded = decode(writer.bytes, MmlAbiId::Oot);
  check(decoded.ok, "fall-through loop fixture decodes (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  checkEq(decoded.sequence.tempo.size(), 2, "fall-through loop: the body's two tempi are recorded once");
  if (decoded.sequence.tempo.size() == 2) {
    checkEq(decoded.sequence.tempo[0].bpm, 100, "fall-through loop: first body tempo");
    checkEq(decoded.sequence.tempo[1].bpm, 110, "fall-through loop: second body tempo (no replay)");
  }
  checkEq(decoded.stats.jumpsFollowed, 1, "fall-through loop: only the initial forward jump is followed");
  check(anyDiagnosticContains(decoded.sequence, "loop back edge"),
        "fall-through loop: the back edge is named in diagnostics");
}

void testSpawnedTruncation() {
  std::printf("[11] a layer stream without layer_end stops at EOF as a value\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  Writer writer;
  const std::uint32_t ch0Patch = writer.mark();
  writer.put(opcode(sm64, seq, "seq_startchannel"));
  writer.put16(0);
  writer.put(opcode(sm64, seq, "end"));
  const std::uint32_t ch0 = writer.mark();
  writer.put(opcode(sm64, chan, "chan_largenoteson"));
  const std::uint32_t layer0Patch = writer.mark();
  writer.put(opcode(sm64, chan, "chan_setlayer"));
  writer.put16(0);
  writer.put(opcode(sm64, chan, "end"));
  const std::uint32_t layer0 = writer.mark();
  writer.put(opcode(sm64, layer, "layer_note0"));
  writer.var(12);
  writer.put(64);
  writer.put(128);
  // no layer end: the stream ends right after the note
  writer.patch16(ch0Patch + 1, ch0);
  writer.patch16(layer0Patch + 1, layer0);
  const Decoded decoded = decode(writer.bytes, MmlAbiId::Sm64);
  check(decoded.ok, "the end-free layer stream decodes as a value (detail: " + decoded.detail + ")");
  if (!decoded.ok) return;
  checkEq(decoded.stats.notes, 1, "the note before EOF is decoded");
  checkEq(decoded.stats.truncatedReads, 1, "the spawned-script truncation is counted");
  check(!channelAt(decoded.sequence, 0).layers.empty() &&
            channelAt(decoded.sequence, 0).layers[0].truncated,
        "the layer is marked truncated");
  check(anyDiagnosticContains(decoded.sequence, "runs past the stream end"),
        "the EOF stop is named in diagnostics");
}

void testEntryPointRefusals() {
  std::printf("[12] decode-entry validation\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  Writer writer;
  writer.put(opcode(sm64, seq, "seq_setmutebhv"));
  writer.put(0x60);
  writer.put(opcode(sm64, seq, "end"));
  MmlDecodeOptions options;
  options.length = writer.mark();
  MmlDecodeStats stats;
  Result<MmlSequence> result = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(writer.bytes.data(), writer.bytes.size()), MmlAbiId::Sm64, options,
      &stats);
  check(result.ok(), "a null-free minimal decode succeeds");
  checkEq(stats.commands, 2, "the minimal decode counted its commands");
  // An empty stream cannot decode: the sequence script has no first command.
  MmlDecodeOptions empty;
  empty.length = 1;
  const std::uint8_t filler[] = {undefinedByte(sm64)};
  Result<MmlSequence> emptyResult = akseq::codec::n64::decodeMmlSequence(
      std::span<const std::uint8_t>(filler, 1), MmlAbiId::Sm64, empty, nullptr);
  check(!emptyResult.ok() && emptyResult.error.code == Code::UnsupportedValue,
        "a stream whose first sequence byte is illegal is refused");
}

// [13] A note's key is its 6-bit pitch plus the sequence, channel and layer transposition in force at the
// note's tick (SM64 law docs/165 §6.3/§7.1; the same fields exist in OoT docs/166 §4.7). `seq_transpose` sets,
// `seq_transposerel` adds, channel and layer `transpose` set. A final key >= 0x80 is a suppressed note
// (docs/165 §6.3), counted, not silently dropped from the stream.
void testTranspositionChain() {
  std::printf("[13] note key after the transposition chain\n");
  const MmlAbi& sm64 = abi(MmlAbiId::Sm64);
  const std::uint8_t seq = akseq::codec::n64::kMmlSectionSequence;
  const std::uint8_t chan = akseq::codec::n64::kMmlSectionChannel;
  const std::uint8_t layer = akseq::codec::n64::kMmlSectionLayer;
  const auto build = [&](int layerTranspose, int pitch) {
    Writer writer;
    writer.put(opcode(sm64, seq, "seq_transpose"));
    writer.put(2);
    writer.put(opcode(sm64, seq, "seq_transposerel"));
    writer.put(3);  // total sequence transpose = 5
    const std::uint32_t ch0Patch = writer.mark();
    writer.put(opcode(sm64, seq, "seq_startchannel"));
    writer.put16(0);
    writer.put(opcode(sm64, seq, "end"));
    const std::uint32_t ch0 = writer.mark();
    writer.put(opcode(sm64, chan, "chan_largenoteson"));
    writer.put(opcode(sm64, chan, "chan_transpose"));
    writer.put(3);
    const std::uint32_t layer0Patch = writer.mark();
    writer.put(opcode(sm64, chan, "chan_setlayer"));
    writer.put16(0);
    writer.put(opcode(sm64, chan, "end"));
    const std::uint32_t layer0 = writer.mark();
    writer.put(opcode(sm64, layer, "layer_transpose"));
    writer.put(static_cast<std::uint8_t>(layerTranspose));
    writer.put(static_cast<std::uint8_t>(opcode(sm64, layer, "layer_note0") |
                                         static_cast<std::uint8_t>(pitch)));
    writer.var(12);
    writer.put(64);
    writer.put(128);
    writer.put(opcode(sm64, layer, "end"));
    writer.patch16(ch0Patch + 1, ch0);
    writer.patch16(layer0Patch + 1, layer0);
    return writer.bytes;
  };
  const Decoded raised = decode(build(4, 5), MmlAbiId::Sm64);
  check(raised.ok, "transposition fixture decodes (detail: " + raised.detail + ")");
  if (raised.ok && !channelAt(raised.sequence, 0).layers.empty()) {
    checkMultiset(noteMultiset(channelAt(raised.sequence, 0).layers[0]), {"0,17,6,64"},
                  "key = pitch 5 + sequence 5 + channel 3 + layer 4 = 17");
  }
  const Decoded suppressed = decode(build(100, 40), MmlAbiId::Sm64);
  check(suppressed.ok, "suppression fixture decodes (detail: " + suppressed.detail + ")");
  checkEq(suppressed.stats.suppressedNotes, 1, "a final key >= 0x80 is counted as suppressed");
  if (suppressed.ok && !channelAt(suppressed.sequence, 0).layers.empty()) {
    checkMultiset(noteMultiset(channelAt(suppressed.sequence, 0).layers[0]), {"0,148,6,64"},
                  "the suppressed note keeps its computed key in the stream");
  }
}

}  // namespace

int main() {
  std::printf("n64_seq: synthetic N64 MML walker checks (no game data)\n");
  testSm64Minimal();
  testOotFixture();
  testTruncation();
  testDepthBound();
  testTotality();
  testLoops();
  testNoteModes();
  testLayerDiscovery();
  testTempoMap();
  testConditionalBranchNotFollowed();
  testConditionalBranchDispatch();
  testConditionalBranchViaIoPorts();
  testTopLevelFallthroughLoopStops();
  testSpawnedTruncation();
  testEntryPointRefusals();
  testTranspositionChain();
  std::printf("n64_seq: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
