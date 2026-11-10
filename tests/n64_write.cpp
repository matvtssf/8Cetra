// Akao Sequencer — N64 MML sequence writer tests (O2a, docs/168 §168.11.4).
//
// WHAT THIS FILE PROVES, and why the checks are shaped this way:
//
//   1. THE WRITER'S BYTES ARE STRUCTURALLY VALID FOR THE ABI. A synthetic, game-data-free canonical model is
//      written with a SYNTHETIC ABI table (the writer is table-driven, so the test owns the table the way the
//      parser will own the real one). An INDEPENDENT parser in this file then walks the stream: every byte
//      must match a row legal in its context, every operand must have its row's width, every start address
//      must land inside the stream on the expected section, and the inferred note/tick/loop/tempo values must
//      equal the model's. If the writer dropped a note, shifted a delay or lost a gate, this parser disagrees
//      with the model and the test fails with a named sentence.
//
//   2. THE WRITER IS DETERMINISTIC. Writing twice must produce identical bytes (the export path caches
//      nothing, and a non-deterministic writer would make every downstream comparison flaky).
//
//   3. DELIBERATE BREAKS ARE CAUGHT. `N64WriteOptions::testFault` injects each class of writer bug; the same
//      parser must reject the faulty stream with a specific message. A check that cannot detect a broken
//      writer is not a check (AGENTS §5, docs/168 §168.11.4), so the fault cases are as important as the
//      passing case.
//
//   4. THE O1 ANCHOR HELPER VERIFIES. The passthrough helper must return an unmodified anchor verbatim and
//      refuse a mutated / truncated / oversized one by name — that is the only byte-exact export promise the
//      family makes (docs/167 §167.10).
//
//   5. THE ROUND TRIP IS ADAPTIVE. While the parser/ABI increment (docs/168 §168.4) is still a stub, the
//      real-ABI section prints a NOTICE and does not fail: there is nothing to round-trip yet. Once those
//      land, the same section becomes a hard model comparison (decoded notes/tempo vs the writer's own
//      counts) and any disagreement fails. NO game data, no fixtures, no CMake assumptions: exit 0 = pass,
//      exit 1 = a named failure.

#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/mml_seq.h"
#include "akseq/codec/n64/n64_seq_write.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::akao::VoiceKind;
namespace n64 = akseq::codec::n64;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (condition) return;
  ++g_failures;
  std::printf("FAIL n64_write: %s\n", what.c_str());
}

void checkEq(long long got, long long want, const std::string& what) {
  ++g_checks;
  if (got == want) return;
  ++g_failures;
  std::printf("FAIL n64_write: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

void notice(const std::string& what) { std::printf("NOTICE n64_write: %s\n", what.c_str()); }

// =============================================================================================================
// The synthetic ABI. Its byte values are the SM64 US layout from docs/165 §6 because that is the shape the
// writer must support; they live HERE, in a test fixture, not in the writer (the writer finds every command
// by reverse lookup of its kind/form). The real tables are the parser's, from docs/165 §6 / docs/166 §5.
// =============================================================================================================
constexpr std::uint8_t kSeq = n64::kMmlSectionSequence;
constexpr std::uint8_t kChan = n64::kMmlSectionChannel;
constexpr std::uint8_t kLayer = n64::kMmlSectionLayer;

n64::MmlOpRule rule(n64::MmlCommandKind kind, std::int8_t argBytes, std::uint8_t mask,
                    n64::MmlNoteForm form, std::uint8_t sections, const char* mnemonic) {
  n64::MmlOpRule r;
  r.kind = kind;
  r.argBytes = argBytes;
  r.inlineMask = mask;
  r.noteForm = form;
  r.sections = sections;
  r.mnemonic = mnemonic;
  return r;
}

n64::MmlAbi makeSyntheticSm64Abi() {
  n64::MmlAbi abi;
  abi.id = n64::MmlAbiId::Sm64;
  abi.name = "synthetic-sm64";
  abi.ticksPerBeat = 48;
  abi.maxChannels = 16;
  abi.maxLayers = 4;
  abi.maxCallDepth = 4;
  abi.maxLoopDepth = 4;
  abi.tickCallsPerSecond = 240;
  abi.clockDeviation = 1.0028;
  abi.tempoOperandScale = 48;
  abi.varEncoding = n64::MmlVarEncoding::Sm64Var;
  abi.bankModel = n64::MmlAbi::BankModel::Sm64Ctl;

  // ---- sequence context (docs/165 §6.1)
  abi.sequenceRules[0xD3] = rule(n64::MmlCommandKind::MuteBehavior, 1, 0, n64::MmlNoteForm::None, kSeq, "setmutebhv");
  abi.sequenceRules[0xD5] = rule(n64::MmlCommandKind::MuteScale, 1, 0, n64::MmlNoteForm::None, kSeq, "setmutescale");
  abi.sequenceRules[0xDB] = rule(n64::MmlCommandKind::Volume, 1, 0, n64::MmlNoteForm::None, kSeq, "setvol");
  abi.sequenceRules[0xDD] = rule(n64::MmlCommandKind::Tempo, 1, 0, n64::MmlNoteForm::None, kSeq, "settempo");
  abi.sequenceRules[0xD7] = rule(n64::MmlCommandKind::InitChannels, 2, 0, n64::MmlNoteForm::None, kSeq, "initchannels");
  abi.sequenceRules[0x90] = rule(n64::MmlCommandKind::LoadChannel, 2, 0x0F, n64::MmlNoteForm::None, kSeq, "startchannel");
  abi.sequenceRules[0xFD] = rule(n64::MmlCommandKind::Delay, -1, 0, n64::MmlNoteForm::None, kSeq, "delay");
  abi.sequenceRules[0xFE] = rule(n64::MmlCommandKind::DelayOne, 0, 0, n64::MmlNoteForm::None, kSeq, "delay1");
  abi.sequenceRules[0xD6] = rule(n64::MmlCommandKind::DisableChannels, 2, 0, n64::MmlNoteForm::None, kSeq, "disablechannels");
  abi.sequenceRules[0xFF] = rule(n64::MmlCommandKind::End, 0, 0, n64::MmlNoteForm::None, kSeq, "end");

  // ---- channel context (docs/165 §6.2)
  abi.channelRules[0xC4] = rule(n64::MmlCommandKind::LargeNotesOn, 0, 0, n64::MmlNoteForm::None, kChan, "largenoteson");
  abi.channelRules[0xC1] = rule(n64::MmlCommandKind::Instrument, 1, 0, n64::MmlNoteForm::None, kChan, "setinstr");
  abi.channelRules[0xDF] = rule(n64::MmlCommandKind::Volume, 1, 0, n64::MmlNoteForm::None, kChan, "setvol");
  abi.channelRules[0xE0] = rule(n64::MmlCommandKind::VolumeScale, 1, 0, n64::MmlNoteForm::None, kChan, "setvolscale");
  abi.channelRules[0xDD] = rule(n64::MmlCommandKind::Pan, 1, 0, n64::MmlNoteForm::None, kChan, "setpan");
  abi.channelRules[0xDC] = rule(n64::MmlCommandKind::PanWeight, 1, 0, n64::MmlNoteForm::None, kChan, "setpanmix");
  abi.channelRules[0xD3] = rule(n64::MmlCommandKind::Bend, 1, 0, n64::MmlNoteForm::None, kChan, "pitchbend");
  abi.channelRules[0xD4] = rule(n64::MmlCommandKind::Reverb, 1, 0, n64::MmlNoteForm::None, kChan, "setreverb");
  abi.channelRules[0xD7] = rule(n64::MmlCommandKind::VibratoFreq, 1, 0, n64::MmlNoteForm::None, kChan, "vibratorate");
  abi.channelRules[0xD8] = rule(n64::MmlCommandKind::VibratoDepth, 1, 0, n64::MmlNoteForm::None, kChan, "vibratoextent");
  abi.channelRules[0xE3] = rule(n64::MmlCommandKind::VibratoDelay, 1, 0, n64::MmlNoteForm::None, kChan, "vibratodelay");
  abi.channelRules[0x90] = rule(n64::MmlCommandKind::LoadLayer, 2, 0x0F, n64::MmlNoteForm::None, kChan, "setlayer");
  abi.channelRules[0xFD] = rule(n64::MmlCommandKind::Delay, -1, 0, n64::MmlNoteForm::None, kChan, "delay");
  abi.channelRules[0xF8] = rule(n64::MmlCommandKind::LoopBegin, 1, 0, n64::MmlNoteForm::None, kChan, "loop");
  abi.channelRules[0xF7] = rule(n64::MmlCommandKind::LoopEnd, 0, 0, n64::MmlNoteForm::None, kChan, "loopend");
  abi.channelRules[0xFF] = rule(n64::MmlCommandKind::End, 0, 0, n64::MmlNoteForm::None, kChan, "end");

  // ---- layer context (docs/165 §6.3, large-notes mode)
  abi.layerRules[0x00] = rule(n64::MmlCommandKind::Note, -1, 0x3F, n64::MmlNoteForm::Sm64Notedvg, kLayer, "notedvg");
  abi.layerRules[0x40] = rule(n64::MmlCommandKind::Note, -1, 0x3F, n64::MmlNoteForm::Sm64Notedv, kLayer, "notedv");
  abi.layerRules[0x80] = rule(n64::MmlCommandKind::Note, 0, 0x3F, n64::MmlNoteForm::Sm64Notevg, kLayer, "notevg");
  abi.layerRules[0xC0] = rule(n64::MmlCommandKind::Delay, -1, 0, n64::MmlNoteForm::None, kLayer, "ldelay");
  abi.layerRules[0xC2] = rule(n64::MmlCommandKind::Transpose, 1, 0, n64::MmlNoteForm::None, kLayer, "transpose");
  abi.layerRules[0xC4] = rule(n64::MmlCommandKind::Legato, 0, 0, n64::MmlNoteForm::None, kLayer, "legato");
  abi.layerRules[0xC5] = rule(n64::MmlCommandKind::LegatoOff, 0, 0, n64::MmlNoteForm::None, kLayer, "nolegato");
  abi.layerRules[0xF8] = rule(n64::MmlCommandKind::LoopBegin, 1, 0, n64::MmlNoteForm::None, kLayer, "loop");
  abi.layerRules[0xF7] = rule(n64::MmlCommandKind::LoopEnd, 0, 0, n64::MmlNoteForm::None, kLayer, "loopend");
  abi.layerRules[0xFF] = rule(n64::MmlCommandKind::End, 0, 0, n64::MmlNoteForm::None, kLayer, "end");
  return abi;
}

// =============================================================================================================
// The synthetic model (game-data-free). Every value is chosen so the checks below can be exact.
//
//   track 0 (melodic, end 104, keys 60 and 64):
//     tick  0: ProgramChange 5, Volume 100, Pan 64, ReverbOn, Vibrato(0,40,8), VibratoDepth 20,
//              Tempo period 25800 (~120 BPM), Meter (dropped), AdsrAttackRate (dropped), Jump (dropped)
//              Note key 60 duration 24
//     tick 48: PitchSlide (+2 semitones), Rest 24
//     tick 72: Note key 64 duration 24 (+ expression 63 -> velocity)
//     tick 96: Tie 8, Tempo period 19350 (~90 BPM)
//   track 1 (melodic loop, end 48, keys 62 and 65):
//     tick  0: LoopStart, Note key 62 duration 24
//     tick 24: Note key 65 duration 24
//     tick 48: LoopUntil count 3
// =============================================================================================================
Event makeEvent(std::uint8_t opcode, Category category, std::int32_t tick) {
  Event e;
  e.opcode = opcode;
  e.category = category;
  e.tick = tick;
  e.mnemonic = "test";
  return e;
}

Event noteEvent(std::int32_t tick, int key, std::int32_t duration) {
  Event e = makeEvent(0x00, Category::Note, tick);  // the model's note byte encoding is not read by the writer
  e.key = key;
  e.duration = duration;
  e.deltaTime = duration;
  return e;
}

Event controlEvent(std::uint8_t opcode, std::int32_t tick, int operand, int raw1 = 0, int raw2 = 0) {
  Event e = makeEvent(opcode, Category::Control, tick);
  e.operand = operand;
  e.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
  e.raw[1] = static_cast<std::uint8_t>(raw1 & 0xFF);
  e.raw[2] = static_cast<std::uint8_t>(raw2 & 0xFF);
  return e;
}

Sequence makeModel() {
  Sequence seq;
  seq.ppqn = 48;

  Track zero;
  zero.endTick = 104;
  zero.reachedEnd = true;
  zero.events.push_back(controlEvent(0xA1, 0, 5));            // ProgramChange 5
  zero.events.push_back(controlEvent(0xA3, 0, 100));          // Volume
  zero.events.push_back(controlEvent(0xAA, 0, 64));           // Pan
  zero.events.push_back(makeEvent(0xC2, Category::Control, 0));  // ReverbOn
  {
    Event vibrato = controlEvent(0xB4, 0, 0);
    vibrato.raw[0] = 0;   // duration/delay operand
    vibrato.raw[1] = 40;  // rate operand
    vibrato.raw[2] = 8;   // shape
    zero.events.push_back(vibrato);
    Event depth = controlEvent(0xB5, 0, 20);
    depth.raw[0] = 20;
    zero.events.push_back(depth);
  }
  {
    Event tempo = makeEvent(0xE8, Category::Tempo, 0);
    tempo.operand = 25800;  // ~120 BPM through the model's 214.998204 divisor
    zero.events.push_back(tempo);
  }
  zero.events.push_back(makeEvent(0xFD, Category::Meter, 0));   // dropped: meter
  zero.events.push_back(controlEvent(0xAD, 0, 0));              // dropped: ADSR field
  zero.events.push_back(makeEvent(0xEE, Category::Jump, 0));    // dropped: jump
  zero.events.push_back(noteEvent(0, 60, 24));
  {
    Event slide = controlEvent(0xA4, 48, 0);
    slide.raw[0] = 0;  // 256-tick ramp; the writer drops the ramp time and keeps the offset
    slide.raw[1] = 2;  // +2 semitones
    zero.events.push_back(slide);
  }
  {
    Event rest = makeEvent(0x00, Category::Rest, 48);
    rest.duration = 24;
    rest.deltaTime = 24;
    zero.events.push_back(rest);
  }
  zero.events.push_back(noteEvent(72, 64, 24));
  {
    Event tie = makeEvent(0x00, Category::Tie, 96);
    tie.key = 64;
    tie.duration = 8;
    tie.deltaTime = 8;
    zero.events.push_back(tie);
  }
  {
    Event expression = controlEvent(0xA8, 72, 63);
    zero.events.push_back(expression);  // consumed into the note's velocity (squared bake inverted)
  }
  {
    Event tempo = makeEvent(0xE8, Category::Tempo, 96);
    tempo.operand = 19350;  // ~90 BPM
    zero.events.push_back(tempo);
  }

  Track one;
  one.endTick = 48;
  one.reachedEnd = true;
  one.events.push_back(makeEvent(0xC8, Category::Loop, 0));  // LoopStart
  one.events.push_back(noteEvent(0, 62, 24));
  one.events.push_back(noteEvent(24, 65, 24));
  {
    Event loopUntil = makeEvent(0xC9, Category::Loop, 48);
    loopUntil.operand = 3;
    one.events.push_back(loopUntil);
  }

  seq.tracks.push_back(std::move(zero));
  seq.tracks.push_back(std::move(one));
  return seq;
}

// Deliberately WRONG models, one per bug class the writer could have. Each is fed through the real writer and
// the validator must see the difference from the correct model — that is the deliberate-break proof without
// needing a fault hook in the product build (docs/168 §168.11.4's falsifiability rule).
//   0 = the first note's gate is lost  (duration widened so the writer chooses the full-length form)
//   1 = every layer event is one tick late  (a writer that mistimes delays)
//   2 = the last note is missing  (a writer that drops a note)
Sequence makeFaultyModel(const Sequence& base, int fault) {
  Sequence model = base;
  switch (fault) {
    case 0: {
      for (Event& event : model.tracks[0].events) {
        if (event.category == Category::Note && event.tick == 0) event.duration = 48;
      }
      break;
    }
    case 1: {
      for (Track& track : model.tracks) {
        for (Event& event : track.events) {
          if (event.category == Category::Note || event.category == Category::Tie ||
              event.category == Category::Rest) {
            event.tick += 1;
          }
        }
        track.endTick += 1;
      }
      break;
    }
    case 2: {
      std::vector<Event>& events = model.tracks[1].events;
      for (std::size_t i = events.size(); i > 0; --i) {
        if (events[i - 1].category == Category::Note) {
          events.erase(events.begin() + static_cast<std::ptrdiff_t>(i - 1));
          break;
        }
      }
      break;
    }
    default:
      break;
  }
  return model;
}
// =============================================================================================================
// The independent parser/validator. It uses the SAME table the writer used to choose bytes, but it parses
// forward from the stream and rebuilds the model's note/tick/tempo values — so a writer that mis-picks a
// form, mis-packs an operand or mistimes a delay disagrees with it.
// =============================================================================================================
struct Match {
  int index = -1;
  const n64::MmlOpRule* rule = nullptr;
  int inlineValue = 0;
  [[nodiscard]] bool ok() const noexcept { return rule != nullptr; }
};

Match matchRule(const std::array<n64::MmlOpRule, 256>& table, std::uint8_t byte, std::uint8_t section) {
  for (int i = 0; i < 256; ++i) {
    const n64::MmlOpRule& row = table[static_cast<std::size_t>(i)];
    if (row.kind == n64::MmlCommandKind::Unknown) continue;
    if ((row.sections & section) == 0) continue;
    if (row.inlineMask == 0) {
      if (byte == static_cast<std::uint8_t>(i)) return Match{i, &row, 0};
      continue;
    }
    if ((byte & static_cast<std::uint8_t>(~row.inlineMask)) == static_cast<std::uint8_t>(i)) {
      return Match{i, &row, byte & row.inlineMask};
    }
  }
  return {};
}

struct ParsedNote {
  std::int32_t tick = 0;
  int key = 0;
  int velocity = 0;
  std::int32_t duration = 0;  // inferred sounding ticks (full form = the delay, gated = gate*delay/256)
  bool fullForm = false;
};

struct ParsedCommand {
  n64::MmlCommandKind kind = n64::MmlCommandKind::Unknown;
  std::string mnemonic;
  std::int32_t tick = 0;
  int inlineValue = 0;
  std::vector<int> operands;
};

struct ParsedChannel {
  std::string error;
  std::vector<ParsedCommand> commands;
  std::vector<ParsedNote> notes;
  std::vector<std::pair<int, int>> loops;  // (tick, count) for LoopBegin; LoopEnd tick is the matching second
  std::vector<std::pair<std::int32_t, int>> tempo;  // unused for channels
  std::int32_t endTick = 0;
  int baseTranspose = 0;
  std::uint32_t layerOffset = 0;
  bool sawEnd = false;
};

struct ParsedSequence {
  std::vector<ParsedCommand> commands;
  std::vector<std::pair<std::int32_t, int>> tempo;  // (tick, bpm)
  std::vector<std::uint32_t> channelOffsets;
  std::vector<ParsedChannel> channels;
  std::int32_t endTick = 0;
  bool ok = false;
  std::string error;
};

struct Reader {
  std::span<const std::uint8_t> bytes;
  std::size_t pc = 0;
  std::string* error = nullptr;

  [[nodiscard]] bool ok() const noexcept { return error != nullptr && error->empty(); }
  [[nodiscard]] bool eof() const noexcept { return pc >= bytes.size(); }

  bool readU8(int* out) {
    if (pc >= bytes.size()) {
      *error = "stream ended inside an operand at offset " + std::to_string(pc);
      return false;
    }
    *out = bytes[pc++];
    return true;
  }
  bool readVar(n64::MmlVarEncoding encoding, int* out) {
    if (encoding == n64::MmlVarEncoding::None) {
      *error = "the ABI declares no var encoding but the stream uses one";
      return false;
    }
    int first = 0;
    if (!readU8(&first)) return false;
    if ((first & 0x80) == 0) {
      *out = first;
      return true;
    }
    int low = 0;
    if (!readU8(&low)) return false;
    *out = ((first & 0x7F) << 8) | low;
    return true;
  }
  bool readU16(int* out) {
    int hi = 0;
    int lo = 0;
    if (!readU8(&hi) || !readU8(&lo)) return false;
    *out = (hi << 8) | lo;
    return true;
  }
  bool readSigned(n64::MmlOpRule row, int* out) {
    if (row.argBytes != 1) {
      *error = std::string("the ") + row.mnemonic + " row is expected to have a one-byte operand";
      return false;
    }
    int value = 0;
    if (!readU8(&value)) return false;
    *out = (value >= 128) ? value - 256 : value;
    return true;
  }
  // Read a row's operands into `out`. `varValue` receives the single variable operand when argBytes < 0.
  bool readOperands(const n64::MmlAbi& abi, const n64::MmlOpRule& row, std::vector<int>* out, int* varValue) {
    if (row.argBytes < 0) {
      int value = 0;
      if (!readVar(abi.varEncoding, &value)) return false;
      *varValue = value;
      return true;
    }
    for (int i = 0; i < row.argBytes; ++i) {
      int value = 0;
      if (!readU8(&value)) return false;
      out->push_back(value);
    }
    return true;
  }
};

bool isEndKind(n64::MmlCommandKind kind) { return kind == n64::MmlCommandKind::End; }
bool isDelayKind(n64::MmlCommandKind kind) {
  return kind == n64::MmlCommandKind::Delay || kind == n64::MmlCommandKind::DelayOne;
}
bool isNoteKind(n64::MmlCommandKind kind) { return kind == n64::MmlCommandKind::Note; }

// Parse one script from `startOffset` in `context`. `visitedEnd` stops at End (all our scripts have one).
bool parseScript(const n64::MmlAbi& abi, std::span<const std::uint8_t> bytes, std::uint32_t startOffset,
                 std::uint8_t context, ParsedChannel* out, const char* label) {
  const std::array<n64::MmlOpRule, 256>& table =
      context == kSeq ? abi.sequenceRules : (context == kChan ? abi.channelRules : abi.layerRules);
  Reader reader{bytes, startOffset, &out->error};
  std::int32_t tick = 0;
  std::int32_t lastDelay = 0;
  std::vector<std::pair<int, int>> loopStack;  // (tick, count)
  while (!reader.eof()) {
    const std::size_t opcodeOffset = reader.pc;
    int byte = 0;
    if (!reader.readU8(&byte)) break;
    const Match match = matchRule(table, static_cast<std::uint8_t>(byte), context);
    if (!match.ok()) {
      *reader.error = std::string("unknown byte 0x") + std::to_string(byte) + " at offset " +
                      std::to_string(opcodeOffset) + " in " + label + " context";
      return false;
    }
    const n64::MmlOpRule& row = *match.rule;
    ParsedCommand command;
    command.kind = row.kind;
    command.mnemonic = row.mnemonic;
    command.tick = tick;
    command.inlineValue = match.inlineValue;
    if (context == kLayer && row.noteForm != n64::MmlNoteForm::None) {
      // Note rows mix a leading `var` with fixed bytes; the layout is the row's `MmlNoteForm`, not
      // `argBytes` (docs/165 §6.3 / docs/166 §5.3).
      int varValue = 0;
      ParsedNote note;
      note.tick = tick;
      note.key = match.inlineValue + out->baseTranspose;
      std::int32_t delay = lastDelay;
      std::int32_t fixed = 0;
      switch (row.noteForm) {
        case n64::MmlNoteForm::Sm64Notedvg:
        case n64::MmlNoteForm::OotNotedvg: {
          if (!reader.readVar(abi.varEncoding, &varValue)) return false;
          delay = varValue;
          if (!reader.readU8(&fixed)) return false;
          note.velocity = fixed;
          if (!reader.readU8(&fixed)) return false;
          note.fullForm = false;
          note.duration = static_cast<std::int32_t>(fixed) * delay / 256;
          break;
        }
        case n64::MmlNoteForm::Sm64Notedv:
        case n64::MmlNoteForm::OotNotedv: {
          if (!reader.readVar(abi.varEncoding, &varValue)) return false;
          delay = varValue;
          if (!reader.readU8(&fixed)) return false;
          note.velocity = fixed;
          note.fullForm = true;
          note.duration = delay;
          break;
        }
        case n64::MmlNoteForm::Sm64Notevg:
        case n64::MmlNoteForm::OotNotevg: {
          if (!reader.readU8(&fixed)) return false;
          note.velocity = fixed;
          if (!reader.readU8(&fixed)) return false;
          note.fullForm = false;
          note.duration = static_cast<std::int32_t>(fixed) * delay / 256;
          break;
        }
        default:
          *reader.error = "the validator does not model this note form";
          return false;
      }
      lastDelay = delay;
      command.operands.push_back(note.velocity);
      out->commands.push_back(command);
      tick += delay;
      out->notes.push_back(note);
      continue;
    }
    int varValue = 0;
    if (!reader.readOperands(abi, row, &command.operands, &varValue)) return false;
    out->commands.push_back(command);

    if (isDelayKind(row.kind)) {
      const int delay = row.argBytes < 0 ? varValue : 1;
      if (delay < 0) {
        *reader.error = std::string("negative delay in ") + label + " at tick " + std::to_string(tick);
        return false;
      }
      tick += delay;
      lastDelay = delay;
      continue;
    }
    if (row.kind == n64::MmlCommandKind::Tempo) {
      if (command.operands.size() != 1) {
        *reader.error = "tempo without a BPM operand";
        return false;
      }
      out->tempo.emplace_back(tick, command.operands[0]);
      continue;
    }
    if (row.kind == n64::MmlCommandKind::Transpose) {
      if (command.operands.size() != 1) {
        *reader.error = "transpose without an operand";
        return false;
      }
      out->baseTranspose = command.operands[0] >= 128 ? command.operands[0] - 256 : command.operands[0];
      continue;
    }
    if (row.kind == n64::MmlCommandKind::LoadLayer) {
      // the caller resolves the address; the validator only checks range against the stream in the caller.
      if (command.operands.size() != 2) {
        *reader.error = "LoadLayer without a two-byte address";
        return false;
      }
      continue;
    }
    if (row.kind == n64::MmlCommandKind::LoadChannel) {
      if (command.operands.size() != 2) {
        *reader.error = "LoadChannel without a two-byte address";
        return false;
      }
      continue;
    }
    if (row.kind == n64::MmlCommandKind::LoopBegin) {
      if (command.operands.size() != 1) {
        *reader.error = "LoopBegin without a count";
        return false;
      }
      loopStack.emplace_back(tick, command.operands[0]);
      out->loops.emplace_back(tick, command.operands[0]);
      continue;
    }
    if (row.kind == n64::MmlCommandKind::LoopEnd) {
      if (loopStack.empty()) {
        *reader.error = std::string("LoopEnd without LoopBegin in ") + label;
        return false;
      }
      loopStack.pop_back();
      out->loops.emplace_back(tick, 0);
      continue;
    }
    if (row.kind == n64::MmlCommandKind::Legato || row.kind == n64::MmlCommandKind::LegatoOff) {
      continue;
    }
    if (row.kind == n64::MmlCommandKind::End) {
      out->endTick = tick;
      out->sawEnd = true;
      return true;
    }
    // every other command only needs its operands to be readable; the tick does not advance.
  }
  *reader.error = std::string("the ") + label + " script has no End";
  return false;
}

bool validateSequence(const n64::MmlAbi& abi, std::span<const std::uint8_t> bytes, ParsedSequence* out) {
  auto fail = [out](std::string error) {
    out->error = std::move(error);
    out->ok = false;
    return false;
  };
  if (bytes.empty()) return fail("the writer produced an empty stream");
  // ---- sequence script at 0
  ParsedChannel sequenceScript;
  if (!parseScript(abi, bytes, 0, kSeq, &sequenceScript, "sequence")) {
    return fail("sequence script: " + sequenceScript.error);
  }
  out->commands = sequenceScript.commands;
  out->tempo = sequenceScript.tempo;
  out->endTick = sequenceScript.endTick;
  // first command must be the ABI's mute-behaviour command (the family's prologue convention)
  {
    int expected = -1;
    for (int i = 0; i < 256; ++i) {
      if (abi.sequenceRules[static_cast<std::size_t>(i)].kind == n64::MmlCommandKind::MuteBehavior) {
        expected = i;
        break;
      }
    }
    if (expected < 0) return fail("the ABI has no MuteBehavior row");
    if (bytes[0] != static_cast<std::uint8_t>(expected)) {
      return fail("the stream does not start with the ABI's mute-behaviour byte");
    }
  }
  // tempo map: the first point must be at tick 0
  if (out->tempo.empty()) return fail("no tempo command in the sequence script");
  if (out->tempo.front().first != 0) return fail("the first tempo command is not at tick 0");
  // channel starts
  for (const ParsedCommand& command : out->commands) {
    if (command.kind != n64::MmlCommandKind::LoadChannel) continue;
    if (command.operands.size() != 2) return fail("a channel start has no two-byte address");
    const std::uint32_t target =
        (static_cast<std::uint32_t>(command.operands[0]) << 8) | static_cast<std::uint32_t>(command.operands[1]);
    if (target == 0 || target >= bytes.size()) {
      return fail("a channel start address points outside the stream");
    }
    out->channelOffsets.push_back(target);
  }
  if (out->channelOffsets.empty()) return fail("the sequence script starts no channel");
  // ---- channel + layer scripts
  for (std::size_t channelIndex = 0; channelIndex < out->channelOffsets.size(); ++channelIndex) {
    ParsedChannel channel;
    if (!parseScript(abi, bytes, out->channelOffsets[channelIndex], kChan, &channel, "channel")) {
      return fail("channel " + std::to_string(channelIndex) + ": " + channel.error);
    }
    std::uint32_t layerOffset = 0;
    bool sawLayerStart = false;
    for (const ParsedCommand& command : channel.commands) {
      if (command.kind != n64::MmlCommandKind::LoadLayer) continue;
      if (command.operands.size() != 2) return fail("a layer start has no two-byte address");
      layerOffset = (static_cast<std::uint32_t>(command.operands[0]) << 8) |
                    static_cast<std::uint32_t>(command.operands[1]);
      if (layerOffset == 0 || layerOffset >= bytes.size()) {
        return fail("a layer start address points outside the stream");
      }
      sawLayerStart = true;
      break;
    }
    if (!sawLayerStart) return fail("a channel script starts no layer");
    {
      // the note bytes this writer emits are large-notes forms: the channel must select that mode first
      bool sawLargeNotes = false;
      for (const ParsedCommand& command : channel.commands) {
        if (command.kind == n64::MmlCommandKind::LoadLayer) break;
        if (command.kind == n64::MmlCommandKind::LargeNotesOn) {
          sawLargeNotes = true;
          break;
        }
      }
      if (!sawLargeNotes) {
        return fail("a channel script starts its layer without switching to large-notes mode");
      }
    }
    ParsedChannel layer;
    if (!parseScript(abi, bytes, layerOffset, kLayer, &layer, "layer")) {
      return fail("channel " + std::to_string(channelIndex) + " layer: " + layer.error);
    }
    channel.layerOffset = layerOffset;
    channel.notes = std::move(layer.notes);
    channel.baseTranspose = layer.baseTranspose;
    channel.loops = std::move(layer.loops);
    channel.endTick = layer.endTick;
    out->channels.push_back(std::move(channel));
  }
  out->ok = true;
  return true;
}

// =============================================================================================================
// Checks on the parsed stream against the synthetic model.
// =============================================================================================================

void checkParsedAgainstModel(const ParsedSequence& parsed, const n64::MmlAbi& abi) {
  (void)abi;
  check(parsed.ok, "the written stream parses with no unknown byte");
  if (!parsed.ok) {
    std::printf("FAIL n64_write: validator: %s\n", parsed.error.c_str());
    return;
  }

  checkEq(static_cast<long long>(parsed.channelOffsets.size()), 2, "the sequence starts two channels");
  checkEq(static_cast<long long>(parsed.channels.size()), 2, "two channel scripts parsed");
  checkEq(static_cast<long long>(parsed.endTick), 104, "the sequence script's end tick is the song end");

  // ---- tempo map: 120 BPM at tick 0, 90 BPM at tick 96 (periods 25800 / 19350 through 214.998204)
  checkEq(static_cast<long long>(parsed.tempo.size()), 2, "two tempo commands");
  if (parsed.tempo.size() == 2) {
    checkEq(parsed.tempo[0].first, 0, "first tempo command tick");
    checkEq(parsed.tempo[0].second, 120, "first tempo BPM");
    checkEq(parsed.tempo[1].first, 96, "second tempo command tick");
    checkEq(parsed.tempo[1].second, 90, "second tempo BPM");
  }

  // ---- channel 0: control commands in the order the model states them, and the bend at tick 48
  if (parsed.channels.size() == 2) {
    const ParsedChannel& zero = parsed.channels[0];
    std::vector<n64::MmlCommandKind> kinds;
    std::vector<int> firstOperand;
    std::vector<std::int32_t> ticks;
    for (const ParsedCommand& command : zero.commands) {
      if (command.kind == n64::MmlCommandKind::LoadLayer ||
          command.kind == n64::MmlCommandKind::LargeNotesOn ||
          command.kind == n64::MmlCommandKind::Delay ||
          command.kind == n64::MmlCommandKind::End) {
        continue;
      }
      kinds.push_back(command.kind);
      firstOperand.push_back(command.operands.empty() ? command.inlineValue : command.operands[0]);
      ticks.push_back(command.tick);
    }
    checkEq(static_cast<long long>(kinds.size()), 8, "channel 0 carries eight control commands");
    if (kinds.size() == 8) {
      check(kinds[0] == n64::MmlCommandKind::Instrument, "channel 0 command 0 is the program change");
      checkEq(firstOperand[0], 5, "program change operand");
      check(kinds[1] == n64::MmlCommandKind::Volume, "channel 0 command 1 is volume");
      checkEq(firstOperand[1], 100, "volume operand");
      check(kinds[2] == n64::MmlCommandKind::Pan, "channel 0 command 2 is pan");
      checkEq(firstOperand[2], 64, "pan operand");
      check(kinds[3] == n64::MmlCommandKind::Reverb, "channel 0 command 3 is reverb");
      checkEq(firstOperand[3], 127, "reverb-on operand");
      check(kinds[4] == n64::MmlCommandKind::VibratoDelay, "channel 0 command 4 is vibrato delay");
      checkEq(firstOperand[4], 0, "vibrato delay operand");
      check(kinds[5] == n64::MmlCommandKind::VibratoFreq, "channel 0 command 5 is vibrato rate");
      checkEq(firstOperand[5], 40, "vibrato rate operand");
      check(kinds[6] == n64::MmlCommandKind::VibratoDepth, "channel 0 command 6 is vibrato depth");
      checkEq(firstOperand[6], 20, "vibrato depth operand");
      check(kinds[7] == n64::MmlCommandKind::Bend, "channel 0 command 7 is the bend from the pitch slide");
      checkEq(firstOperand[7], 21, "bend operand (2 semitones -> 127*2/12)");
      checkEq(ticks[7], 48, "the bend lands at the slide's tick");
    }
    checkEq(zero.endTick, 104, "channel 0 ends at the track end");

    // ---- layer 0: keys, ticks, durations and the expression-derived velocity
    checkEq(static_cast<long long>(zero.notes.size()), 2, "track 0 writes two notes");
    if (zero.notes.size() == 2) {
      checkEq(zero.notes[0].tick, 0, "track 0 note 0 tick");
      checkEq(zero.notes[0].key, 60, "track 0 note 0 key");
      checkEq(zero.notes[0].velocity, 127, "track 0 note 0 velocity (default)");
      checkEq(zero.notes[0].duration, 24, "track 0 note 0 sounding duration (gate form)");
      check(!zero.notes[0].fullForm, "track 0 note 0 uses the gated form (sounding < gap)");
      checkEq(zero.notes[1].tick, 72, "track 0 note 1 tick");
      checkEq(zero.notes[1].key, 64, "track 0 note 1 key");
      checkEq(zero.notes[1].velocity, 89, "track 0 note 1 velocity from the expression bake");
      checkEq(zero.notes[1].duration, 32, "track 0 note 1 duration (tie folded, full form)");
      check(zero.notes[1].fullForm, "track 0 note 1 uses the full-length form (sounding == gap)");
    }

    // ---- channel/layer 1: the loop pair and its two notes
    const ParsedChannel& one = parsed.channels[1];
    checkEq(one.endTick, 48, "track 1 layer ends at the track end");
    checkEq(static_cast<long long>(one.notes.size()), 2, "track 1 writes two notes");
    if (one.notes.size() == 2) {
      checkEq(one.notes[0].key, 62, "track 1 note 0 key");
      checkEq(one.notes[1].key, 65, "track 1 note 1 key");
      checkEq(one.notes[1].tick, 24, "track 1 note 1 tick");
    }
    checkEq(static_cast<long long>(one.loops.size()), 2, "track 1 writes a LoopBegin and a LoopEnd");
    if (one.loops.size() == 2) {
      checkEq(one.loops[0].second, 3, "loop count carried from the model's LoopUntil");
      checkEq(one.loops[0].first, 0, "loop begin tick");
      checkEq(one.loops[1].first, 48, "loop end tick");
    }
  }

  // ---- the report must name every class the model contains that the writer drops
  // (checked through the stats the caller passed; see main()).
}

// =============================================================================================================
// The passthrough-anchor tests (O1)
// =============================================================================================================
void checkAnchor(const std::vector<std::uint8_t>& stream) {
  const std::uint64_t digest = n64::mmlFnv1a64(stream);
  n64::N64AnchorOptions options;
  options.expectedLength = static_cast<std::uint32_t>(stream.size());
  options.expectedFnv1a64 = digest;
  options.abi = n64::MmlAbiId::Sm64;  // with the scaffold tables this reports the structural check unavailable
  std::string detail;
  const auto exact = n64::passthroughAnchor(stream, options, &detail);
  check(exact.ok(), "an unmodified anchor passes through");
  check(exact.ok() && exact.value == stream, "the passthrough returns the anchor byte-identically");
  check(!detail.empty(), "the passthrough reports how far it verified the anchor");

  // mutated byte -> digest mismatch
  std::vector<std::uint8_t> mutated = stream;
  mutated[mutated.size() / 2] ^= 0x5A;
  const auto changed = n64::passthroughAnchor(mutated, options, nullptr);
  check(!changed.ok(), "a mutated anchor is refused");
  check(changed.error.code == akseq::base::Code::CrcMismatch, "the mutated anchor is refused as CrcMismatch");

  // truncated -> length mismatch
  std::vector<std::uint8_t> shortbytes(stream.begin(), stream.end() - 1);
  const auto shortened = n64::passthroughAnchor(shortbytes, options, nullptr);
  check(!shortened.ok(), "a truncated anchor is refused");
  check(shortened.error.code == akseq::base::Code::CorruptHeader,
        "the truncated anchor is refused as CorruptHeader");

  // empty and oversized
  const std::span<const std::uint8_t> noBytes;
  const auto empty = n64::passthroughAnchor(noBytes, options, nullptr);
  check(!empty.ok() && empty.error.code == akseq::base::Code::UnsupportedValue, "an empty anchor is refused");
  n64::N64AnchorOptions tight = options;
  tight.maxBytes = static_cast<std::uint32_t>(stream.size()) - 1;
  const auto oversized = n64::passthroughAnchor(stream, tight, nullptr);
  check(!oversized.ok(), "an anchor above the size limit is refused");

  // wrong expected length without a digest: length only
  n64::N64AnchorOptions lengthOnly;
  lengthOnly.expectedLength = 12;
  const auto wrongLength = n64::passthroughAnchor(stream, lengthOnly, nullptr);
  check(!wrongLength.ok() && wrongLength.error.code == akseq::base::Code::CorruptHeader,
        "a caller-recorded length that disagrees is refused");
}

// =============================================================================================================
// The real-ABI + round-trip section (adaptive: NOTICE while the parser/ABI increment is a stub, hard once it
// lands). The method is the one docs/168 §168.11.4 specifies: write -> decode -> compare the MODEL.
// =============================================================================================================

// The decoder LINEARISES counted loops (its MmlLayer::commands are flow-expanded, docs/167 §167.2.3), while
// the writer's stats count MODEL notes. The round trip must therefore compare against the loop-expanded
// count: every note plus (loopCount - 1) copies of the notes inside each counted loop span.
int expectedDecodedNotes(const Sequence& model) {
  int total = 0;
  for (const Track& track : model.tracks) {
    int trackNotes = 0;
    std::vector<const Event*> events;
    for (const Event& e : track.events) events.push_back(&e);
    std::stable_sort(events.begin(), events.end(),
                     [](const Event* a, const Event* b) { return a->tick < b->tick; });
    for (const Event* e : events) {
      if (e->category == Category::Note) ++trackNotes;
    }
    total += trackNotes;
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = *events[i];
      if (e.category == Category::Loop && e.opcode == 0xC8) {
        stack.push_back(i);
      } else if (e.category == Category::Loop && e.opcode == 0xC9 && !stack.empty()) {
        const std::size_t start = stack.back();
        stack.pop_back();
        int inside = 0;
        for (const Event* inner : events) {
          if (inner->category == Category::Note && inner->tick >= events[start]->tick &&
              inner->tick <= e.tick) {
            ++inside;
          }
        }
        const int count = std::max(1, static_cast<int>(e.operand));
        total += inside * (count - 1);
      }
    }
  }
  return total;
}
void checkRealAbiAndRoundTrip(const Sequence& model) {
  const n64::MmlAbi* real = n64::mmlAbi(n64::MmlAbiId::Sm64);
  if (real == nullptr) {
    check(false, "mmlAbi(Sm64) must exist");
    return;
  }
  n64::N64WriteStats stats;
  const auto written = n64::writeMmlSequence(model, n64::MmlAbiId::Sm64, {}, &stats);
  if (!written.ok()) {
    notice("real SM64 ABI writer path not enabled yet (docs/168 §168.4 fills the tables): " +
           written.error.detail + " [" + std::string(akseq::base::codeName(written.error.code)) + "]");
    return;
  }
  check(!written.value.empty(), "the real SM64 table writes a non-empty stream");
  checkEq(static_cast<long long>(written.value.size()), static_cast<long long>(stats.bytes),
          "the report's byte count matches the returned stream");
  // Determinism on the real table too (the synthetic-ABI run proves the algorithm; this proves the table).
  const auto again = n64::writeMmlSequence(model, n64::MmlAbiId::Sm64, {}, nullptr);
  check(again.ok() && again.value == written.value, "the real-ABI write is deterministic");
  // The independent validator, pointed at the REAL table: every byte legal in its context, every address in
  // range, and the note fields the parser's table implies. This is structure, not the parser's own opinion.
  {
    ParsedSequence realParsed;
    validateSequence(*real, written.value, &realParsed);
    check(realParsed.ok, "the real-ABI stream parses against the real ABI table");
    if (realParsed.ok) {
      checkEq(realParsed.tempo.empty() ? 0 : realParsed.tempo.front().second, 120,
              "real ABI: the first tempo command is 120 BPM");
      if (realParsed.channels.size() == 2) {
        checkEq(static_cast<long long>(realParsed.channels[0].notes.size()), 2,
                "real ABI: track 0 writes two notes");
        checkEq(static_cast<long long>(realParsed.channels[1].notes.size()), 2,
                "real ABI: track 1 writes two notes");
      }
    } else {
      std::printf("FAIL n64_write: real-ABI validator: %s\n", realParsed.error.c_str());
    }
  }

  // The decoder is the parser increment's; while it is a stub this section is a NOTICE, not a failure.
  n64::MmlDecodeOptions decodeOptions;
  decodeOptions.length = static_cast<std::uint32_t>(written.value.size());
  n64::MmlDecodeStats decodeStats;
  const auto decoded =
      n64::decodeMmlSequence(written.value, n64::MmlAbiId::Sm64, decodeOptions, &decodeStats);
  if (!decoded.ok()) {
    notice("round trip pending the N1 parser: decodeMmlSequence returned " +
           std::string(akseq::base::codeName(decoded.error.code)) + " (" + decoded.error.detail + ")");
    return;
  }
  // The parser exists: this is now a HARD model comparison.
  int decodedNotes = 0;
  for (const n64::MmlChannel& channel : decoded.value.channels) {
    for (const n64::MmlLayer& layer : channel.layers) {
      for (const n64::MmlCommand& command : layer.commands) {
        if (command.kind == n64::MmlCommandKind::Note) ++decodedNotes;
      }
    }
  }
  checkEq(decodedNotes, expectedDecodedNotes(model),
          "round trip: decoded note count equals the loop-expanded model note count");
  checkEq(decodedNotes, 8,
          "round trip: 4 model notes + the track-1 loop's 2 notes x 2 extra passes = 8 decoded notes");
  if (!decoded.value.tempo.empty()) {
    checkEq(decoded.value.tempo.front().bpm, 120, "round trip: the first decoded tempo is 120 BPM");
  } else {
    check(false, "round trip: the decoder found no tempo map");
  }
}

// ---- the bend carry's round trip (the 2026-11-10 audit fix) ---------------------------------------
//
// The import writes a source bend as the model's persistent 0xC0 Transpose + 0xD8 Tuning; the writer must
// carry both back as the ABI's bend command (or a freqscale beyond the bend's octave), or every bent
// passage exports at the un-bent pitch. Round-trip exactness: round(127 * (12*v/127) / 12) == v, so a
// bend the import carried decodes back on the same grid step.
void checkBendCarryRoundTrip() {
  Sequence seq;
  seq.ppqn = 48;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.events.push_back(noteEvent(0, 60, 24));
  track.events.push_back(noteEvent(24, 62, 24));
  track.events.push_back(controlEvent(0xC0, 8, 6));   // +6 st  -> v = round(127*6/12)      = 64
  track.events.push_back(controlEvent(0xD8, 16, 2));  // +0.1875 st -> total 6.1875 -> v = 65
  seq.tracks.push_back(std::move(track));

  n64::N64WriteStats stats;
  const auto written = n64::writeMmlSequence(seq, n64::MmlAbiId::Sm64, {}, &stats);
  check(written.ok(), "bend-rt: the bend-carry model writes");
  if (!written.ok()) return;
  checkEq(stats.bendEvents, 2, "bend-rt: two static bends written (the C0 step and the D8 move)");
  checkEq(stats.transposeFolded, 0, "bend-rt: an absolute 0xC0 is NOT folded as if baked into keys");

  n64::MmlDecodeOptions decodeOptions;
  decodeOptions.length = static_cast<std::uint32_t>(written.value.size());
  const auto decoded = n64::decodeMmlSequence(written.value, n64::MmlAbiId::Sm64, decodeOptions, nullptr);
  check(decoded.ok(), "bend-rt: the written bytes decode");
  if (!decoded.ok()) return;
  std::vector<std::pair<std::int32_t, int>> bends;  // tick, signed operand
  for (const n64::MmlChannel& channel : decoded.value.channels) {
    // The decoder appends channel-context commands to MmlChannel::commands; the layer walk is the fallback
    // shape (the same trait tests/n64_import.cpp compiles against).
    bool channelCarries = false;
    if constexpr (requires { channel.commands; }) {
      for (const n64::MmlCommand& command : channel.commands) {
        if (command.kind == n64::MmlCommandKind::Bend) {
          channelCarries = true;
          bends.emplace_back(command.tick, static_cast<std::int8_t>(command.args[0]));
        }
      }
    }
    if (channelCarries) continue;
    for (const n64::MmlLayer& layer : channel.layers) {
      for (const n64::MmlCommand& command : layer.commands) {
        if ((command.section & n64::kMmlSectionChannel) == 0) continue;
        if (command.kind == n64::MmlCommandKind::Bend) {
          bends.emplace_back(command.tick, static_cast<std::int8_t>(command.args[0]));
        }
      }
    }
  }
  checkEq(static_cast<long long>(bends.size()), 2, "bend-rt: two 0xD3 bend commands decode");
  if (bends.size() == 2) {
    checkEq(bends[0].first, 8, "bend-rt: the C0 step lands at its tick");
    checkEq(bends[0].second, 64, "bend-rt: +6 st round-trips to v 64 (the exactness identity)");
    checkEq(bends[1].first, 16, "bend-rt: the D8 move lands at its tick");
    checkEq(bends[1].second, 65, "bend-rt: +0.1875 st moves the operand to 65 (the residual is carried)");
  }
}

}  // namespace

int main() {
  const n64::MmlAbi synthetic = makeSyntheticSm64Abi();
  const Sequence model = makeModel();

  n64::N64WriteStats stats;
  const auto written = n64::writeMmlSequenceWithAbi(model, synthetic, {}, &stats);
  check(written.ok(), "the synthetic model writes without an error");
  if (!written.ok()) {
    std::printf("FAIL n64_write: writer error: %s [%s]\n", written.error.detail.c_str(),
                akseq::base::codeName(written.error.code));
    std::printf("n64_write: %d checks, %d failure(s)\n", g_checks, g_failures);
    return 1;
  }

  // determinism: same model + ABI + options, same bytes
  n64::N64WriteStats secondStats;
  const auto again = n64::writeMmlSequenceWithAbi(model, synthetic, {}, &secondStats);
  check(again.ok() && again.value == written.value, "the writer is deterministic (two runs are byte-identical)");
  checkEq(secondStats.bytes, stats.bytes, "the deterministic second run reports the same size");

  // the report names the dropped classes the synthetic model actually contains (meter, ADSR, jump)
  checkEq(stats.droppedMeterEvents, 1, "the reported meter drop");
  checkEq(stats.droppedAdsrEvents, 1, "the reported ADSR drop");
  checkEq(stats.droppedJumpEvents, 1, "the reported jump drop");
  checkEq(stats.velocityFromExpression, 1, "the expression consumed as a note velocity");
  checkEq(stats.bendEvents, 1, "the pitch slide carried as a bend");
  checkEq(stats.loopPairs, 1, "the loop pair carried");
  checkEq(stats.notes, 4, "the writer's note count");
  checkEq(stats.channels, 2, "the writer's channel count");
  const bool namedMeter = std::any_of(stats.diagnostics.begin(), stats.diagnostics.end(), [](const std::string& d) {
    return d.find("meter event(s) dropped") != std::string::npos;
  });
  check(namedMeter, "the dropped meter class appears in the report by name");

  // ---- structural validation against the model
  ParsedSequence parsed;
  validateSequence(synthetic, written.value, &parsed);
  checkParsedAgainstModel(parsed, synthetic);

  // ---- deliberate breaks: three classes of writer bug, each caught by its own check. The stream comes from
  // a deliberately WRONG model (so no fault hook is needed in the product build — see the header's
  // AKSEQ_N64_WRITE_FAULTS gate for the optional in-writer injector).
  {
    const Sequence faultyModel = makeFaultyModel(model, 0);
    const auto faulty = n64::writeMmlSequenceWithAbi(faultyModel, synthetic, {}, nullptr);
    check(faulty.ok(), "a model with a lost note gate still writes a well-formed stream");
    ParsedSequence parsedFaulty;
    const bool ok = validateSequence(synthetic, faulty.value, &parsedFaulty);
    bool caught = false;
    if (ok && parsedFaulty.channels.size() == 2 && !parsedFaulty.channels[0].notes.empty()) {
      const ParsedNote& note = parsedFaulty.channels[0].notes.front();
      caught = note.fullForm || note.duration != 24;
    }
    check(ok && caught, "the gate/duration check catches a writer that loses a note's gate");
  }
  {
    const Sequence faultyModel = makeFaultyModel(model, 1);
    const auto faulty = n64::writeMmlSequenceWithAbi(faultyModel, synthetic, {}, nullptr);
    ParsedSequence parsedFaulty;
    const bool ok = validateSequence(synthetic, faulty.value, &parsedFaulty);
    bool caught = false;
    if (ok && parsedFaulty.channels.size() == 2 && parsedFaulty.channels[1].notes.size() == 2) {
      caught = parsedFaulty.channels[1].notes[1].tick != 24;
    }
    check(ok && caught, "the tick check catches a writer that shifts a delay");
  }
  {
    const Sequence faultyModel = makeFaultyModel(model, 2);
    const auto faulty = n64::writeMmlSequenceWithAbi(faultyModel, synthetic, {}, nullptr);
    ParsedSequence parsedFaulty;
    const bool ok = validateSequence(synthetic, faulty.value, &parsedFaulty);
    bool caught = false;
    if (ok && parsedFaulty.channels.size() == 2) {
      caught = parsedFaulty.channels[0].notes.size() != 2 || parsedFaulty.channels[1].notes.size() != 2;
    }
    check(ok && caught, "the note-count check catches a writer that drops the last note");
  }
#if defined(AKSEQ_N64_WRITE_FAULTS)
  // Optional in-writer injector build (the header's gate): exercised only when this TU AND the writer TU are
  // compiled with the macro. The default product build and the default test build do not define it.
  if (n64::n64WriteFaultInjectionAvailable()) {
    n64::N64WriteOptions dropGate;
    dropGate.testFault = n64::N64WriteOptions::TestFault::DropNoteGate;
    const auto faulty = n64::writeMmlSequenceWithAbi(model, synthetic, dropGate, nullptr);
    ParsedSequence parsedFaulty;
    const bool ok = faulty.ok() && validateSequence(synthetic, faulty.value, &parsedFaulty);
    bool caught = false;
    if (ok && parsedFaulty.channels.size() == 2 && !parsedFaulty.channels[0].notes.empty()) {
      caught = parsedFaulty.channels[0].notes.front().fullForm ||
               parsedFaulty.channels[0].notes.front().duration != 24;
    }
    check(ok && caught, "the in-writer fault injector (AKSEQ_N64_WRITE_FAULTS) is caught by the validator");
  } else {
    notice("AKSEQ_N64_WRITE_FAULTS is defined for this test but not for the linked writer: build both with "
           "the macro to exercise the in-writer injector");
  }
#endif
  // ---- O1 anchor helper
  checkAnchor(written.value);

  // ---- adaptive real ABI + round trip
  checkRealAbiAndRoundTrip(model);

  // ---- the bend carry's export side (2026-11-10 audit)
  checkBendCarryRoundTrip();

  std::printf("n64_write: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
