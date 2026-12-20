// Akao Sequencer — Nintendo 64 MML sequence-only import (MmlSequence -> canonical AKAO model).
//
// WHAT THIS IS. The mapping half of docs/167 §167.2.7 and docs/168 §168.4 N1: the neutral, flow-expanded
// `MmlSequence` from `mml_seq.h` becomes the canonical `codec::akao::Sequence`, with every fact the model
// cannot carry counted in `N64ImportStats` and NAMED in a deterministic English report line. The header
// (`n64_import.h`) states the full mapping table, the gap classification and the report contract; this file
// implements it. There is NO BANK here: `result.bank` stays empty and `hasBank == false` (docs/168 N1: "no
// bank, no sound, no UI").
//
// THE REPORT'S ORDER IS A CONTRACT, NOT AN ACCIDENT. `tests/n64_import.cpp` pins the ordered set for its
// fixture, so the order below is the order the test expects (and the reason a deleted line is caught, not
// just a changed one):
//
//   source -> decode: (the parser's own diagnostics, walk order) -> bank: EMPTY -> tracks -> tempo ->
//   control flow -> velocity -> effects carried -> reverb -> priority -> pitch offset -> vibrato ->
//   envelope -> portamento -> per-note pan -> random -> engine IO -> filters -> self-modifying -> volume fade
//   -> transpose -> program -> loop -> suppressed -> short gates -> not carried (sorted class list)
//
// THE TWO TIMELINES. Time is already absolute master ticks in the neutral form (`MmlCommand::tick`), so no
// delay is reconstructed here - the tick grid is 48 ticks/quarter on both sides (`codec::akao::kPpqn`,
// docs/166 §4.3 / docs/165 §4.3), and a tempo point is the FF7 `0xE8` period `round(BPM * 214.998204)`
// (`akao_effect_map.h:108`, mirrored by `nds_import.cpp:460-462`).
//
// This module is a pure function of its value: no file I/O, no UI, no globals (docs/83 §2).

#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/banjo.h"
#include "akseq/codec/n64/banjo_tooie.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/dk64.h"
#include "akseq/codec/n64/goldeneye.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;
using codec::akao::VoiceKind;

// The FF7 driver's tempo divisor (docs/77 §2 / `akao_effect_map.h:108`): period = BPM * 214.998204.
constexpr double kFf7TempoDivisor = 214.998204;
// Full-wet reverb depth on the Player's scale (`chip/psx_reverb.h`, `kPsxReverbDepthFullWet`).
constexpr int kPsxReverbDepthFullWet = 10240;

int clampInt(int value, int lo, int hi) { return std::clamp(value, lo, hi); }

// A signed 8-bit operand decoded from a raw argument byte (the ABI's own `s8` operands: tempochg-style
// relative values, change-volume deltas).
int signedByte(std::uint8_t value) noexcept { return value < 0x80 ? static_cast<int>(value)
                                                                 : static_cast<int>(value) - 0x100; }

// A raw argument byte by index; a command that carries fewer arguments reads as 0 (a malformed decode is the
// decoder's business, not a crash here - it is counted as an unmapped command by the caller).
int argAt(const MmlCommand& command, std::size_t index) noexcept {
  return index < command.argCount && index < command.args.size()
             ? static_cast<int>(command.args[index])
             : 0;
}

Event makeControl(int tick, std::uint8_t opcode, Category category, const char* mnemonic,
                  std::initializer_list<int> operands) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t index = 0;
  std::int32_t value = 0;
  for (const int operand : operands) {
    if (index < event.raw.size()) {
      event.raw[index] = static_cast<std::uint8_t>(operand & 0xFF);
      value |= static_cast<std::int32_t>(operand & 0xFF) << (8 * static_cast<int>(index));
    }
    ++index;
  }
  event.operand = value;
  event.signedOperand = (value & 0x80) != 0 ? value - 0x100 : value;
  return event;
}

// ---- the pitch-bend carry (the G5/P5 fix, 2026-11-10 audit round) ---------------------------------
//
// The source's pitch offset is ONE channel register: `channel->freqScale` (OoT/MM decomp seqplayer.c:1391
// writes v/32768, :1398 the one-octave bend table, :1405 the two-semitone bendfine table; SM64 is the same
// register through chan_freqscale/chan_pitchbend). The register multiplies EVERY note on the channel until
// the next command replaces it, so it is persistent state, not a per-note gesture. Layer `bendfine` (0xCE)
// is the same one scope down (`layer->bend`, applied at note time, seqplayer.c:840/:1033) and composes
// multiplicatively with the channel register - additively in semitones.
//
// The model carries it as the Player's two PERSISTENT absolute pitch registers, 0xC0 Transpose (whole
// semitones) + 0xD8 Tuning (absolute residual on its 9.375-cent grid). 0xA4 slides are the wrong carrier:
// the Player clears a slide at every note-on, which would drop state the engine keeps; the two registers
// survive note-ons by their own law, so a carried bend retunes sounding voices and every note after it,
// exactly like the engine. Each scope is recorded as an absolute-replace timeline and the two are merged
// per track at emit time, so a later channel bend keeps the layer's contribution (and vice versa).
struct BendPoint {
  int tick = 0;
  double targetSt = 0.0;  // the register's absolute offset in semitones from this tick on
};

// ONE PORTAMENTO GLIDE (layer scope): from `tick`, the note sounds at its written pitch + `deltaSemitones`
// (the portamentoTargetNote) and ramps back to the written pitch over `lengthTicks` - the engine's
// "glide INTO the note" for modes 1/3/5 and the reverse reading of the same registers for 2/4. Carried
// through the same 0xC0+A4 pair as the bends: 0xC0 {written+delta} jumps the register to the target, then
// one 0xA4 {length, -delta} ramps it home. The engine's ramp shape is the one-octave bend table's convex
// curve; the Player's A4 is linear - a named shape approximation with exact endpoints.
struct GlideSpan {
  int tick = 0;
  int lengthTicks = 0;
  int deltaSemitones = 0;
};

// The source law per command spelling. The decomp tables are `2^(v/127)` (one octave over +-127, entries
// 0..1 duplicate the 0.5 endpoint) and `2^(v/762)` (two semitones over +-127) within f32; freqscale is the
// direct u16/32768 multiplier (big-endian, mml_seq.cpp's operand16).
[[nodiscard]] double bendTargetSemitones(MmlCommandKind kind, const MmlCommand& command) {
  switch (kind) {
    case MmlCommandKind::Bend: {
      const int v = signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
      return 12.0 * static_cast<double>(v) / 127.0;
    }
    case MmlCommandKind::BendFine: {
      const int v = signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
      return 12.0 * static_cast<double>(v) / 762.0;
    }
    case MmlCommandKind::FreqScale: {
      const int raw16 = (argAt(command, 0) << 8) | argAt(command, 1);
      if (raw16 <= 0) return -48.0;  // a zero multiplier silences the voice; the registers' floor, counted
      return 12.0 * std::log2(static_cast<double>(raw16) / 32768.0);
    }
    default:
      return 0.0;
  }
}

// Merge the channel and layer bend timelines for one track and write the model's registers when the merged
// target moves: 0xC0 Transpose for the whole semitones, 0xD8 Tuning for the residual. The layer-scope
// portamento glides ride the same registers: at a glide's tick the written value is the bend state PLUS the
// glide delta (then one 0xA4 ramps it home over the glide length), and at the glide's end the bend state
// alone returns. A channel bend whose register write lands inside a glide window ends the glide early (the
// absolute bend wins; the ramp would otherwise fight it) - counted, never silent.
void applyBendCarry(std::vector<Event>& events, const std::vector<BendPoint>& channelBends,
                    const std::vector<BendPoint>& layerBends, const std::vector<GlideSpan>& glides,
                    N64ImportStats& stats) {
  if (channelBends.empty() && layerBends.empty() && glides.empty()) return;
  std::vector<int> ticks;
  ticks.reserve(channelBends.size() + layerBends.size() + glides.size());
  for (const BendPoint& point : channelBends) ticks.push_back(point.tick);
  for (const BendPoint& point : layerBends) ticks.push_back(point.tick);
  for (const GlideSpan& glide : glides) {
    ticks.push_back(glide.tick);
    ticks.push_back(glide.tick + glide.lengthTicks);  // the glide's restore point
  }
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
  const auto valueAt = [](const std::vector<BendPoint>& points, int tick) {
    double value = 0.0;
    for (const BendPoint& point : points) {
      if (point.tick <= tick) value = point.targetSt;
    }
    return value;
  };
  const auto glideAt = [&glides](int tick) -> const GlideSpan* {
    for (const GlideSpan& glide : glides) {
      if (glide.tick == tick) return &glide;
    }
    return nullptr;
  };
  const auto bendPointAt = [&channelBends, &layerBends](int tick) {
    for (const BendPoint& point : channelBends) {
      if (point.tick == tick) return true;
    }
    for (const BendPoint& point : layerBends) {
      if (point.tick == tick) return true;
    }
    return false;
  };
  int whole = 0;
  int raw = 0;
  for (const int tick : ticks) {
    const GlideSpan* started = glideAt(tick);
    // A glide END needs no explicit restore: its offset leaves the sum at this tick, so the value-change
    // rule below re-writes the written pitch exactly once - and if the ramp already landed there, nothing.
    int offset = 0;
    for (const GlideSpan& glide : glides) {
      if (glide.tick <= tick && tick < glide.tick + glide.lengthTicks) offset += glide.deltaSemitones;
    }
    const double total = valueAt(channelBends, tick) + valueAt(layerBends, tick) +
                         static_cast<double>(offset);
    const long long wantedWhole = std::lround(total);
    const int nextWhole = clampInt(static_cast<int>(wantedWhole), -127, 127);
    if (wantedWhole != nextWhole) ++stats.bendClampEvents;
    const double residual = total - static_cast<double>(nextWhole);
    const long long wantedRaw = std::lround(residual * 128.0 / 12.0);
    const int nextRaw = clampInt(static_cast<int>(wantedRaw), -128, 127);
    if (wantedRaw != nextRaw) ++stats.bendClampEvents;
    if (nextWhole != whole) {
      events.push_back(makeControl(tick, 0xC0, Category::Control, "Transpose", {nextWhole & 0xFF}));
      whole = nextWhole;
      ++stats.bendCarryEvents;
    }
    if (nextRaw != raw) {
      events.push_back(makeControl(tick, 0xD8, Category::Control, "Tuning", {nextRaw & 0xFF}));
      raw = nextRaw;
      ++stats.bendCarryEvents;
    }
    if (started != nullptr && started->deltaSemitones != 0 && started->lengthTicks > 0) {
      // A bend COMMAND at the glide's own tick would fight the ramp's absolute step cues (the engine
      // orders them by script position; a merged carry cannot) - the bend wins, the glide is named.
      // The glide's own 0xC0 above is not a bend command and does not count.
      if (bendPointAt(tick)) {
        ++stats.portamentoCutShort;
      } else {
        events.push_back(makeControl(tick, 0xA4, Category::Control, "PitchSlide",
                                     {static_cast<int>(started->lengthTicks & 0xFF),
                                      static_cast<int>(-started->deltaSemitones & 0xFF)}));
        ++stats.portamentoGlides;
      }
    }
  }
}

// ---- the model's note-length ladder --------------------------------------------------------------
//
// An AKAO note byte carries its pitch class and one of eleven durations together (`deltaTimeTable()`,
// VGMTrans DELTA_TIME_TABLE); a longer sounding span is the note plus chain of Ties. That is the same fold
// the NDS import uses for a DS gate (docs/121 §4.4), and it is what keeps `duration` exact to at most 2 ticks
// short at the ladder's own resolution.
int ladderValue(int index) {
  const std::span<const std::uint16_t> table = codec::akao::deltaTimeTable();
  if (index < 0 || index >= static_cast<int>(table.size())) return 0;
  return static_cast<int>(table[static_cast<std::size_t>(index)]);
}

int ladderIndexFor(int span) {
  const std::span<const std::uint16_t> table = codec::akao::deltaTimeTable();
  int best = -1;
  int bestValue = 0;
  for (int i = 0; i < static_cast<int>(table.size()); ++i) {
    const int value = static_cast<int>(table[static_cast<std::size_t>(i)]);
    if (value <= span && value > bestValue) {
      best = i;
      bestValue = value;
    }
  }
  return best;
}

struct GatePlan {
  int noteIndex = 0;
  int noteTicks = 0;
  std::vector<int> tieIndexes;
  bool shortFall = false;
};

GatePlan planGate(int gateTicks) {
  GatePlan plan;
  const int clamped = std::max(1, gateTicks);
  plan.noteIndex = ladderIndexFor(clamped);
  if (plan.noteIndex < 0) {
    // Shorter than the shortest entry: the note byte takes the shortest duration the table's own order puts
    // last (the NDS import's choice) and the overshoot is counted by the caller.
    plan.noteIndex = static_cast<int>(codec::akao::deltaTimeTable().size()) - 1;
    plan.noteTicks = ladderValue(plan.noteIndex);
    plan.shortFall = true;
    return plan;
  }
  plan.noteTicks = ladderValue(plan.noteIndex);
  int residual = clamped - plan.noteTicks;
  while (residual >= 3) {
    const int index = ladderIndexFor(residual);
    if (index < 0) break;
    plan.tieIndexes.push_back(index);
    residual -= ladderValue(index);
  }
  plan.shortFall = residual != 0;
  return plan;
}

// THE VELOCITY BAKE (P1/G1). The canonical model has no per-note velocity, so a note velocity becomes the
// track's Expression at that tick: `round(127 * (velocity/127)^2)`, the docs/166 §4.6 squared amplitude law
// (the same law the NDS import bakes, docs/121 §4.6). Emitted only when the value CHANGES - the model's
// Expression is state, and repeating an identical value would add tens of thousands of events for nothing.
int bakedExpression(int velocity) {
  const double normalised = static_cast<double>(clampInt(velocity, 0, 127)) / 127.0;
  return clampInt(static_cast<int>(std::lround(127.0 * normalised * normalised)), 0, 127);
}

int tempoPeriod(int bpm) {
  return clampInt(static_cast<int>(std::lround(static_cast<double>(std::max(1, bpm)) * kFf7TempoDivisor)),
                  1, 0xFFFF);
}

int reverbDepthOperand(int send) {
  return static_cast<int>(std::lround(static_cast<double>(clampInt(send, 0, 127)) / 127.0 *
                                      static_cast<double>(kPsxReverbDepthFullWet)));
}

// ---- the source's identity text ------------------------------------------------------------------
//
// `MmlAbi::name` is the persisted stable id ("sm64"/"oot"/"mm"). A hand-built MmlAbi (the tests) may leave it
// empty, so the id is the fallback; neither is ever invented.
const char* abiIdName(MmlAbiId id) noexcept {
  switch (id) {
    case MmlAbiId::Sm64: return "sm64";
    case MmlAbiId::Oot: return "oot";
    case MmlAbiId::Mm: return "mm";
    case MmlAbiId::Conker: return "conker";
    case MmlAbiId::GoldenEye: return "goldeneye";
    case MmlAbiId::BanjoKazooie: return "banjo-kazooie";
    case MmlAbiId::Dk64: return "dk64";
    case MmlAbiId::BanjoTooie: return "banjo-tooie";
    case MmlAbiId::Unknown: break;
  }
  return "unknown";
}

std::string abiLabel(const MmlAbi& abi) {
  std::string name(abi.name);
  if (name.empty()) name = abiIdName(abi.id);
  return name;
}

// ---- where channel/sequence-context commands live ------------------------------------------------
//
// The committed `mml_seq.h` carries channel commands nowhere (MmlChannel has only the priority/program/
// soundfont summaries); the parser increment appends `commands` to `MmlChannel` and `MmlSequence`. This trait
// makes the mapper accept EITHER header state - no build flag, no edit when the field lands - and the
// fallback additionally scans the layer lists by `MmlCommand::section`. Both paths are merged and deduped, so
// a command present through both gives the model exactly one event (see the header's CHANNEL-SCOPE section).
template <class T, class = void>
struct HasCommandsField : std::false_type {};

template <class T>
struct HasCommandsField<T, std::void_t<decltype(std::declval<const T&>().commands)>> : std::true_type {};

template <class Owner>
void appendOwnerCommands(const Owner& owner, std::vector<MmlCommand>& out) {
  if constexpr (HasCommandsField<Owner>::value) {
    out.insert(out.end(), owner.commands.begin(), owner.commands.end());
  } else {
    (void)owner;
    (void)out;
  }
}

template <class Owner>
std::size_t ownedCommandCount(const Owner& owner) {
  if constexpr (HasCommandsField<Owner>::value) {
    return owner.commands.size();
  } else {
    (void)owner;
    return 0;
  }
}

// Identity of a command for de-duplication: every field that changes the mapping. `offset`, `target` and
// `section` are provenance/flow data and are deliberately not part of it.
using CommandKey = std::tuple<int, int, int, int, std::array<std::uint8_t, 4>, int, int, int>;

CommandKey commandKey(const MmlCommand& command) {
  return CommandKey{static_cast<int>(command.kind), command.tick, static_cast<int>(command.opcode),
                    static_cast<int>(command.argCount), command.args, command.key, command.gateTicks,
                    command.velocity};
}

std::vector<MmlCommand> normaliseCommands(std::vector<MmlCommand> commands) {
  // Tick order is what the mapping needs; the sort is stable so commands at the same tick keep the walk order
  // the parser emitted (a Channel Volume before a Gain at one tick must fold in that order).
  std::stable_sort(commands.begin(), commands.end(),
                   [](const MmlCommand& a, const MmlCommand& b) { return a.tick < b.tick; });
  std::vector<MmlCommand> out;
  out.reserve(commands.size());
  std::set<CommandKey> seen;
  for (MmlCommand& command : commands) {
    if (seen.insert(commandKey(command)).second) out.push_back(std::move(command));
  }
  return out;
}

std::vector<MmlCommand> collectSequenceCommands(const MmlSequence& mml) {
  std::vector<MmlCommand> found;
  appendOwnerCommands(mml, found);
  for (const MmlChannel& channel : mml.channels) {
    for (const MmlLayer& layer : channel.layers) {
      for (const MmlCommand& command : layer.commands) {
        if ((command.section & kMmlSectionSequence) != 0) found.push_back(command);
      }
    }
  }
  return normaliseCommands(std::move(found));
}

std::vector<MmlCommand> collectChannelCommands(const MmlChannel& channel) {
  std::vector<MmlCommand> found;
  appendOwnerCommands(channel, found);
  for (const MmlLayer& layer : channel.layers) {
    for (const MmlCommand& command : layer.commands) {
      if ((command.section & kMmlSectionChannel) != 0) found.push_back(command);
    }
  }
  return normaliseCommands(std::move(found));
}

// ---- the counted classes ------------------------------------------------------------------------
//
// Every MmlCommandKind that the model cannot carry gets ONE counter here. `dropped` classes are the ones
// `N64ImportStats::droppedEvents` totals; the approximated ones (vibrato, envelope, portamento, volume fade)
// still make a report line but are not "dropped" because the fact is named as approximated/deferred.
struct CountedClass {
  MmlCommandKind kind;
  int N64ImportStats::*counter;
};

constexpr CountedClass kCountedClasses[] = {
    // G2/P2: no priority operand in the canonical model.
    {MmlCommandKind::NotePriority, &N64ImportStats::priorityEvents},
    {MmlCommandKind::Priority, &N64ImportStats::priorityEvents},
    // Bend/BendFine/FreqScale are NOT here: the pitch-bend carry (G5/P5 fix, 2026-11-10) handles them in
    // the channel/layer mappers' own switches and counts the sites into stats.pitchBendEvents there.
    // The vibrato family is NOT here since docs/245: it is carried as the model's own 0xB4/0xB5
    // events by buildN64VibratoEvents below (the site counter is incremented there).
    // P6/P8/G4b: deferred to N2 - the model's ADSR is chosen from the instrument's envelope script.
    {MmlCommandKind::EnvelopeSelect, &N64ImportStats::adsrEvents},
    {MmlCommandKind::ReleaseRate, &N64ImportStats::adsrEvents},
    {MmlCommandKind::Sustain, &N64ImportStats::adsrEvents},
    {MmlCommandKind::LayerEnvelope, &N64ImportStats::adsrEvents},
    // docs/167 §167.4 portamento row: the model's 0xA4 is one semitone ramp; the source has five modes.
    {MmlCommandKind::Portamento, &N64ImportStats::portamentoEvents},
    {MmlCommandKind::PortamentoOff, &N64ImportStats::portamentoEvents},
    // G9: the model's pan is one value per track.
    {MmlCommandKind::LayerStereo, &N64ImportStats::perNotePanEvents},
    {MmlCommandKind::PanWeight, &N64ImportStats::perNotePanEvents},
    // G10: runtime properties, not byte functions.
    {MmlCommandKind::Random, &N64ImportStats::randomEvents},
    {MmlCommandKind::RandomVelocity, &N64ImportStats::randomEvents},
    {MmlCommandKind::RandomGate, &N64ImportStats::randomEvents},
    {MmlCommandKind::RandomPtr, &N64ImportStats::selfModifyingEvents},
    // G11: engine IO / message lane, not music.
    {MmlCommandKind::LoadIo, &N64ImportStats::engineEvents},
    {MmlCommandKind::StoreIo, &N64ImportStats::engineEvents},
    {MmlCommandKind::SubIo, &N64ImportStats::engineEvents},
    {MmlCommandKind::LoadSequence, &N64ImportStats::engineEvents},
    {MmlCommandKind::RunSequence, &N64ImportStats::engineEvents},
    {MmlCommandKind::StopSequence, &N64ImportStats::engineEvents},
    {MmlCommandKind::LoadImmediate, &N64ImportStats::engineEvents},
    {MmlCommandKind::StoreSequence, &N64ImportStats::engineEvents},
    {MmlCommandKind::LoadResource, &N64ImportStats::engineEvents},
    {MmlCommandKind::ScriptCounter, &N64ImportStats::engineEvents},
    {MmlCommandKind::TestChannel, &N64ImportStats::engineEvents},
    {MmlCommandKind::TestChannelDisabled, &N64ImportStats::engineEvents},
    {MmlCommandKind::StopChannel, &N64ImportStats::engineEvents},
    {MmlCommandKind::InitChannels, &N64ImportStats::engineEvents},
    {MmlCommandKind::DisableChannels, &N64ImportStats::engineEvents},
    {MmlCommandKind::ReserveNotes, &N64ImportStats::engineEvents},
    {MmlCommandKind::UnreserveNotes, &N64ImportStats::engineEvents},
    {MmlCommandKind::SetShortGateTable, &N64ImportStats::engineEvents},
    {MmlCommandKind::SetShortVelocityTable, &N64ImportStats::engineEvents},
    {MmlCommandKind::SetNoteAllocation, &N64ImportStats::engineEvents},
    {MmlCommandKind::GetVariation, &N64ImportStats::engineEvents},
    {MmlCommandKind::SetVariation, &N64ImportStats::engineEvents},
    {MmlCommandKind::SubVariation, &N64ImportStats::engineEvents},
    // G13: filters have no model object.
    {MmlCommandKind::LoadFilter, &N64ImportStats::filterEvents},
    {MmlCommandKind::FilterOn, &N64ImportStats::filterEvents},
    {MmlCommandKind::FreeFilter, &N64ImportStats::filterEvents},
    {MmlCommandKind::CombFilter, &N64ImportStats::filterEvents},
    // G7: memory/table writes and table-driven (dynamic) calls cannot be statically expanded.
    {MmlCommandKind::DynamicCall, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::DynamicCallTable, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::DynamicTable, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::DynamicTableToPtr, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::PtrAdd, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::MemRead, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::MemWrite, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::LoadPtrFromTable, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::StorePtrToSequence, &N64ImportStats::selfModifyingEvents},
    // G4b/P8: VolumeScale is CARRIED now (the fold's third multiplicand, seqplayer.c:1385); VolumeMode
    // (a timer the model's volume operand cannot hold) stays counted.
    {MmlCommandKind::VolumeMode, &N64ImportStats::volumeApproximations},
    // The parser's appended kinds (docs/166 §5.1-§5.2 territory): value/arithmetic ops are engine state,
    // load-params is the engine's sample bookkeeping, and the pointer/value-from-table family is G7.
    {MmlCommandKind::And, &N64ImportStats::engineEvents},
    {MmlCommandKind::Subtract, &N64ImportStats::engineEvents},
    {MmlCommandKind::LoadParams, &N64ImportStats::engineEvents},
    {MmlCommandKind::Params, &N64ImportStats::engineEvents},
    {MmlCommandKind::LoadPtr, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::PtrToDynamicTable, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::DynamicTableLookup, &N64ImportStats::selfModifyingEvents},
    {MmlCommandKind::ValueFromTable, &N64ImportStats::selfModifyingEvents},
    // G9: a layer stereo/mode flag is per-note data with no per-track home.
    {MmlCommandKind::Stereo, &N64ImportStats::perNotePanEvents},
    // G4b/Hang: the envelope script's hang sentinel is part of the deferred envelope conversion (N2).
    {MmlCommandKind::Hang, &N64ImportStats::adsrEvents},
};

// Kinds with no dedicated counter: Mute family, unknown/reserved bytes. Named in the sorted "not carried"
// line so nothing is dropped without a name (docs/167 §167.4's report contract).
const char* unmappedClassName(MmlCommandKind kind) noexcept {
  switch (kind) {
    case MmlCommandKind::Mute: return "mute";
    case MmlCommandKind::MuteScale: return "mute scale";
    case MmlCommandKind::MuteBehavior: return "mute behavior";
    case MmlCommandKind::Unknown: return "unknown command";
    case MmlCommandKind::Reserved: return "reserved byte";
    // The parser's appended short-note/MM kinds whose operand law the format docs do not state: named and
    // counted rather than guessed into a note or a control byte (docs/167 §167.4's "no silent drop" rule).
    case MmlCommandKind::ShortVelocity: return "short-note velocity form";
    case MmlCommandKind::ShortGate: return "short-note gate form";
    case MmlCommandKind::ShortDuration: return "short-note duration form";
    case MmlCommandKind::MmUnmapped: return "MM-only unmapped command";
    default: break;
  }
  return nullptr;
}

// True when the kind was counted; the caller does nothing else with it.
bool countNonCarried(MmlCommandKind kind, N64ImportStats& stats, std::map<std::string, int>& unmapped) {
  for (const CountedClass& row : kCountedClasses) {
    if (row.kind == kind) {
      ++(stats.*(row.counter));
      return true;
    }
  }
  if (const char* name = unmappedClassName(kind)) {
    ++stats.unmappedEvents;
    ++unmapped[name];
    if (kind == MmlCommandKind::Unknown || kind == MmlCommandKind::Reserved) ++stats.unknownCommands;
    return true;
  }
  return false;
}

// Flow commands are expanded by the decoder; a leftover is counted for the report but produces no event (the
// model has no call/return or branch opcode - docs/167 §167.2.10).
bool countFlow(MmlCommandKind kind, N64ImportStats& stats) {
  switch (kind) {
    case MmlCommandKind::Call: ++stats.callExpansions; return true;
    case MmlCommandKind::Jump:
    case MmlCommandKind::JumpRelative:
    case MmlCommandKind::BranchIf:
    case MmlCommandKind::BranchIfRelative: ++stats.jumpsFollowed; return true;
    case MmlCommandKind::End:
    case MmlCommandKind::Delay:
    case MmlCommandKind::DelayOne:
    case MmlCommandKind::Return:
    case MmlCommandKind::LoopBegin:
    case MmlCommandKind::LoopEnd:
    case MmlCommandKind::BreakLoop: return true;
    default: break;
  }
  return false;
}

// ---- the N64 vibrato / pitch-LFO lane (docs/245) ------------------------------------------
//
// THE SOURCE LAW (OoT/MM: zeldaret/oot src/audio/internal/effects.c Audio_NoteVibratoInit /
// Audio_GetVibratoFreqScale; SM64: n64decomp/sm64 src/audio/effects.c note_vibrato_init /
// get_vibrato_freq_scale - the same structure, a different curve):
//   at note-on   vib.time = 0; vib.delay = channel.vibratoDelay; vib.depth = target (start when a gradient
//                is armed); vib.rate = target (start); rate/time advance once per Audio_ProcessNotes call
//     if (delay) { delay--; return 1.0; }        // nothing moves while the delay counts down
//     time += rate;  index = (time >> 10) & 0x3F
//     OoT/MM: pitchChange = 64-entry sine table, then a multiplier bounded by d and 1/d
//             d = 1 + depth/4096  ->  a SINE of +/-1200*log2(d) cents about the note
//     SM64:   pitchChange = folded gVibratoCurve triangle in -120..120,
//             ratio = 1 + (depth/4096) * (2^(pitchChange/127) - 1)
// THE WHOLE CORPUS (109 OoT + 123 MM + 35 SM64 sequences, every decoded vibrato site) uses ONLY the
// depth command (0xD8): the rate stays at its 0x800 default and no vibrato delay or gradient occurs.
// Rate 0x800 at OoT/MM's 179.5 tick-calls per second is 5.609 Hz (SM64: 240/s -> 7.5 Hz); a depth byte v
// is 2400*log2(1 + v/512) cents peak-to-peak (OoT/MM). The full command set is mapped for completeness.
//
// RATE: the update clock is fixed in real time - Audio_ProcessNotes runs once per tick-call, whatever the
// tempo - so rateHz = rate_internal * callsPerSecond / 65536. OoT/MM: ticksPerUpdate 3 at the NTSC frame
// (the tempo law's own maxTempo 10770 / 60 = 179.5 calls/s, docs/166 §4.3). SM64: 4 updates per 60 Hz
// frame = 240 calls/s (docs/165 §9). The projection applies these constants to the model events
// (akao_projection.cpp n64VibratoRateHz / n64VibratoDepthCents).
constexpr int kN64VibratoDefaultRate = 0x800;            // seqplayer.c channel init, both families

struct N64VibratoChannelState {
  int rateStart = kN64VibratoDefaultRate;
  int rateTarget = kN64VibratoDefaultRate;
  int rateChangeDelay = 0;   // tick-calls
  int depthStart = 0;
  int depthTarget = 0;
  int depthChangeDelay = 0;  // tick-calls
  int delayCalls = 0;        // tick-calls
};

bool isVibratoKind(MmlCommandKind kind) noexcept {
  switch (kind) {
    case MmlCommandKind::VibratoFreq:
    case MmlCommandKind::VibratoDepth:
    case MmlCommandKind::VibratoDelay:
    case MmlCommandKind::VibratoFreqLinear:
    case MmlCommandKind::VibratoDepthLinear:
    case MmlCommandKind::VibratoReset: return true;
    default: return false;
  }
}

// Walk the channel's vibrato commands (tick order, already normalised/deduplicated by the collector) and
// return the canonical MODEL events: 0xB4 Vibrato { delay operand, rate operand, shape } and 0xB5
// VibratoDepth { depth byte }. The operands are the source's own N64 bytes (the vibdelay, vibfreq and
// vibdepth values), so the EffectRack's Vibrato tab lists the depth points and edits them like any other
// document event; the hub projection applies the N64 rate/depth law for an `n64` source
// (akao_projection.cpp, docs/245). The shape operand is also the law selector: 0 = the OoT/MM
// 64-entry sine, 1 = SM64's folded triangle. Emit only what changed - a 0xB4 when the rate, delay or
// shape changed, a 0xB5 when the depth changed - so the rack's depth lane has no duplicate points.
std::vector<Event> buildN64VibratoEvents(const std::vector<MmlCommand>& commands, MmlAbiId abi,
                                         N64ImportStats& stats) {
  std::vector<Event> events;
  N64VibratoChannelState state;
  int emittedRate = -1;
  int emittedDelay = -1;
  int emittedDepth = -1;
  int emittedShape = -1;
  const int shape = abi == MmlAbiId::Sm64 ? 1 : 0;
  const auto flush = [&](int tick) {
    ++stats.vibratoEvents;
    const int rateOperand = clampInt(state.rateTarget / 32, 0, 255);
    const int delayOperand = clampInt(state.delayCalls / 16, 0, 255);
    const int depthByte = clampInt(state.depthTarget / 8, 0, 255);
    if (rateOperand != emittedRate || delayOperand != emittedDelay || shape != emittedShape) {
      events.push_back(
          makeControl(tick, 0xB4, Category::Control, "Vibrato", {delayOperand, rateOperand, shape}));
      emittedRate = rateOperand;
      emittedDelay = delayOperand;
      emittedShape = shape;
      ++stats.vibratoEventsWritten;
    }
    if (depthByte != emittedDepth) {
      events.push_back(makeControl(tick, 0xB5, Category::Control, "VibratoDepth", {depthByte}));
      emittedDepth = depthByte;
      ++stats.vibratoEventsWritten;
    }
  };
  for (const MmlCommand& command : commands) {
    if (!isVibratoKind(command.kind)) continue;
    switch (command.kind) {
      case MmlCommandKind::VibratoFreq:
        state.rateTarget = state.rateStart = clampInt(argAt(command, 0), 0, 255) * 32;
        state.rateChangeDelay = 0;
        flush(command.tick);
        break;
      case MmlCommandKind::VibratoDepth:
        // seqplayer.c: depth = v*8; depthStart = 0; depthChangeDelay = 0 (the depth IS the target).
        state.depthTarget = clampInt(argAt(command, 0), 0, 255) * 8;
        state.depthStart = 0;
        state.depthChangeDelay = 0;
        flush(command.tick);
        break;
      case MmlCommandKind::VibratoDelay:
        state.delayCalls = clampInt(argAt(command, 0), 0, 255) * 16;
        flush(command.tick);
        break;
      case MmlCommandKind::VibratoFreqLinear:
        state.rateStart = clampInt(argAt(command, 0), 0, 255) * 32;
        state.rateTarget = clampInt(argAt(command, 1), 0, 255) * 32;
        state.rateChangeDelay = clampInt(argAt(command, 2), 0, 255) * 16;
        // The hub's vibrato lane has no rate RAMP: the target value is carried from this tick on, and
        // the site is named in the report (vibratoRamps) so the approximation is never silent.
        if (state.rateChangeDelay > 0) ++stats.vibratoRamps;
        flush(command.tick);
        break;
      case MmlCommandKind::VibratoDepthLinear:
        state.depthStart = clampInt(argAt(command, 0), 0, 255) * 8;
        state.depthTarget = clampInt(argAt(command, 1), 0, 255) * 8;
        state.depthChangeDelay = clampInt(argAt(command, 2), 0, 255) * 16;
        if (state.depthChangeDelay > 0) ++stats.vibratoRamps;
        flush(command.tick);
        break;
      case MmlCommandKind::VibratoReset:
        state.depthTarget = state.depthStart = 0;
        state.depthChangeDelay = 0;
        state.rateTarget = state.rateStart = 0;
        state.rateChangeDelay = 0;
        flush(command.tick);
        break;
      default:
        break;
    }
  }
  return events;
}

// Purely structural kinds: the decoder consumed them into discovery/flow, nothing musical is lost.
bool isStructuralKind(MmlCommandKind kind) noexcept {
  switch (kind) {
    case MmlCommandKind::Tempo:  // the tempo MAP is authoritative (MmlSequence::tempo)
    case MmlCommandKind::TempoChange:  // ... including a relative change the decoder folded into the map
    case MmlCommandKind::Nop:
    case MmlCommandKind::LargeNotesOn:   // short/large-note mode: the decoder already decoded the notes
    case MmlCommandKind::LargeNotesOff:  //   under the mode in force; the switch itself has no model form
    case MmlCommandKind::IgnoreDrumPan:  // a mode flag, no model event
    case MmlCommandKind::Instrument:
    case MmlCommandKind::Soundfont:
    case MmlCommandKind::FontInstrument:
    case MmlCommandKind::LoadSample:
    case MmlCommandKind::SampleBook:  // a bank/soundfont selection, like Instrument
    case MmlCommandKind::LoadChannel:
    case MmlCommandKind::LoadChannelRelative:
    case MmlCommandKind::LoadLayer:
    case MmlCommandKind::LoadLayerRelative:
    case MmlCommandKind::TestLayer:
    case MmlCommandKind::FreeLayer:
    case MmlCommandKind::DynamicLayer: return true;
    default: break;
  }
  return false;
}

bool isNoteKind(MmlCommandKind kind) noexcept {
  switch (kind) {
    case MmlCommandKind::Note:
    case MmlCommandKind::NoteNoDelay:
    case MmlCommandKind::NoteVelocityGate:
    case MmlCommandKind::ShortNote: return true;
    default: break;
  }
  return false;
}

// ---- the master-volume timeline -------------------------------------------------------------------
//
// The sequence-context `vol`/`volscale` handlers scale the whole player; the model has one per-track Volume
// (0xA3). The NDS import's law is "fold the multiplicands into the one byte", so the master level is a
// timeline folded into every channel's emitted volume (docs/167 §167.4 volume row).
struct MasterVolumePoint {
  int tick = 0;
  int volume = 127;
};

int masterVolumeAt(const std::vector<MasterVolumePoint>& points, int tick) {
  int volume = 127;
  for (const MasterVolumePoint& point : points) {
    if (point.tick > tick) break;
    volume = point.volume;
  }
  return volume;
}

// ---- the per-channel level fold ------------------------------------------------------------------
struct LevelState {
  int channelVolume = 127;
  int masterVolume = 127;
  int volumeScaleRaw = 128;  // the engine's third multiplicand, value/128; 128 == unity (seqplayer.c:1385)
  int gainRaw = 0;  // UQ4.4, 0 == unity (docs/166 §4.7 `gain`)
  int pan = 64;     // the model's and the AHB's centre
  // THE STEREO WEIGHT (`panweight`, decomp effects.c:22/38). The engine's final per-note pan is
  //   channel.pan = newPan * panChannelWeight;
  //   layer.notePan = (channel.pan + layer.pan * (0x80 - panChannelWeight)) >> 7;
  // The SEQUENCE initialises the weight to 0x80 (seqplayer.c:286, "pan comes entirely from the
  // SequenceChannel") and the game keeps it there except for Ganondorf's Lair (general.c:2950-2961 sets 0x7F
  // for the tower rooms) - so 0x80 is both the sequence's and the game's ordinary value. Measured against the
  // USF oracle on 36 Dodongo's Cavern: the reference's own channel state at 1 s is pan -1.0, vol_l 9282, vol_r 0,
  // i.e. the hard channel pans really are hard, and the song's mix is balanced only because other voices sit on
  // the other side. The importer therefore starts at 0x80 and honours a PANWEIGHT the sequence states itself;
  // the difference from before is that the LAYER's pan register and the weight now take part in the blend.
  int panWeight = 0x80;
  int reverbSend = 0;
  bool reverbOn = false;
  int lastVolumeOut = -1;
  int lastPanOut = -1;
  int lastReverbDepth = -1;
};

// A pan point as the SOURCE states it: the channel's own pan/weight timeline and a layer's pan timeline are
// separate registers in the engine, and only their blend is audible (effects.c:22/38). The model has one pan
// lane per track, so the blend is computed at track finalisation (`applyPanLaw`) rather than by writing both
// registers into the same 0xAA lane and letting the later one win.
struct PanLawPoint {
  std::int32_t tick = 0;
  int pan = 64;     // 0..127
  int weight = 0;   // 0..128: 0 = the layer's pan only, 128 = the channel's pan only
  // False for a panweight: it re-blends the pans that exist but must not state a pan of its own (the "no invented
  // pan" contract; a sequence with only a panweight carries no 0xAA at all).
  bool statesPan = true;
};
struct LayerPanPoint {
  std::int32_t tick = 0;
  int pan = 64;
};

int foldedVolume(const LevelState& state) {
  const int base = clampInt(static_cast<int>(std::lround(static_cast<double>(state.channelVolume) *
                                                         static_cast<double>(state.masterVolume) / 127.0 *
                                                         static_cast<double>(state.volumeScaleRaw) / 128.0)),
                            0, 127);
  if (state.gainRaw == 0) return base;
  const double gain = static_cast<double>(state.gainRaw) / 16.0;  // UQ4.4: value / 16
  return clampInt(static_cast<int>(std::lround(static_cast<double>(base) * gain)), 0, 127);
}

// ---- the stereo blend, applied once per track -------------------------------------------------------
//
// (the function itself follows `PendingTrack`, which it writes into)

// ---- one track's build ---------------------------------------------------------------------------
struct PendingTrack {
  std::vector<Event> events;  // channel controls + layer events, unsorted until finalisation
  int sourceChannel = -1;     // the source channel this model track came from (docs/200 §200.17)
  std::vector<BendPoint> layerBends;  // this layer's own bendfine/bend/freqscale timeline (the carry)
  std::vector<GlideSpan> glides;  // this layer's portamento glide-ins (the layer walk records them)
  std::vector<LayerPanPoint> layerPan;  // this layer's own pan register timeline (blended at finalisation)
  std::vector<int> noteVelocities;  // parallel to notes in track.events (in creation / tick order)
  int endTick = 0;
  int notes = 0;
};

int countNotes(const MmlLayer& layer) {
  int notes = 0;
  for (const MmlCommand& command : layer.commands) {
    if (isNoteKind(command.kind)) ++notes;
  }
  return notes;
}

// THE ENGINE'S LAW (decomp effects.c:22/38, docs/166 §5 row `pan`):
//   channel.pan    = newPan * panChannelWeight;                                   // 7-bit * 8-bit
//   layer.notePan  = (channel.pan + layer.pan * (0x80 - panChannelWeight)) >> 7;   // 7-bit result
// The two registers are SEPARATE timelines; the model has one pan lane per track, so this writes the BLEND
// wherever either register or the weight changes. Writing both registers into the 0xAA lane instead (what the
// importer did until 2026-11-14) made the channel's pan win by construction - the user's "36 dodongo's cavern:
// only playing in left speaker" - because the game runs these songs at weight 0, where the channel pan is
// inaudible and the layer pan (default centre) is what sounds.
void applyPanLaw(PendingTrack& track, const std::vector<PanLawPoint>& channelPan, N64ImportStats& stats) {
  std::vector<std::int32_t> ticks;
  ticks.reserve(channelPan.size() + track.layerPan.size() + 1);
  for (const PanLawPoint& point : channelPan) ticks.push_back(point.tick);
  for (const LayerPanPoint& point : track.layerPan) ticks.push_back(point.tick);
  // NO PAN STATED, NO PAN EMITTED (2026-11-14, restoring the contract test "a dropped class emits no event (no
  // invented pan)"). This used to seed tick 0 unconditionally, so every track got a centre-pan 0xAA even when the
  // source states no pan at all - one invented event per track, which the report then counted. Only the ticks the
  // source actually states are considered now; a panweight that arrives with no pan has nothing to blend.
  if (ticks.empty()) return;
  std::sort(ticks.begin(), ticks.end());
  ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
  int lastOut = -1;
  std::size_t channelIndex = 0;
  std::size_t layerIndex = 0;
  int channelValue = 64;
  int weight = 0x80;
  int layerValue = 64;
  bool panStated = false;  // a Pan (channel or layer) has been seen; a panweight alone never sets it
  for (const std::int32_t tick : ticks) {
    while (channelIndex < channelPan.size() && channelPan[channelIndex].tick <= tick) {
      channelValue = channelPan[channelIndex].pan;
      weight = channelPan[channelIndex].weight;
      panStated = panStated || channelPan[channelIndex].statesPan;
      ++channelIndex;
    }
    while (layerIndex < track.layerPan.size() && track.layerPan[layerIndex].tick <= tick) {
      layerValue = track.layerPan[layerIndex].pan;
      panStated = true;
      ++layerIndex;
    }
    // A panweight that arrives before any pan has nothing to blend, and inventing a centre pan for it is the
    // event the contract forbids; the weight is already recorded for the pans that do follow.
    if (!panStated) continue;
    const int notePan = (channelValue * weight + layerValue * (0x80 - weight)) >> 7;
    if (notePan == lastOut) continue;
    track.events.push_back(makeControl(tick, 0xAA, Category::Control, "Pan", {notePan}));
    lastOut = notePan;
    ++stats.panEvents;
  }
}

// ---- the channel-scope mapper --------------------------------------------------------------------
//
// Every channel-context command takes effect at its tick and applies to EVERY track derived from the channel
// (all its layers), because the source's channel state is shared by its layers. The emitted events are built
// once per channel and copied into each of its tracks, which also keeps identical state changes identical in
// the model. A state change is emitted only when the resulting model value actually changes (the NDS
// importer's convention), so repeated or duplicated source commands collapse to one event.
std::vector<Event> mapChannelControls(const MmlChannel& channel,
                                      const std::vector<MmlCommand>& commands,
                                      const std::vector<MasterVolumePoint>& masterVolume,
                                      std::vector<BendPoint>* channelBends,
                                      std::vector<BendPoint>* channelTransposes,
                                      std::vector<PanLawPoint>* channelPan,
                                      N64ImportStats& stats,
                                      std::map<std::string, int>& unmapped) {
  int channelTranspose = 0;
  std::vector<Event> events;
  LevelState state;
  const int priorityBefore = stats.priorityEvents;

  const auto emitVolume = [&](int tick) {
    const int out = foldedVolume(state);
    if (out == state.lastVolumeOut) return;
    events.push_back(makeControl(tick, 0xA3, Category::Control, "Volume", {out}));
    state.lastVolumeOut = out;
    ++stats.volumeEvents;
  };
  const auto emitPan = [&](int tick, bool statesPan = true) {
    // The channel's pan register is NOT the note's pan: the note's pan is the blend with the layer's register
    // (effects.c:22/38), computed per track in `applyPanLaw`. Record the register's timeline here. `statesPan`
    // is false for a panweight, which re-blends the pans that exist but does not state one itself.
    if (channelPan == nullptr) return;
    if (!channelPan->empty() && channelPan->back().pan == state.pan &&
        channelPan->back().weight == state.panWeight) {
      return;
    }
    channelPan->push_back(PanLawPoint{tick, state.pan, state.panWeight, statesPan});
  };
  const auto emitReverb = [&](int tick) {
    if (state.reverbSend > 0) {
      if (!state.reverbOn) {
        events.push_back(makeControl(tick, 0xC2, Category::Control, "ReverbOn", {}));
        state.reverbOn = true;
        ++stats.reverbSendEvents;
      }
      const int depth = reverbDepthOperand(state.reverbSend);
      if (depth != state.lastReverbDepth) {
        events.push_back(
            makeControl(tick, 0xEA, Category::Control, "ReverbDepth", {depth & 0xFF, (depth >> 8) & 0xFF}));
        state.lastReverbDepth = depth;
        ++stats.reverbSendEvents;
      }
    } else if (state.reverbOn) {
      events.push_back(makeControl(tick, 0xC3, Category::Control, "ReverbOff", {}));
      state.reverbOn = false;
      state.lastReverbDepth = -1;
      ++stats.reverbSendEvents;
    }
  };

  // Master-volume points are sequence state: they change every track's emitted volume, so they are merged
  // into the channel's own command timeline (master change first at equal ticks).
  std::size_t masterIndex = 0;
  for (const MmlCommand& command : commands) {
    while (masterIndex < masterVolume.size() && masterVolume[masterIndex].tick <= command.tick) {
      state.masterVolume = masterVolume[masterIndex].volume;
      emitVolume(masterVolume[masterIndex].tick);
      ++masterIndex;
    }
    switch (command.kind) {
      case MmlCommandKind::Volume:
        state.channelVolume = clampInt(argAt(command, 0), 0, 127);
        emitVolume(command.tick);
        break;
      case MmlCommandKind::ChangeVolume:
        // A relative change: folded into the absolute bake, and named in the volume-fade report line.
        state.channelVolume = clampInt(state.channelVolume + signedByte(static_cast<std::uint8_t>(argAt(command, 0))),
                                       0, 127);
        ++stats.volumeApproximations;
        emitVolume(command.tick);
        break;
      case MmlCommandKind::Gain:
        state.gainRaw = clampInt(argAt(command, 0), 0, 255);
        emitVolume(command.tick);
        break;
      case MmlCommandKind::VolumeScale:
        // THE ENGINE'S THIRD VOLUME MULTIPLICAND (the round-2 audit): channelVolume =
        // volume * volumeScale * fadeVolume, decomp seqplayer.c:1385 (OoT volexp) and the same /128 law
        // in SM64 - absolute-replace state, so it folds into the 0xA3 exactly like a setvol does. It was
        // COUNTED-ONLY before, which made every passage under a volexp play at the wrong level.
        state.volumeScaleRaw = clampInt(argAt(command, 0), 0, 255);
        ++stats.volumeScaleEvents;
        emitVolume(command.tick);
        break;
      case MmlCommandKind::Pan:
        state.pan = clampInt(argAt(command, 0), 0, 127);
        emitPan(command.tick);
        break;
      case MmlCommandKind::PanWeight:
        // THE STEREO WEIGHT (0xDC `panweight`): 0 = the layer's pan wins, 128 = the channel's pan wins
        // (effects.c:22/38). The game sets it per scene; when the sequence states it, it is the truth.
        //
        // A WEIGHT IS NOT A PAN (2026-11-14): it re-blends the pans that exist, so it updates the recorded
        // weight (see `emitPan` below) but must not by itself state a pan - a sequence with only a panweight has
        // no pan to carry, and emitting a centre-pan 0xAA there is the "invented pan" the contract forbids.
        state.panWeight = clampInt(argAt(command, 0), 0, 128);
        emitPan(command.tick, /*statesPan=*/false);
        break;
      case MmlCommandKind::Reverb:
        state.reverbSend = clampInt(argAt(command, 0), 0, 127);
        emitReverb(command.tick);
        break;
      case MmlCommandKind::ReverbIndex:
        ++stats.reverbIndexSites;
        break;
      case MmlCommandKind::Legato:
        events.push_back(makeControl(command.tick, 0xD0, Category::Control, "LegatoOn", {}));
        ++stats.legatoEvents;
        break;
      case MmlCommandKind::LegatoOff:
        events.push_back(makeControl(command.tick, 0xD1, Category::Control, "LegatoOff", {}));
        ++stats.legatoEvents;
        break;
      case MmlCommandKind::Transpose:
      case MmlCommandKind::Rtranspose:
        // The decoder already applied the transposition to every note key; the model key is absolute, so a
        // 0xC0 here would double-apply it. Counted and reported as "baked". The running value is recorded
        // so the layer portamento's target can be baked on the same basis (the decomp adds the channel's
        // transposition to portamentoTargetNote, seqplayer.c:796-800).
        if (command.kind == MmlCommandKind::Transpose) {
          channelTranspose = signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
        } else {
          channelTranspose += signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
        }
        if (channelTransposes != nullptr) {
          channelTransposes->push_back(BendPoint{command.tick, static_cast<double>(channelTranspose)});
        }
        ++stats.transposeEvents;
        break;
      case MmlCommandKind::Bend:
      case MmlCommandKind::BendFine:
      case MmlCommandKind::FreqScale:
        // The pitch-bend carry: record the channel register's timeline (no events here - the merged carry
        // is emitted per track in applyBendCarry, so a layer's own contribution is not overwritten).
        ++stats.pitchBendEvents;
        if (channelBends != nullptr) {
          channelBends->push_back(BendPoint{command.tick, bendTargetSemitones(command.kind, command)});
        }
        break;
      case MmlCommandKind::NotePriority:
      case MmlCommandKind::Priority:
        // The source channel's note-allocation priority: carried into the hub priority lane (docs/200 §200.17)
        // rather than into a canonical-model operand; the channel timeline is built in mapDecodedSequence.
        ++stats.priorityEvents;
        break;
      case MmlCommandKind::VibratoFreq:
      case MmlCommandKind::VibratoDepth:
      case MmlCommandKind::VibratoDelay:
      case MmlCommandKind::VibratoFreqLinear:
      case MmlCommandKind::VibratoDepthLinear:
      case MmlCommandKind::VibratoReset:
        // Carried as the model's 0xB4/0xB5 events by buildN64VibratoEvents (docs/245); counted
        // there. The projection applies the N64 rate/depth law to these operands for a n64 source.
        break;
      default:
        if (countNonCarried(command.kind, stats, unmapped)) break;
        if (countFlow(command.kind, stats)) break;
        if (isStructuralKind(command.kind)) break;
        ++stats.unmappedEvents;
        ++unmapped["unclassified channel command"];
        break;
    }
  }
  while (masterIndex < masterVolume.size()) {
    state.masterVolume = masterVolume[masterIndex].volume;
    emitVolume(masterVolume[masterIndex].tick);
    ++masterIndex;
  }

  // The neutral form's channel summary carries the LAST note priority the channel stated; a channel-scope
  // priority command is already counted above, so the summary only fills a gap.
  if (channel.priority != 0 && stats.priorityEvents == priorityBefore) ++stats.priorityEvents;
  return events;
}

// ---- the program bake (docs/167 §167.5.3, docs/168 §168.6 N3) -------------------------------------
//
// THE PLAN the bank build hands to the mapper now lives in n64_import.h (N64ProgramBakePlan): the set
// import and the sound-effect engine rows fill the same shape, so a delay-0 note can take its gate from
// the resolved sample (docs/166 §4.6) wherever the bank was built.

// ---- the layer-scope mapper ----------------------------------------------------------------------
//
// One track: a channel's controls copied in, plus this layer's own commands (notes and the layer-context
// state: legato, layer pan). `expression` is the track's current 0xA8 value, so the velocity bake emits only
// on change. When `bake` is active (a bank was built), each note's resolved program is emitted as a 0xA1
// ProgramChange the first time it differs from the track's current program - so a key split or a drum carries
// its own 0xA1, exactly the baked-program law (docs/167 §167.5.3), and an unresolved note emits nothing.
PendingTrack mapLayerTrack(const std::vector<Event>& channelControls, const MmlLayer& layer, int channelIndex,
                           const N64ProgramBakePlan* bake, const N64ImportOptions& options,
                           const std::vector<MmlTempo>* tempo, const std::vector<BendPoint>* channelTransposes,
                           N64ImportStats& stats, std::map<std::string, int>& unmapped) {
  PendingTrack track;
  track.events = channelControls;
  track.sourceChannel = channelIndex;
  int expression = 127;
  int layerPan = -1;
  // THE LAYER PORTAMENTO STATE (the decomp's `layer->portamento`, seqplayer.c:951-1014): armed by a
  // layer 0xC7, disarmed by 0xC8, applied to every following note until changed. Mode bit 0x80 is the
  // "special" variant (u8 time; tempo-free glide of delay*time/258 ticks); modes 1..5 without it read a
  // var time and glide ceil(0.744*time) audio updates (180 per second) long.
  struct LayerPortamento {
    int mode = 0;             // the raw operand: 0 off, bit 0x80 special, low bits 1..5
    int targetAbsolute = -1;  // portamentoTargetNote on the model's absolute-key basis
    int time = 0;
  };
  LayerPortamento portamento;
  int layerTranspose = 0;
  const auto bpmAt = [tempo](int tick) {
    int bpm = 120;  // the ABI's documented default (docs/166 §4.3)
    if (tempo != nullptr) {
      for (const MmlTempo& point : *tempo) {
        if (point.tick <= tick) bpm = point.bpm;
      }
    }
    return bpm;
  };
  const auto channelTransposeAt = [channelTransposes](int tick) {
    double value = 0.0;
    if (channelTransposes != nullptr) {
      for (const BendPoint& point : *channelTransposes) {
        if (point.tick <= tick) value = point.targetSt;
      }
    }
    return static_cast<int>(std::lround(value));
  };

  // This layer's sites, in walk order (noteOrdinal order). A plan that is not active has none.
  std::vector<const N64ProgramUseSite*> sites;
  if (bake != nullptr && bake->active()) {
    sites.reserve(bake->sites.size());
    for (const N64ProgramUseSite& site : bake->sites) {
      if (site.channel == channelIndex && site.layer == layer.index) sites.push_back(&site);
    }
  }
  int noteOrdinal = 0;
  int lastProgram = -1;

  const auto emitExpression = [&](int tick, int value) {
    if (value == expression) return;
    track.events.push_back(makeControl(tick, 0xA8, Category::Control, "Expression", {value}));
    expression = value;
    ++stats.expressionEvents;
  };

  int lastTick = 0;
  for (const MmlCommand& command : layer.commands) {
    lastTick = std::max(lastTick, command.tick);
    // Sequence/channel commands have their own scope pass; seeing them here is the documented fallback
    // location and must not be applied twice.
    if ((command.section & (kMmlSectionSequence | kMmlSectionChannel)) != 0) continue;

    if (isNoteKind(command.kind)) {
      const int key = command.key;
      if (key < 0) {
        // No usable pitch: the collector records no site for it and the engine sounds nothing.
        ++stats.suppressedNotes;
        continue;
      }
      const N64ProgramUseSite* site =
          noteOrdinal < static_cast<int>(sites.size()) ? sites[static_cast<std::size_t>(noteOrdinal)]
                                                       : nullptr;
      ++noteOrdinal;
      if (key > 127) {
        // The source engine suppresses a note whose final key leaves the 0..0x7F register (docs/166 §4.6,
        // docs/165 §7.1); the ordinal was consumed so the remaining sites stay aligned.
        ++stats.suppressedNotes;
        continue;
      }
      // THE 0xA1 BAKE, before the note (and before the expression event) at the same tick.
      if (site != nullptr && bake != nullptr && bake->active() && site->useIndex >= 0 &&
          site->useIndex < static_cast<int>(bake->modelProgram.size())) {
        const int program = bake->modelProgram[static_cast<std::size_t>(site->useIndex)];
        if (program < 0) {
          ++stats.unresolvedProgramNotes;
        } else if (program != lastProgram) {
          track.events.push_back(makeControl(command.tick, 0xA1, Category::Control, "ProgramChange",
                                             {clampInt(program, 0, 127)}));
          lastProgram = program;
          ++stats.programChanges;
        }
      } else if (bake != nullptr && bake->active()) {
        ++stats.unresolvedProgramNotes;
      }
      // PERCUSSION PLAYS AT THE SAMPLE'S NATURAL PITCH (oracle finding 2026-11-10). The engine selects the
      // drum record with finalPitch but plays it through the record's own tuning: measured across 239 onsets
      // in the USF oracle the playback/storage ratio is 1.000 for drum indices 15/17/33. The model carries
      // the selected program in `lastProgram` (the 0xA1 bake above), so a percussion-program note's model
      // key is the source engine's pitch unity 39 - NOT the drum index. Emitting the index (the previous
      // behaviour) transposed each drum by (index - 39) semitones: measured -24/-22/-6/+11/+12/+21 for
      // indices 15/17/33/50/51/60, the "drums all sound wrong" half of the user's report.
      const int modelKey =
          lastProgram >= static_cast<int>(akseq::play::AkaoBank::kPercussionProgramBase) ? 39 : key;
      if (command.velocity >= 0) {
        ++stats.velocityBakedNotes;
        if (options.bakeVelocity) emitExpression(command.tick, bakedExpression(command.velocity));
      }
      // THE DELAY-0 NOTE'S DURATION (docs/166 §4.6, the round-2 audit's SFX fix): the engine derives a
      // delay-0 note's length from the sample itself, so when the bank resolved this note's program to a
      // sample the gate is that sample's PCM length in ticks (+2, the ladder margin the font-SFX fix
      // uses). Without the fact the model's minimum gate stands - which is what cut every SFX script and
      // every delay-0 music note short (measured: player_023 rounded 9 of 16 notes to the minimum).
      int gateTicks = std::max(1, command.gateTicks);
      if (command.gateTicks <= 0 && bake != nullptr && bake->active() && site != nullptr &&
          site->useIndex >= 0 && site->useIndex < static_cast<int>(bake->modelProgram.size())) {
        const auto fact = bake->sampleSeconds.find(bake->modelProgram[static_cast<std::size_t>(site->useIndex)]);
        if (fact != bake->sampleSeconds.end()) {
          const double ticksPerSecond = static_cast<double>(bpmAt(command.tick)) * 48.0 / 60.0;
          const int needed = static_cast<int>(std::ceil(fact->second * ticksPerSecond)) + 2;
          gateTicks = std::max(gateTicks, needed);
          ++stats.sampleDerivedGates;
        }
      }
      const GatePlan plan = planGate(gateTicks);
      if (plan.shortFall) ++stats.shortGates;
      const int pitchClass = ((modelKey % 12) + 12) % 12;
      Event note;
      note.tick = command.tick;
      note.opcode = static_cast<std::uint8_t>(pitchClass * 11 + clampInt(plan.noteIndex, 0, 10));
      note.category = Category::Note;
      note.mnemonic = "Note";
      note.key = modelKey;
      note.duration = std::max(plan.noteTicks, 1);
      note.deltaTime = std::max(plan.noteTicks, 1);
      note.operandBytes = 0;
      // THE SOURCE VELOCITY ALSO RIDES THE MODEL EVENT. The Player reads its note velocity from the operand
      // (0xA8/0xA9), so this field is not a second bake: it is the source fact the hub projector reads when the
      // driver did not carry a per-note side table (N64 bakes into Expression by default, docs/200 §200.5.1).
      if (command.velocity >= 0) note.velocity = clampInt(command.velocity, 1, 127);
      track.events.push_back(note);
      // THE VELOCITY GOES INTO EXACTLY ONE PLACE (docs/200 §200.5.1). The bake above writes the source velocity
      // into 0xA8 Expression because the canonical model has no per-note velocity; pushing it into the note lane as
      // well makes a Player that applies the lane (the n64 target sets `noteVelocityLane`) attenuate TWICE - the
      // expression value times (v/127)^2 - which measured 7-8 dB too quiet exactly where the sources velocity is
      // low. With the bake on, the lane stays neutral (-1 = no entry); with it off, the lane is the only carrier.
      track.noteVelocities.push_back(options.bakeVelocity ? -1 : command.velocity);
      ++track.notes;
      ++stats.notes;
      // THE PORTAMENTO GLIDE (seqplayer.c:951-1014, recorded above the switch): the note sounds from
      // `portamentoTargetNote` and ramps into its own pitch. The delta is exact on the model's basis -
      // target and note carry the SAME transpositions in the engine, so delta = operand-based target
      // minus the absolute key. Modes 1/3/5 start at the target (the 0xC0+A4 glide-in); modes 2/4 start
      // at the note and glide TO the target (a plain 0xA4 ramp, the old FF7 slide shape); mode 5 then
      // re-targets the previous note, which is what chains melodic runs.
      if (portamento.mode != 0) {
        const int baseMode = portamento.mode & 0x7F;
        const bool special = (portamento.mode & 0x80) != 0;
        const int delta = portamento.targetAbsolute - modelKey;
        if (delta != 0) {
          int lengthTicks = 1;
          if (special) {
            // layer->delay is the note command's own delay (command.value); the engine's glide is
            // delay*time*0x7F00/0x800000 ticks, tempo-free. A delay-0 note glides ~1 tick (the decomp's
            // delay==0 branch), which max(1, ..) reproduces.
            const double ticks =
                static_cast<double>(std::max(0, command.value)) * static_cast<double>(portamento.time) *
                32512.0 / 8388608.0;
            lengthTicks = clampInt(static_cast<int>(std::lround(ticks)), 1, 4096);
          } else {
            // speed = 0x20000/(time*ticksPerUpdate=3): ceil(32512/speed) audio updates at 180 Hz,
            // converted to model ticks at the tempo in force (48 ticks/beat).
            const long long updates = (97536LL * portamento.time + 131071LL) / 131072LL;
            lengthTicks = clampInt(
                static_cast<int>(std::lround(static_cast<double>(updates) * static_cast<double>(bpmAt(command.tick)) / 225.0)),
                1, 4096);
          }
          if (baseMode == 2 || baseMode == 4) {
            // Glide AWAY from the written note toward the target: a plain ramp from the note's own pitch.
            track.events.push_back(makeControl(command.tick, 0xA4, Category::Control, "PitchSlide",
                                               {static_cast<int>(lengthTicks & 0xFF),
                                                static_cast<int>(delta & 0xFF)}));
            ++stats.portamentoGlides;
          } else {
            track.glides.push_back(GlideSpan{command.tick, lengthTicks, delta});
          }
        }
        if (baseMode == 5) portamento.targetAbsolute = modelKey;  // the engine's own re-target
      }
      int tieTick = command.tick + note.duration;
      for (const int tieIndex : plan.tieIndexes) {
        Event tie;
        tie.tick = tieTick;
        tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
        tie.category = Category::Tie;
        tie.mnemonic = "Tie";
        tie.key = modelKey;
        tie.duration = ladderValue(tieIndex);
        tie.deltaTime = tie.duration;
        track.events.push_back(tie);
        ++stats.ties;
        tieTick += tie.duration;
      }
      continue;
    }

    switch (command.kind) {
      case MmlCommandKind::Legato:
        track.events.push_back(makeControl(command.tick, 0xD0, Category::Control, "LegatoOn", {}));
        ++stats.legatoEvents;
        break;
      case MmlCommandKind::LegatoOff:
        track.events.push_back(makeControl(command.tick, 0xD1, Category::Control, "LegatoOff", {}));
        ++stats.legatoEvents;
        break;
      case MmlCommandKind::LayerPan: {
        const int pan = clampInt(argAt(command, 0), 0, 127);
        if (pan != layerPan) {
          // The LAYER's pan register, not the note's pan: the blend with the channel's register (and the
          // stereo weight) is applied at finalisation - see `applyPanLaw`.
          track.layerPan.push_back(LayerPanPoint{command.tick, pan});
          layerPan = pan;
        }
        break;
      }
      case MmlCommandKind::Volume:
      case MmlCommandKind::ChangeVolume:
      case MmlCommandKind::VolumeScale:
        // A LAYER-level volume/volexp is a second multiplicand under a per-channel one the model's single
        // 0xA3 cannot hold separately (the format defines volexp for the CHANNEL context only,
        // seqplayer.c:1383); it is folded into the approximation ledger rather than shadowing the channel.
        ++stats.volumeApproximations;
        break;
      case MmlCommandKind::Transpose:
      case MmlCommandKind::Rtranspose:
        // Baked into every note key by the decoder; tracked here so the portamento target is baked on the
        // same basis (the engine adds the layer's transposition to portamentoTargetNote, seqplayer.c:798).
        if (command.kind == MmlCommandKind::Transpose) {
          layerTranspose = signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
        } else {
          layerTranspose += signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
        }
        ++stats.transposeEvents;
        break;
      case MmlCommandKind::Portamento:
        // THE LAYER PORTAMENTO ARM (seqplayer.c:795-810): mode, target, time (u8 when special, var
        // otherwise - command.value already resolved it). The target is baked absolute with the channel's
        // and the layer's transposition, exactly the engine's sum.
        portamento.mode = argAt(command, 0);
        portamento.targetAbsolute = argAt(command, 1) + channelTransposeAt(command.tick) + layerTranspose;
        portamento.time = command.value;
        ++stats.portamentoEvents;
        break;
      case MmlCommandKind::PortamentoOff:
        portamento.mode = 0;
        ++stats.portamentoEvents;
        break;
      case MmlCommandKind::Reverb:
      case MmlCommandKind::ReverbIndex:
        // A layer-level reverb is not a form the docs/166 command tables define for the layer context; count it
        // in the reverb gap ledger rather than inventing a track value.
        if (command.kind == MmlCommandKind::Reverb) ++stats.reverbSendEvents;
        else ++stats.reverbIndexSites;
        break;
      case MmlCommandKind::Bend:
      case MmlCommandKind::BendFine:
      case MmlCommandKind::FreqScale:
        // The pitch-bend carry's LAYER scope: OoT/MM's 0xCE layer bendfine (`layer->bend`, applied at note
        // time, seqplayer.c:840/:1033) is the only form the format defines here, but the case is general.
        // Recorded on THIS track's timeline; applyBendCarry merges it with the channel's.
        ++stats.pitchBendEvents;
        track.layerBends.push_back(BendPoint{command.tick, bendTargetSemitones(command.kind, command)});
        break;
      default:
        if (countNonCarried(command.kind, stats, unmapped)) break;
        if (countFlow(command.kind, stats)) break;
        if (isStructuralKind(command.kind)) break;
        ++stats.unmappedEvents;
        ++unmapped["unclassified layer command"];
        break;
    }
  }

  track.endTick = std::max(layer.endTick, lastTick + 1);
  return track;
}

// ---- the report ----------------------------------------------------------------------------------
//
// One deterministic English line per applicable fact, in the fixed order documented at the top of this file.
// A fact the source did not state is ABSENT (no line), per docs/167 §167.4's report contract.
int sequenceEndTick(const MmlSequence& mml) {
  int endTick = std::max(0, mml.endTick);
  for (const MmlChannel& channel : mml.channels) {
    endTick = std::max(endTick, channel.endTick);
    for (const MmlLayer& layer : channel.layers) endTick = std::max(endTick, layer.endTick);
  }
  return endTick;
}

double secondsAtTempo(const std::vector<MmlTempo>& tempo, int endTick) {
  if (endTick <= 0) return 0.0;
  double seconds = 0.0;
  if (tempo.empty()) {
    // The ABI's default tempo is 120 BPM (docs/166 §4.3); using it here is arithmetic on a stated default, not
    // a claim that the source wrote one.
    return static_cast<double>(endTick) / (120.0 * 48.0 / 60.0);
  }
  for (std::size_t i = 0; i < tempo.size(); ++i) {
    const int from = std::max(0, tempo[i].tick);
    const int to = i + 1 < tempo.size() ? std::max(from, tempo[i + 1].tick) : endTick;
    if (to <= from) continue;
    const double ticksPerSecond = static_cast<double>(std::max(1, tempo[i].bpm)) * 48.0 / 60.0;
    seconds += static_cast<double>(to - from) / ticksPerSecond;
  }
  return seconds;
}

std::string invalidLoopText(const N64ImportOptions& options) {
  return "loop: the caller-supplied loop window (start " + std::to_string(options.loopStartTick) + ", end " +
         std::to_string(options.loopEndTick) +
         ") is not usable (a start >= 0 with end > start is required); no 0xC8/0xC9/0xCA pair was emitted (G6)";
}

// HOW THE `program:` MAPPING LINE MUST READ. The canonical mapper emits no 0xA1 program changes in either
// entry point (that bake is docs/168 §168.6 N3's playback increment), but WHAT the caller should understand
// differs: sequence-only has no bank at all; a full set import may have one built (the uses are resolved, the
// bake is the next increment) or degraded (the bank path could not run - see the bank lines).
enum class ProgramLineMode : std::uint8_t { BankNotBuilt, BankBuilt, BankDegraded };

// The canonical-mapping report lines: tracks -> ... -> not-carried. Shared by the sequence-only report and the
// full-set report so the accounting (docs/167 §167.4) is written once. The ORDER is a contract: the tests pin
// the ordered set, and a deleted/reordered line fails there by index.
void appendMappingReport(const N64ImportOptions& options, ProgramLineMode programMode,
                         N64ImportStats& stats, const std::map<std::string, int>& unmapped) {
  const bool loopValid = options.loopStartTick >= 0 && options.loopEndTick > options.loopStartTick;
  const bool loopRequested = options.loopStartTick >= 0 || options.loopEndTick >= 0;
  if (stats.keptTracks == 0) {
    stats.note("tracks: no track carries a note; the model is empty");
  } else if (options.layerPolicy == N64ImportOptions::LayerPolicy::FirstLayerOnly) {
    std::string line = "tracks: FirstLayerOnly keeps one track per channel: " + std::to_string(stats.keptTracks) +
                       " track(s) from " + std::to_string(stats.sourceChannels) + " channel(s)";
    if (stats.droppedTracks > 0) {
      line += "; " + std::to_string(stats.droppedTracks) + " layer(s) and " +
              std::to_string(stats.droppedLayerNotes) + " note(s) were not carried (G12)";
    }
    stats.note(std::move(line));
  } else {
    std::string line = "tracks: Flatten maps each (channel, layer) with notes to its own model track: " +
                       std::to_string(stats.keptTracks) + " track(s) from " +
                       std::to_string(stats.sourceChannels) + " channel(s)";
    if (stats.droppedTracks > 0) {
      line += "; " + std::to_string(stats.droppedTracks) + " layer(s) and " +
              std::to_string(stats.droppedLayerNotes) + " note(s) were not carried (G12)";
    }
    stats.note(std::move(line));
  }

  if (stats.tempoEvents > 0) {
    stats.note("tempo: " + std::to_string(stats.tempoEvents) +
               " 0xE8 period event(s) from the source's BPM map (operand = round(BPM * 214.998204), the FF7 "
               "driver's own divisor; both grids are 48 ticks/beat, so no rescale)");
  }

  if (stats.callExpansions + stats.jumpsFollowed + stats.loopPasses > 0) {
    stats.note("control flow: " + std::to_string(stats.callExpansions) + " CALL(s), " +
               std::to_string(stats.jumpsFollowed) + " JUMP/branch(es) and " +
               std::to_string(stats.loopPasses) +
               " loop pass(es) expanded by the decoder (the model has no call/return or branch opcode)");
  }

  if (stats.velocityBakedNotes > 0) {
    if (options.bakeVelocity) {
      stats.note("velocity: " + std::to_string(stats.velocityBakedNotes) +
                 " source velocity field(s) baked into 0xA8 Expression (round(127 * (v/127)^2) at each note, "
                 "emitted on change; the canonical model has no per-note velocity - P1/G1) - " +
                 std::to_string(stats.expressionEvents) + " 0xA8 event(s) emitted");
    } else {
      stats.note("velocity: " + std::to_string(stats.velocityBakedNotes) +
                 " source velocity field(s) NOT baked (bakeVelocity=false); the canonical model has no "
                 "per-note velocity (P1/G1), so they are counted and the notes keep the track's current "
                 "Expression");
    }
  }

  if (stats.volumeEvents + stats.panEvents + stats.reverbSendEvents + stats.legatoEvents > 0) {
    stats.note("effects carried: volume " + std::to_string(stats.volumeEvents) +
               " (0xA3, master volume and UQ4.4 gain folded), pan " + std::to_string(stats.panEvents) +
               " (0xAA), reverb send " + std::to_string(stats.reverbSendEvents) + " (0xC2/0xC3/0xEA), legato " +
               std::to_string(stats.legatoEvents) + " (0xD0/0xD1)");
  }

  if (stats.reverbSendEvents > 0) {
    std::string line =
        "reverb: the source's per-channel send is carried; the N64 AL aux-bus algorithm and curve are not the "
        "PS1 preset network, so the character is the target's preset (G3/P3); the sequence header names preset " +
        std::to_string(clampInt(options.targetReverbType, 1, 6)) +
        " so the send can sound, and the user can change it in DSP Reverb";
    if (stats.reverbIndexSites > 0) {
      line += "; " + std::to_string(stats.reverbIndexSites) +
              " source reverb preset index site(s) have no model home (G3b)";
    }
    stats.note(std::move(line));
  } else if (stats.reverbIndexSites > 0) {
    stats.note("reverb: " + std::to_string(stats.reverbIndexSites) +
               " source reverb preset index site(s) have no model home, and the source states no send this "
               "increment could carry (G3b/P3)");
  }

  if (stats.priorityEvents > 0) {
    stats.note("priority: " + std::to_string(stats.priorityEvents) +
               " channel(s) state a note priority; carried into the hub priority lane "
               "(notePriority/releasePriority) for the N64 engine's note-pool allocation law (docs/200 §200.17)");
  }
  if (stats.pitchBendEvents > 0) {
    std::string line = "pitch offset: " + std::to_string(stats.pitchBendEvents) +
                       " bend/bendfine/freqscale command(s) carried as the model's persistent 0xC0 "
                       "Transpose + 0xD8 Tuning registers (the source's channel freqScale register: bend "
                       "2^(v/127), bendfine 2^(v/762), freqscale v/32768; a layer bendfine composes on top; " +
                       std::to_string(stats.bendCarryEvents) +
                       " model event(s); the D8 residual grid is 9.375 cents, worst rounding error 4.7 "
                       "cents - the G5/P5 fix, 2026-11-10 audit)";
    if (stats.bendClampEvents > 0) {
      line += "; " + std::to_string(stats.bendClampEvents) + " offset(s) clamped to the registers' range";
    }
    stats.note(std::move(line));
  }
  if (stats.vibratoEvents > 0) {
    std::string line =
        "vibrato: " + std::to_string(stats.vibratoEvents) + " vibrato command(s) carried as " +
        std::to_string(stats.vibratoEventsWritten) +
        " model event(s) (0xB4 Vibrato + 0xB5 VibratoDepth, the source's own operands) and projected at the "
        "N64 law: OoT/MM Audio_GetVibratoFreqScale (64-entry sine, d = 1 + depth/4096, 2400*log2(1 + "
        "byte/512) cents p-p at 179.5 tick-calls/s), SM64 get_vibrato_freq_scale (folded gVibratoCurve "
        "triangle, extent*(2^(p/127)-1), 240 calls/s); readable and editable in the Vibrato tab; the corpus "
        "uses only the default rate 0x800 and the depth byte, the whole command set "
        "(vibfreq/vibdepth/vibdelay/vibreset) is mapped";
    if (stats.vibratoRamps > 0) {
      line += "; " + std::to_string(stats.vibratoRamps) +
              " rate/depth gradient command(s) carried at their target value (the hub has no vibrato "
              "ramp lane)";
    }
    stats.note(std::move(line));
  }
  if (stats.adsrEvents > 0) {
    stats.note("envelope: " + std::to_string(stats.adsrEvents) +
               " envelope-select/release-rate/sustain site(s) deferred to the bank increment: the model's "
               "per-articulation ADSR is chosen from the instrument's envelope script by measured time "
               "(docs/167 §167.5.2) and that script lives in the soundfont (N2; P6/P8/G4b)");
  }
  if (stats.portamentoEvents > 0) {
    std::string line = "portamento: " + std::to_string(stats.portamentoEvents) + " command(s); " +
                       std::to_string(stats.portamentoGlides) +
                       " layer-scope glide(s) carried as per-note 0xC0+0xA4 ramps (the note sounds from "
                       "portamentoTargetNote and ramps into its own pitch, seqplayer.c:951-1014; special "
                       "mode = delay*time/258 ticks, non-special = ceil(0.744*time) updates at 180 Hz; the "
                       "ramp is linear where the engine's is the bend table's convex curve - endpoints "
                       "exact, shape approximated - the 2026-11-10 audit's SFX-rate fix)";
    if (stats.portamentoCutShort > 0) {
      line += "; " + std::to_string(stats.portamentoCutShort) +
              " glide(s) cut short by a channel bend on the same tick (the bend wins)";
    }
    stats.note(std::move(line));
  }
  if (stats.perNotePanEvents > 0) {
    // WHAT THIS CLASS IS NOW (2026-11-30). The pan POSITIONS are carried: the layer `notepan` register and
    // the channel `panweight` blend are composed by `applyPanLaw` into 0xAA events. What has no model home is
    // the AL stereo/headset PAN LAW the `effects`/`stereo` bits select (decomp playback.c Audio_InitSampleState:
    // `gStereoPanVolume`/`gHeadsetPanVolume` instead of `gDefaultPanVolume`, plus the "strong" side bits and
    // the headset Haas delay). The sequence states it, the model cannot say "use another law", so it is counted
    // here and named - never silently dropped.
    stats.note("stereo/headset pan law: " + std::to_string(stats.perNotePanEvents) +
               " `effects`/layer `stereo` site(s); the pan POSITIONS are carried as 0xAA (layer notepan blended "
               "with the channel pan at the sequence's panweight), but the AL stereo/headset gain law and its "
               "strong-side bits have no model home (G9)");
  }
  if (stats.randomEvents > 0) {
    stats.note("random/variation: " + std::to_string(stats.randomEvents) +
               " command(s) dropped; they are runtime properties, not byte functions (G10)");
  }
  if (stats.engineEvents > 0) {
    stats.note("engine IO: " + std::to_string(stats.engineEvents) +
               " sequence IO/message command(s) dropped; they trigger engine-side sound and are not a music "
               "lane (G11)");
  }
  if (stats.filterEvents > 0) {
    stats.note("filters: " + std::to_string(stats.filterEvents) +
               " filter command(s) dropped; the canonical model has no filter object (G13)");
  }
  if (stats.selfModifyingEvents > 0) {
    stats.note("self-modifying: " + std::to_string(stats.selfModifyingEvents) +
               " memory/table store or dynamic-call command(s) dropped; a statically expanded stream cannot "
               "carry them (G7)");
  }
  if (stats.volumeApproximations > 0) {
    stats.note("volume fade: " + std::to_string(stats.volumeApproximations) +
               " volume-mode/relative-volume command(s) folded into the absolute 0xA3 bake (the model's "
               "volume operand has no timer - G4b/P8)");
  }
  if (stats.volumeScaleEvents > 0) {
    stats.note("volume scale: " + std::to_string(stats.volumeScaleEvents) +
               " 0xE0 volexp/setvolscale command(s) carried as the fold's third volume multiplicand "
               "(channelVolume = volume * volumeScale * fadeVolume, value/128; seqplayer.c:1385 - counted "
               "only before the round-2 audit, which left every passage under a volexp at the wrong level)");
  }
  if (stats.transposeEvents > 0) {
    stats.note("transpose: " + std::to_string(stats.transposeEvents) +
               " transpose state command(s) baked into the note keys by the decoder; no 0xC0 is emitted (the "
               "key is already absolute)");
  }
  if (stats.programSites > 0) {
    switch (programMode) {
      case ProgramLineMode::BankNotBuilt:
        stats.note("program: " + std::to_string(stats.programSites) +
                   " channel(s) select an instrument/soundfont; the N64 bank is not built in this increment, so "
                   "no 0xA1 ProgramChange is emitted (N2)");
        break;
      case ProgramLineMode::BankBuilt:
        stats.note("program: " + std::to_string(stats.programSites) +
                   " channel(s) select an instrument/soundfont; " + std::to_string(stats.programChanges) +
                   " 0xA1 ProgramChange event(s) baked from the resolved uses (docs/167 §167.5.3); " +
                   std::to_string(stats.unresolvedProgramNotes) +
                   " note(s) had no resolved use and keep the track's previous program");
        break;
      case ProgramLineMode::BankDegraded:
        stats.note("program: " + std::to_string(stats.programSites) +
                   " channel(s) select an instrument/soundfont; the bank was not built (see the bank lines "
                   "above), so no 0xA1 ProgramChange is emitted and every note keeps the default program");
        break;
    }
  }
  if (stats.loops > 0) {
    const int passes = clampInt(options.loopPasses, 0, 0xFF);
    const std::string pair = passes > 0 ? "0xC9 LoopUntil(" + std::to_string(passes) + ")"
                                        : std::string("0xCA LoopAgain");
    stats.note("loop: the caller-supplied song-level loop at ticks " +
               std::to_string(options.loopStartTick) + ".." + std::to_string(options.loopEndTick) +
               " is written as a 0xC8 LoopStart plus " + pair + " pair on all " +
               std::to_string(stats.loops) +
               " track(s); the model loops per track and the source's per-channel loops are not reconstructed "
               "here (G6)");
  } else if (!loopValid && loopRequested) {
    stats.note(invalidLoopText(options));
  }
  if (stats.suppressedNotes > 0) {
    stats.note("suppressed: " + std::to_string(stats.suppressedNotes) +
               " note command(s) with a final key outside 0..127; the source engine mutes them by format law, "
               "so nothing is imported and they are only counted (P10)");
  }
  if (stats.shortGates > 0) {
    std::string line = "gates: " + std::to_string(stats.shortGates) +
                       " note gate(s) have no usable duration (a short-note form, or an OoT delay-0 note whose length is "
                       "sample-derived) or are shorter than the model's shortest note length; they were rounded up to "
                       "that length (the canonical note byte is a duration ladder)";
    if (stats.sampleDerivedGates > 0) {
      line += "; " + std::to_string(stats.sampleDerivedGates) +
              " delay-0 note(s) whose bank-resolved sample gave the gate the engine's own length instead "
              "(docs/166 §4.6: PCM frames / natural rate, +2 tick ladder margin)";
    }
    stats.note(std::move(line));
  }
  if (stats.unmappedEvents > 0) {
    std::string list;
    for (const auto& [name, count] : unmapped) {
      if (count <= 0) continue;
      if (!list.empty()) list += ", ";
      list += name + " x" + std::to_string(count);
    }
    if (list.empty()) list = "unclassified command x" + std::to_string(stats.unmappedEvents);
    stats.note("not carried (no canonical home): " + list);
  }
}

// THE SEQUENCE-ONLY REPORT (N1). Fixed order: source -> decode -> bank EMPTY -> the shared mapping lines.
void buildReport(const MmlSequence& mml, const N64ImportOptions& options, const std::string& abiName,
                 N64ImportStats& stats, const std::map<std::string, int>& unmapped) {
  stats.note("source: N64 MML (" + abiName + " ABI), sequence-only import: " +
             std::to_string(stats.sourceChannels) + " channel(s), " + std::to_string(stats.sourceLayers) +
             " layer(s), " + std::to_string(stats.sourceCommands) + " command(s), end tick " +
             std::to_string(std::max(0, mml.endTick)));

  for (const std::string& diagnostic : mml.diagnostics) stats.note("decode: " + diagnostic);

  stats.note("bank: EMPTY (sequence-only; the N64 soundfont/transcode step is a later increment) - the model "
             "carries no articulations, so this document has structure but sounds nothing");

  appendMappingReport(options, ProgramLineMode::BankNotBuilt, stats, unmapped);
}

// ===================================================================================================
// N1c — the FULL SET-IMAGE import: ABI detection, the bank path, the set report.
// ===================================================================================================

template <class T>
Result<T> okValue(T value) {
  Result<T> result;
  result.value = std::move(value);
  return result;
}

template <class T>
Result<T> failValue(Code code, std::string detail) {
  Result<T> result;
  result.error = Error{code, std::move(detail), 0};
  return result;
}

// ---- ABI detection from the set's claim and the descriptor tables' SHAPE (docs/167 §167.2.9) -----
enum class SetShape : std::uint8_t { Unknown, Sm64, Zelda64, Mixed };

bool isSm64DescriptorKind(N64DescriptorKind kind) noexcept {
  switch (kind) {
    case N64DescriptorKind::Sm64CtlTable:
    case N64DescriptorKind::Sm64TblTable:
    case N64DescriptorKind::Sm64SequenceTable:
    case N64DescriptorKind::Sm64BankSets: return true;
    default: break;
  }
  return false;
}

bool isZeldaDescriptorKind(N64DescriptorKind kind) noexcept {
  switch (kind) {
    case N64DescriptorKind::SoundfontTable:
    case N64DescriptorKind::SequenceTable:
    case N64DescriptorKind::SampleBankTable:
    case N64DescriptorKind::SequenceFontList: return true;
    default: break;
  }
  return false;
}

SetShape descriptorShape(const std::vector<N64DescriptorTable>& tables) noexcept {
  bool sm64 = false;
  bool zelda = false;
  for (const N64DescriptorTable& table : tables) {
    sm64 = sm64 || isSm64DescriptorKind(table.kind);
    zelda = zelda || isZeldaDescriptorKind(table.kind);
  }
  if (sm64 && zelda) return SetShape::Mixed;
  if (sm64) return SetShape::Sm64;
  if (zelda) return SetShape::Zelda64;
  return SetShape::Unknown;
}

const char* shapeName(SetShape shape) noexcept {
  switch (shape) {
    case SetShape::Sm64: return "SM64 (.ctl/.tbl)";
    case SetShape::Zelda64: return "Zelda64 (soundfont)";
    case SetShape::Mixed: return "mixed";
    case SetShape::Unknown: break;
  }
  return "unknown";
}

bool abiMatchesShape(MmlAbiId abi, SetShape shape) noexcept {
  if (shape == SetShape::Unknown) return true;
  if (shape == SetShape::Mixed) return false;
  if (shape == SetShape::Sm64) return abi == MmlAbiId::Sm64;
  return abi == MmlAbiId::Oot || abi == MmlAbiId::Mm;
}

struct SetAbiChoice {
  MmlAbiId abi = MmlAbiId::Unknown;
  std::string source;  // report text: where the resolved ABI came from
};

// The header's ABI-resolution rule. A claim that contradicts the tables is refused by name; a Zelda64-shaped set
// that names neither Oot nor Mm is refused too (the two ABIs are DIFFERENT tables, so the shape cannot choose).
Result<SetAbiChoice> resolveSetAbi(MmlAbiId callerClaim, MmlAbiId setHint,
                                   const std::vector<N64DescriptorTable>* tables) {
  const SetShape shape = tables == nullptr ? SetShape::Unknown : descriptorShape(*tables);
  if (shape == SetShape::Mixed) {
    return failValue<SetAbiChoice>(
        Code::CorruptHeader,
        "N64 set import: the AudioTables descriptor payload mixes SM64 and Zelda64 table kinds; no single ABI "
        "can import it");
  }
  const MmlAbiId claim = callerClaim != MmlAbiId::Unknown ? callerClaim : setHint;
  if (claim != MmlAbiId::Unknown) {
    if (!abiMatchesShape(claim, shape)) {
      return failValue<SetAbiChoice>(
          Code::UnsupportedValue,
          "N64 set import: the set names the " + std::string(abiIdName(claim)) +
              " ABI, but its descriptor tables are the " + std::string(shapeName(shape)) +
              " shape; the claim and the tables must agree");
    }
    SetAbiChoice choice;
    choice.abi = claim;
    choice.source = callerClaim != MmlAbiId::Unknown ? "the caller's override" : "the set image's hint";
    return okValue(std::move(choice));
  }
  if (shape == SetShape::Sm64) {
    SetAbiChoice choice;
    choice.abi = MmlAbiId::Sm64;
    choice.source = "the descriptor tables' SM64 shape";
    return okValue(std::move(choice));
  }
  if (shape == SetShape::Zelda64) {
    return failValue<SetAbiChoice>(
        Code::UnsupportedValue,
        "N64 set import: the descriptor tables are the Zelda64 shape but the set states neither Oot nor Mm; "
        "the two ABIs are different opcode tables, so the ABI is refused rather than guessed (supply "
        "N64ImportOptions::abi)");
  }
  return failValue<SetAbiChoice>(
      Code::UnsupportedValue,
      "N64 set import: the set image states no ABI (no abiHint and no AudioTables descriptor payload); supply "
      "N64ImportOptions::abi or a set built with its descriptors");
}

// ---- descriptor payload accessors -----------------------------------------------------------------
const N64DescriptorTable* findDescriptorTable(const std::vector<N64DescriptorTable>& tables,
                                              N64DescriptorKind kind) noexcept {
  for (const N64DescriptorTable& table : tables) {
    if (table.kind == kind) return &table;
  }
  return nullptr;
}

AudioTableEntry audioEntryOf(const N64DescriptorEntry& entry) noexcept {
  AudioTableEntry out;
  out.romAddr = entry.romAddr;
  out.size = entry.size;
  out.medium = entry.medium;
  out.cachePolicy = entry.cachePolicy;
  out.shortData1 = entry.shortData1;
  out.shortData2 = entry.shortData2;
  out.shortData3 = entry.shortData3;
  return out;
}

// Follow a zero-size (pointer) descriptor entry to the real one (docs/166 §3.3: the pointer chain is one hop in
// the retail tables; a cycle/dangling target is refused, never followed forever).
Result<int> resolveDescriptorIndex(std::span<const N64DescriptorEntry> entries, int index) {
  const int count = static_cast<int>(entries.size());
  for (int hop = 0; hop < 8; ++hop) {
    if (index < 0 || index >= count) {
      return failValue<int>(Code::CorruptHeader, "descriptor entry index " + std::to_string(index) +
                                                     " is outside the table's " + std::to_string(count) +
                                                     " entries");
    }
    const N64DescriptorEntry& entry = entries[static_cast<std::size_t>(index)];
    if (entry.size != 0) return okValue(index);
    const std::uint32_t target = entry.romAddr;
    if (target >= static_cast<std::uint32_t>(count)) {
      return failValue<int>(Code::CorruptHeader,
                            "descriptor pointer entry " + std::to_string(index) + " points to entry " +
                                std::to_string(target) + ", outside the table's " + std::to_string(count) +
                                " entries");
    }
    index = static_cast<int>(target);
  }
  return failValue<int>(Code::CorruptHeader, "descriptor pointer chain longer than 8 hops");
}

// gBankSetsData (docs/165 §0 fact 16, §2.4/§10.7): the AudioTables payload's Sm64BankSets aux is the raw blob -
// a u16 big-endian offset per sequence id from the blob start, then per sequence {u8 count; u8 bankIds[count]}
// with the ids in REVERSE JSON order (so `chan_setbank 0` selects the first listed bank). Returns the JSON-order
// list, which is what `collectSm64ProgramUses` indexes.
Result<std::vector<int>> sm64BankSetForSequence(std::span<const std::uint8_t> aux, int sequenceIndex,
                                                int sequenceCount, int bankCount) {
  if (sequenceCount <= 0) {
    return failValue<std::vector<int>>(Code::CorruptHeader,
                                       "the set names no sequence count to read the bank-set offsets with");
  }
  if (aux.size() < 2u * static_cast<std::size_t>(sequenceCount)) {
    return failValue<std::vector<int>>(
        Code::CorruptHeader, "the gBankSetsData aux is " + std::to_string(aux.size()) +
                                 " byte(s), shorter than the " + std::to_string(2 * sequenceCount) +
                                 "-byte offset table for " + std::to_string(sequenceCount) + " sequence(s)");
  }
  const std::size_t at = 2u * static_cast<std::size_t>(sequenceIndex);
  const std::uint32_t offset =
      (static_cast<std::uint32_t>(aux[at]) << 8) | static_cast<std::uint32_t>(aux[at + 1]);
  if (static_cast<std::uint64_t>(offset) + 1u > aux.size()) {
    return failValue<std::vector<int>>(Code::CorruptHeader,
                                       "the bank-set record offset " + std::to_string(offset) +
                                           " is past the gBankSetsData aux (" + std::to_string(aux.size()) +
                                           " bytes)");
  }
  const std::uint32_t count = aux[offset];
  if (count == 0 || static_cast<std::uint64_t>(offset) + 1u + count > aux.size() || count > 128u) {
    return failValue<std::vector<int>>(Code::CorruptHeader,
                                       "the bank-set record for sequence " + std::to_string(sequenceIndex) +
                                           " has " + std::to_string(count) + " bank id(s)");
  }
  if (bankCount <= 0) {
    return failValue<std::vector<int>>(Code::CorruptHeader,
                                       "the parsed SM64 bank set has no banks to resolve the bank set against");
  }
  std::vector<int> stored;
  stored.reserve(count);
  for (std::uint32_t k = 0; k < count; ++k) {
    const int id = aux[offset + 1u + k];
    if (id >= bankCount) {
      return failValue<std::vector<int>>(Code::CorruptHeader,
                                         "bank id " + std::to_string(id) + " in sequence " +
                                             std::to_string(sequenceIndex) + "'s bank set is not below the " +
                                             std::to_string(bankCount) + " parsed banks");
    }
    stored.push_back(id);
  }
  // JSON order is the reverse of the stored order (docs/165 §10.7).
  return okValue(std::vector<int>(stored.rbegin(), stored.rend()));
}

// gSequenceFontTable (docs/166 §3.4): the AudioTables payload's SequenceFontList aux is the raw blob - u16
// big-endian offsets, one per sequence id, then {u8 numFonts; u8 fontIds[numFonts]}. Returns the chosen
// sequence's font ids, which are soundfont-table entry indices.
Result<std::vector<int>> zeldaFontIdsForSequence(std::span<const std::uint8_t> aux, int sequenceIndex,
                                                 int sequenceCount, int fontCount) {
  if (aux.empty()) {
    return failValue<std::vector<int>>(
        Code::CorruptHeader,
        "the set's AudioTables payload carries no SequenceFontList aux, so the sequence's font list is unknown");
  }
  if (sequenceCount <= 0 ||
      aux.size() < 2u * static_cast<std::size_t>(sequenceCount)) {
    return failValue<std::vector<int>>(
        Code::CorruptHeader, "the SequenceFontList aux is " + std::to_string(aux.size()) +
                                 " byte(s), shorter than the offset table for " + std::to_string(sequenceCount) +
                                 " sequence(s)");
  }
  if (sequenceIndex < 0 || sequenceIndex >= sequenceCount) {
    return failValue<std::vector<int>>(
        Code::CorruptHeader, "sequence index " + std::to_string(sequenceIndex) +
                                 " is outside the " + std::to_string(sequenceCount) +
                                 "-entry SequenceFontList");
  }
  const std::size_t at = 2u * static_cast<std::size_t>(sequenceIndex);
  if (at + 1u >= aux.size()) {
    return failValue<std::vector<int>>(
        Code::CorruptHeader, "the SequenceFontList offset entry for sequence " +
                                 std::to_string(sequenceIndex) + " is past the aux end");
  }
  const std::uint32_t offset =
      (static_cast<std::uint32_t>(aux[at]) << 8) | static_cast<std::uint32_t>(aux[at + 1]);
  if (static_cast<std::uint64_t>(offset) + 1u > aux.size()) {
    return failValue<std::vector<int>>(Code::CorruptHeader,
                                       "the font-list record offset " + std::to_string(offset) +
                                           " is past the SequenceFontList aux (" + std::to_string(aux.size()) +
                                           " bytes)");
  }
  const std::uint32_t count = aux[offset];
  if (static_cast<std::uint64_t>(offset) + 1u + count > aux.size()) {
    return failValue<std::vector<int>>(Code::CorruptHeader,
                                       "the font-list record for sequence " + std::to_string(sequenceIndex) +
                                           " names " + std::to_string(count) + " id(s) past the aux end");
  }
  std::vector<int> ids;
  ids.reserve(count);
  for (std::uint32_t k = 0; k < count; ++k) {
    const int id = aux[offset + 1u + k];
    if (id >= fontCount) {
      return failValue<std::vector<int>>(Code::CorruptHeader, "font id " + std::to_string(id) + " for sequence " +
                                                                  std::to_string(sequenceIndex) + " is outside "
                                                                  "the soundfont table's " +
                                                                  std::to_string(fontCount) + " entries");
    }
    ids.push_back(id);
  }
  return okValue(std::move(ids));
}

// ---- the bank phase --------------------------------------------------------------------------------
struct BankPhase {
  std::vector<std::string> lines;  // complete report lines, all beginning "bank: "
  std::string label;               // the result's bankLabel
  ProgramLineMode programMode = ProgramLineMode::BankDegraded;
  N64ProgramBakePlan bake;         // non-empty when a bank was built: the 0xA1 bake's input
};

struct SetImportContext {
  const N64SetImage& set;
  const std::vector<N64DescriptorTable>* tables = nullptr;
  const MmlSequence& mml;
  const MmlAbi& abi;
  const N64ImportOptions& options;
  int sequenceIndex = 0;
  int bankSequenceId = 0;
  // The report line that says HOW `bankSequenceId` was obtained, when the set image itself had to answer it
  // (the wire format carries no blob names - see `recoverZeldaBankSequenceId`). Empty when a blob name said it.
  std::string bankSequenceIdNote;
  std::string sequenceLabel;  // for the bank's over-budget/report lines
  N64Import& out;
  BankPhase phase;
};

void fillBankRowsFromBuild(const N64BankBuild& build, N64Import& out) {
  N64ImportStats& stats = out.stats;
  out.bank = build.bank;
  // THE NATIVE MATERIAL travels WITH THE BANK: the same decoded PCM the transcode consumed, parallel to the rows.
  out.nativeBank.samples = build.nativeSamples;
  out.samples = build.samples;
  out.instrumentRows = build.rows;
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (std::size_t i = 0; i < build.samples.size(); ++i) {
    const int program = build.samples[i].modelProgram;
    if (program < 0 || static_cast<std::size_t>(program) >= out.programArtIds.size()) continue;
    if (out.programArtIds[static_cast<std::size_t>(program)] < 0) {
      out.programArtIds[static_cast<std::size_t>(program)] = static_cast<int>(i);
    }
  }
  out.hasBank = true;
  stats.bankBuilt = true;
  stats.bankArticulations = static_cast<int>(out.bank.articulations.size());
  stats.bankUsesResolved = build.usesResolved;
  stats.bankUsesUnresolved = build.usesUnresolved;
  stats.bankSamples = build.samplesTranscoded;
  stats.bankSourceSampleBytes = static_cast<int>(build.sourceSampleBytes);
  stats.bankEncodedSampleBytes = static_cast<int>(build.encodedSampleBytes);
  stats.bankLoopedSamples = build.loopedSamples;
  stats.bankLoopFitSamples = build.loopFitSamples;
  stats.bankLoopDroppedSamples = build.loopDroppedSamples;
  stats.bankEnvelopeSaturated = build.envelopeSaturated;
  stats.bankFitsAram = build.fitsAram;
  stats.bankWorstSnrDb = build.worstSnrDb;
  stats.bankWorstSnrCappedAt100 = build.worstSnrCappedAt100;
  stats.bankWorstLoopCents = build.worstLoopCents;
}

std::string plusMinusBytes(bool fits) { return fits ? "fits the ARAM window" : "OVER BUDGET"; }

// The merged report's SNR text: "n/a" when nothing was measured, ">100 dB" for the capped sentinel (the raw
// field's 0.0 would read as a broken sample), and the rounded dB figure otherwise.
std::string snrTextForStats(const N64ImportStats& stats) {
  if (stats.bankSamples <= 0) return "n/a";
  if (stats.bankWorstSnrCappedAt100) return ">100 dB";
  return std::to_string(static_cast<int>(std::lround(stats.bankWorstSnrDb))) + " dB";
}

// SM64 (`Sm64Ctl`): sound_data.ctl = the set's Soundfont blob, sound_data.tbl = its SampleBank blob; parse the
// ALSeqFile banks, decode the sequence's bank set from the set's descriptors, collect the program uses and
// transcoded the PS1 bank (docs/167 §167.2.5/§167.5; docs/168 N2b is the landed implementation).
void sm64BankPhase(SetImportContext& ctx) {
  N64ImportStats& stats = ctx.out.stats;
  BankPhase& phase = ctx.phase;
  stats.bankBuildAttempted = true;

  const std::span<const std::uint8_t> ctl = ctx.set.blob(N64BlobKind::Soundfont, 0);
  const std::span<const std::uint8_t> tbl = ctx.set.blob(N64BlobKind::SampleBank, 0);
  if (ctl.empty() || tbl.empty()) {
    phase.label = "N64 SM64 bank (EMPTY: the set carries no sound_data.ctl/.tbl blobs)";
    phase.lines.push_back(
        "bank: EMPTY (the SM64 bank model needs a Soundfont blob = sound_data.ctl and a SampleBank blob = "
        "sound_data.tbl; this set carries " +
        std::string(ctl.empty() ? "no .ctl" : "a .ctl") + " and " +
        std::string(tbl.empty() ? "no .tbl" : "a .tbl") +
        ", so no bank could be built; the sequence's model still imported - N2b)");
    phase.programMode = ProgramLineMode::BankDegraded;
    return;
  }
  const auto parsed = parseSm64BankSet(ctl, tbl);
  if (!parsed.ok()) {
    phase.label = "N64 SM64 bank (EMPTY: the .ctl/.tbl blobs could not be parsed)";
    phase.lines.push_back("bank: EMPTY (the set's SM64 bank blobs could not be parsed: " +
                          std::string(base::codeName(parsed.error.code)) + ": " + parsed.error.detail +
                          "; the sequence's model still imported - N2b)");
    phase.programMode = ProgramLineMode::BankDegraded;
    return;
  }
  SoundfontSet soundfonts = *parsed;
  stats.bankRecords = static_cast<int>(soundfonts.sm64.banks.size());
  phase.lines.push_back("bank: SM64 .ctl/.tbl: " + std::to_string(stats.bankRecords) +
                        " ALSeqFile bank record(s) parsed");

  // THE SEQUENCE'S BANK SET. The descriptor payload's Sm64BankSets aux is the raw gBankSetsData; its offset
  // table has one entry per SEQUENCE, so it is only usable when the descriptor's sequence-table count agrees
  // with the set's Sequence blobs (the indices must line up). Otherwise the collector's documented fallback is
  // used and the reason is named (never a silent guess).
  std::vector<int> bankSet;
  std::string bankSetNote;
  const N64DescriptorTable* bankSetsTable =
      ctx.tables == nullptr ? nullptr : findDescriptorTable(*ctx.tables, N64DescriptorKind::Sm64BankSets);
  const N64DescriptorTable* sequenceTable =
      ctx.tables == nullptr ? nullptr : findDescriptorTable(*ctx.tables, N64DescriptorKind::Sm64SequenceTable);
  const int setSequences = static_cast<int>(ctx.set.blobCount(N64BlobKind::Sequence));
  if (bankSetsTable == nullptr) {
    bankSetNote = "no Sm64BankSets aux in the set's AudioTables payload";
  } else if (sequenceTable != nullptr &&
             static_cast<int>(sequenceTable->entries.size()) != setSequences) {
    bankSetNote = "the descriptor's sequence table has " + std::to_string(sequenceTable->entries.size()) +
                  " entries but the set carries " + std::to_string(setSequences) +
                  " Sequence blob(s), so the indices cannot be aligned";
  } else {
    const int sequenceCount =
        sequenceTable != nullptr ? static_cast<int>(sequenceTable->entries.size()) : setSequences;
    const auto ids = sm64BankSetForSequence(bankSetsTable->aux, ctx.sequenceIndex, sequenceCount,
                                            stats.bankRecords);
    if (ids.ok()) {
      bankSet = ids.value;
      std::string list;
      for (const int id : bankSet) {
        if (!list.empty()) list += ",";
        list += std::to_string(id);
      }
      bankSetNote = "gBankSetsData bank set [" + list + "]";
    } else {
      bankSetNote = "the gBankSetsData bank set could not be decoded (" +
                    std::string(base::codeName(ids.error.code)) + ": " + ids.error.detail + ")";
    }
  }
  N64ProgramUseList uses = collectSm64ProgramUses(ctx.mml, ctx.abi, bankSet);
  stats.bankUses = static_cast<int>(uses.uses.size());
  phase.lines.push_back("bank: program uses: " + std::to_string(uses.uses.size()) + " unique use(s) (" +
                        std::to_string(uses.usesDeduped) + " deduped, " +
                        std::to_string(uses.unresolvedOperands) + " unresolved operand(s)); " + bankSetNote);
  for (const std::string& diagnostic : uses.diagnostics) phase.lines.push_back("bank: " + diagnostic);

  N64BankOptions bankOptions = ctx.options.bank;
  if (bankOptions.songLabel.empty()) bankOptions.songLabel = ctx.sequenceLabel;
  Result<N64BankBuild> built = buildN64Bank(soundfonts, uses.uses, bankOptions);
  if (!built.ok()) {
    phase.label = "N64 SM64 bank (EMPTY: the transcode refused)";
    phase.lines.push_back("bank: EMPTY (the SM64 bank build refused: " +
                          std::string(base::codeName(built.error.code)) + ": " + built.error.detail +
                          "; the sequence's model still imported - N2b)");
    for (const std::string& diagnostic : built.value.diagnostics) {
      phase.lines.push_back("bank: " + diagnostic);
    }
    phase.programMode = ProgramLineMode::BankDegraded;
    return;
  }
  const N64BankBuild& build = built.value;
  fillBankRowsFromBuild(build, ctx.out);
  // THE 0xA1 BAKE'S INPUT (docs/167 §167.5.3): the walk's per-note sites and the program operand each use
  // became. The mapper consumes this while it walks the same notes (see mapLayerTrack), so the model gets one
  // ProgramChange per program change, key splits and drums included.
  phase.bake.sites = std::move(uses.sites);
  phase.bake.modelProgram = build.modelProgram;
  fillBakeSampleSeconds(build, phase.bake);
  phase.label = "N64 SM64 bank (" + std::to_string(stats.bankRecords) + " bank record(s), " +
                std::to_string(stats.bankArticulations) + " articulation(s), " +
                std::to_string(stats.bankSamples) + " sample(s))";
  phase.lines.push_back(
      "bank: transcode: " + std::to_string(stats.bankUsesResolved) + " of " +
      std::to_string(stats.bankUses) + " program use(s) resolved to " +
      std::to_string(stats.bankArticulations) + " articulation(s) from " + std::to_string(stats.bankSamples) +
      " transcoded sample payload(s) (" + std::to_string(stats.bankSourceSampleBytes) + " source -> " +
      std::to_string(stats.bankEncodedSampleBytes) + " PSX-ADPCM bytes); ARAM " +
      plusMinusBytes(stats.bankFitsAram) + "; worst SNR " + snrTextForStats(stats) + "; worst loop/tuning " +
      std::to_string(stats.bankWorstLoopCents) + " cent" +
      (stats.bankLoopFitSamples > 0
           ? "; loop fallback " + std::to_string(stats.bankLoopFitSamples) + " row(s)"
           : std::string()) +
      (stats.bankLoopDroppedSamples > 0
           ? "; loop dropped " + std::to_string(stats.bankLoopDroppedSamples) + " row(s)"
           : std::string()));
  for (const std::string& diagnostic : soundfonts.diagnostics) phase.lines.push_back("bank: " + diagnostic);
  for (const std::string& diagnostic : build.diagnostics) phase.lines.push_back("bank: " + diagnostic);
  phase.programMode = ProgramLineMode::BankBuilt;
}

// ZELDA64 (`OotSoundfont`): the OotSoundfont twin of `sm64BankPhase` (docs/167 §167.2.5/§167.5). The report's
// first half parses the sequence's font list and the referenced soundfonts/spans by name; the BUILD then goes
// through the tested whole-set parser (`parseZelda64BankSet`: per-font slot maps + EnvelopePoint lists +
// AudioTables records + Audiotable bytes), the Zelda64 program-use collector, and the shared transcode. Any
// parse/build fault is a DEGRADED value with the model intact and the reason NAMED - never a silent empty bank.
void zeldaBankPhase(SetImportContext& ctx) {
  N64ImportStats& stats = ctx.out.stats;
  BankPhase& phase = ctx.phase;
  stats.bankBuildAttempted = true;
  phase.programMode = ProgramLineMode::BankDegraded;

  if (ctx.tables == nullptr) {
    phase.label = "N64 Zelda64 bank (EMPTY: the set carries no AudioTables descriptor payload)";
    phase.lines.push_back(
        "bank: EMPTY (degraded: the set carries no AudioTables descriptor payload, so the Zelda64 soundfonts "
        "cannot be resolved; the sequence's model still imported - N2b)");
    return;
  }
  const N64DescriptorTable* soundfontTable =
      findDescriptorTable(*ctx.tables, N64DescriptorKind::SoundfontTable);
  const N64DescriptorTable* sampleBankTable =
      findDescriptorTable(*ctx.tables, N64DescriptorKind::SampleBankTable);
  const N64DescriptorTable* fontList =
      findDescriptorTable(*ctx.tables, N64DescriptorKind::SequenceFontList);
  const N64DescriptorTable* sequenceTable =
      findDescriptorTable(*ctx.tables, N64DescriptorKind::SequenceTable);
  const std::span<const std::uint8_t> soundfontBlob = ctx.set.blob(N64BlobKind::Soundfont, 0);
  const std::span<const std::uint8_t> sampleBankBlob = ctx.set.blob(N64BlobKind::SampleBank, 0);
  if (soundfontTable == nullptr || soundfontBlob.empty()) {
    phase.label = "N64 Zelda64 bank (EMPTY: the set carries no soundfont to parse)";
    phase.lines.push_back(
        "bank: EMPTY (degraded: the Zelda64 bank model needs a SoundfontTable descriptor and a Soundfont blob "
        "(the Audiobank segment); this set carries " +
        std::string(soundfontTable == nullptr ? "no table" : "a table") + " and " +
        std::string(soundfontBlob.empty() ? "no blob" : "a blob") +
        "; the sequence's model still imported - N2b)");
    return;
  }
  if (sampleBankTable == nullptr || sampleBankBlob.empty()) {
    phase.label = "N64 Zelda64 bank (EMPTY: the set carries no sample bank to resolve samples against)";
    phase.lines.push_back(
        "bank: EMPTY (degraded: the Zelda64 bank model needs a SampleBankTable descriptor and a SampleBank blob "
        "(the Audiotable segment); this set carries " +
        std::string(sampleBankTable == nullptr ? "no table" : "a table") + " and " +
        std::string(sampleBankBlob.empty() ? "no blob" : "a blob") +
        "; the sequence's model still imported - N2b)");
    return;
  }

  // ---- the sequence's font list (docs/166 §3.4) ---------------------------------------------------
  std::vector<int> fontIds;
  std::string fontListNote;
  if (fontList == nullptr || fontList->aux.empty()) {
    fontListNote = "the set's AudioTables payload carries no SequenceFontList aux, so the sequence's font list "
                   "is unknown";
  } else {
    const int sequenceCount =
        sequenceTable != nullptr ? static_cast<int>(sequenceTable->entries.size())
                                 : static_cast<int>(ctx.set.blobCount(N64BlobKind::Sequence));
    int fontSeqId = ctx.bankSequenceId;
    if ((fontSeqId < 0 || fontSeqId >= sequenceCount) && ctx.sequenceIndex >= 0 &&
        ctx.sequenceIndex < sequenceCount) {
      fontSeqId = ctx.sequenceIndex;
    }
    const auto ids = zeldaFontIdsForSequence(fontList->aux, fontSeqId, sequenceCount,
                                             static_cast<int>(soundfontTable->entries.size()));
    if (ids.ok()) {
      fontIds = ids.value;
    } else {
      fontListNote = "the sequence's font list could not be read (" +
                     std::string(base::codeName(ids.error.code)) + ": " + ids.error.detail + ")";
    }
  }

  // ---- parse the referenced soundfonts and resolve every sample span -------------------------------
  AudioTables audioTables;  // the n64_soundfont shape resolveSampleSpan needs (converted below)
  audioTables.soundFontTable.entries.reserve(soundfontTable->entries.size());
  for (const N64DescriptorEntry& entry : soundfontTable->entries) {
    audioTables.soundFontTable.entries.push_back(audioEntryOf(entry));
  }
  audioTables.sampleBankTable.entries.reserve(sampleBankTable->entries.size());
  for (const N64DescriptorEntry& entry : sampleBankTable->entries) {
    audioTables.sampleBankTable.entries.push_back(audioEntryOf(entry));
  }
  std::vector<Soundfont> fonts;
  std::vector<std::string> parseNotes;
  int samplesResolved = 0;
  int samplesRefused = 0;
  int instruments = 0;
  int drums = 0;
  for (const int fontId : fontIds) {
    const auto resolvedIndex = resolveDescriptorIndex(soundfontTable->entries, fontId);
    if (!resolvedIndex.ok()) {
      parseNotes.push_back("font " + std::to_string(fontId) + ": " + resolvedIndex.error.detail);
      continue;
    }
    const N64DescriptorEntry& entry = soundfontTable->entries[static_cast<std::size_t>(resolvedIndex.value)];
    const SoundfontDescriptor descriptor = describeSoundfont(audioEntryOf(entry), resolvedIndex.value);
    if (descriptor.segmentOffset > soundfontBlob.size() ||
        descriptor.segmentSize > soundfontBlob.size() - descriptor.segmentOffset) {
      parseNotes.push_back("font " + std::to_string(fontId) + ": the descriptor's segment [" +
                           std::to_string(descriptor.segmentOffset) + ", +" +
                           std::to_string(descriptor.segmentSize) + ") leaves the " +
                           std::to_string(soundfontBlob.size()) + "-byte Audiobank blob");
      continue;
    }
    const auto parsedFont =
        parseSoundfont(soundfontBlob.subspan(descriptor.segmentOffset, descriptor.segmentSize), descriptor);
    if (!parsedFont.ok()) {
      parseNotes.push_back("font " + std::to_string(fontId) + ": " +
                           std::string(base::codeName(parsedFont.error.code)) + ": " + parsedFont.error.detail);
      continue;
    }
    Soundfont font = *parsedFont;
    instruments += static_cast<int>(font.instruments.size());
    drums += static_cast<int>(font.drums.size());
    for (const SoundfontSample& sample : font.samples) {
      const auto span = resolveSampleSpan(sample, descriptor, audioTables, sampleBankBlob);
      if (span.ok()) {
        ++samplesResolved;
      } else {
        ++samplesRefused;
        if (parseNotes.size() < 8) {
          parseNotes.push_back("font " + std::to_string(fontId) + " sample " +
                               std::to_string(sample.sampleOffset) + ": " +
                               std::string(base::codeName(span.error.code)) + ": " + span.error.detail);
        }
      }
    }
    fonts.push_back(std::move(font));
  }
  stats.bankRecords = static_cast<int>(fonts.size());
  stats.zeldaFonts = static_cast<int>(fonts.size());
  stats.zeldaSamplesResolved = samplesResolved;
  stats.zeldaSamplesRefused = samplesRefused;
  phase.lines.push_back("bank: Zelda64 set: " + std::to_string(fontIds.size()) +
                        " soundfont(s) referenced by the sequence's font list; " + std::to_string(fonts.size()) +
                        " parsed (" + std::to_string(instruments) + " instrument(s), " +
                        std::to_string(drums) + " drum(s)); " + std::to_string(samplesResolved) +
                        " sample payload span(s) resolved, " + std::to_string(samplesRefused) + " refused; " +
                        std::to_string(sampleBankBlob.size()) + " sample-bank byte(s)");
  // HOW the font list's sequence id was obtained. A named blob is silent (the name IS the answer); the byte
  // route the driver uses has no names, so the recovered-id line is the proof this import read the song's own
  // font list and not a neighbouring sequence's.
  if (!ctx.bankSequenceIdNote.empty()) phase.lines.push_back("bank: " + ctx.bankSequenceIdNote);
  if (!fontListNote.empty()) phase.lines.push_back("bank: " + fontListNote);
  for (const std::string& note : parseNotes) phase.lines.push_back("bank: " + note);

  // ---- THE BUILD: the tested whole-set parser -> the Zelda64 use collector -> the shared transcode -------
  //
  // The loop above is the REPORT's parse (font list, counts, sample-span refusals). The transcode's contract
  // takes the whole `SoundfontSet` - per-font slot maps, EnvelopePoint lists, the AudioTables records and the
  // Audiotable bytes - and `parseZelda64BankSet` is the parser that produces exactly that shape (the same one
  // the extracted/ROM route exposes, docs/168 N2b). Re-parse through it rather than reconstructing its four
  // halves here, so the bank can never be built from a different interpretation than a test's.
  auto fullParse = parseZelda64BankSet(ctx.set, ctx.bankSequenceId);
  if (!fullParse.ok()) {
    phase.label = "N64 Zelda64 bank (EMPTY: the set's Audiobank/Audiotable could not be parsed)";
    phase.lines.push_back(
        "bank: EMPTY (degraded: the Zelda64 whole-set parse refused - " +
        std::string(base::codeName(fullParse.error.code)) + ": " + fullParse.error.detail +
        "; the sequence's canonical model is complete and imported - N2b)");
    phase.programMode = ProgramLineMode::BankDegraded;
    return;
  }
  SoundfontSet soundfonts = std::move(fullParse.value);
  // THE SEQUENCE'S USES (docs/166 §7.4): the channel `font` operand maps REVERSED through the sequence's
  // gSequenceFontTable list, and the layer operand classifies instrument / SFX list / drums / synthetic wave.
  // The collector is the N1 -> N2 hand-off, so an unresolved operand is counted and named, not guessed.
  N64ProgramUseList uses = collectZelda64ProgramUses(ctx.mml, ctx.abi, soundfonts.sequenceFontList);
  stats.bankUses = static_cast<int>(uses.uses.size());
  std::string fontListText;
  for (const int fontId : soundfonts.sequenceFontList) {
    if (!fontListText.empty()) fontListText += ",";
    fontListText += std::to_string(fontId);
  }
  phase.lines.push_back("bank: program uses: " + std::to_string(uses.uses.size()) + " unique use(s) (" +
                        std::to_string(uses.usesDeduped) + " deduped, " +
                        std::to_string(uses.unresolvedOperands) + " unresolved operand(s)); sequence font list [" +
                        fontListText + "]");
  for (const std::string& diagnostic : uses.diagnostics) phase.lines.push_back("bank: " + diagnostic);

  N64BankOptions bankOptions = ctx.options.bank;
  if (bankOptions.songLabel.empty()) bankOptions.songLabel = ctx.sequenceLabel;
  Result<N64BankBuild> built = buildN64Bank(soundfonts, uses.uses, bankOptions);
  if (built.ok() && !built.value.bank.articulations.empty()) {
    fillBankRowsFromBuild(built.value, ctx.out);
    // THE 0xA1 BAKE'S INPUT for the Zelda64 model (docs/167 §167.5.3): same hand-off as the SM64 path.
    phase.bake.sites = std::move(uses.sites);
    phase.bake.modelProgram = built.value.modelProgram;
    fillBakeSampleSeconds(built.value, phase.bake);
    phase.label = "N64 Zelda64 bank (" + std::to_string(stats.bankRecords) + " soundfont(s), " +
                  std::to_string(stats.bankArticulations) + " articulation(s), " +
                  std::to_string(stats.bankSamples) + " sample(s))";
    phase.lines.push_back(
        "bank: transcode: " + std::to_string(stats.bankUsesResolved) + " of " +
        std::to_string(stats.bankUses) + " program use(s) resolved to " +
        std::to_string(stats.bankArticulations) + " articulation(s) from " +
        std::to_string(stats.bankSamples) + " transcoded sample payload(s) (" +
        std::to_string(stats.bankSourceSampleBytes) + " source -> " +
        std::to_string(stats.bankEncodedSampleBytes) + " PSX-ADPCM bytes); ARAM " +
        plusMinusBytes(stats.bankFitsAram) + "; worst SNR " + snrTextForStats(stats) + "; worst loop/tuning " +
        std::to_string(stats.bankWorstLoopCents) + " cent" +
        (stats.bankLoopFitSamples > 0
             ? "; loop fallback " + std::to_string(stats.bankLoopFitSamples) + " row(s)"
             : std::string()) +
        (stats.bankLoopDroppedSamples > 0
             ? "; loop dropped " + std::to_string(stats.bankLoopDroppedSamples) + " row(s)"
             : std::string()));
    for (const std::string& diagnostic : soundfonts.diagnostics) phase.lines.push_back("bank: " + diagnostic);
    for (const std::string& diagnostic : built.value.diagnostics) phase.lines.push_back("bank: " + diagnostic);
    phase.programMode = ProgramLineMode::BankBuilt;
    return;
  }
  const std::string why =
      built.ok() ? "the builder returned an empty bank (no program use resolved to a decodable sample)"
                 : std::string(base::codeName(built.error.code)) + ": " + built.error.detail;
  phase.label = "N64 Zelda64 bank (EMPTY: the OotSoundfont transcode refused)";
  phase.lines.push_back(
      "bank: EMPTY (degraded: the Zelda64 bank build refused - " + why +
      "; the sequence's canonical model is complete and imported - N2b)");
  for (const std::string& diagnostic : built.value.diagnostics) phase.lines.push_back("bank: " + diagnostic);
  phase.programMode = ProgramLineMode::BankDegraded;
}

// ---- the full-set report --------------------------------------------------------------------------
// Fixed order: set -> abi -> sequence -> decode diagnostics -> decode census -> bank lines -> the mapping lines.
void buildSetReport(const N64SetImage& set, const MmlSequence& mml, const N64ImportOptions& options,
                    MmlAbiId abiId, const std::string& abiName, const std::string& abiSource,
                    int sequenceIndex, const std::string& sequenceName, int sequenceBytes,
                    const BankPhase& phase, N64ImportStats& stats,
                    const std::map<std::string, int>& unmapped) {
  const std::string sourceName = set.sourceName.empty() ? std::string("N64 set image") : set.sourceName;
  stats.note("set: " + sourceName + "; " + std::to_string(set.blobs.size()) + " blob(s): AudioTables x" +
             std::to_string(set.blobCount(N64BlobKind::AudioTables)) + ", Sequence x" +
             std::to_string(set.blobCount(N64BlobKind::Sequence)) + ", Soundfont x" +
             std::to_string(set.blobCount(N64BlobKind::Soundfont)) + ", SampleBank x" +
             std::to_string(set.blobCount(N64BlobKind::SampleBank)) + ", SfxTable x" +
             std::to_string(set.blobCount(N64BlobKind::SfxTable)) + ", EngineTable x" +
             std::to_string(set.blobCount(N64BlobKind::EngineTable)));
  stats.note("abi: " + abiName + " (from " + abiSource + ")");
  std::string sequenceLine = "sequence: blob " + std::to_string(sequenceIndex);
  if (!sequenceName.empty()) sequenceLine += " '" + sequenceName + "'";
  sequenceLine += " (" + std::to_string(sequenceBytes) + " byte(s))";
  stats.note(std::move(sequenceLine));
  for (const std::string& diagnostic : mml.diagnostics) stats.note("decode: " + diagnostic);
  stats.note("decode: " + std::to_string(stats.decode.commands) + " command(s), " +
             std::to_string(stats.decode.notes) + " note(s), " + std::to_string(stats.decode.callExpansions) +
             " call expansion(s), " + std::to_string(stats.decode.loopPasses) + " loop pass(es), " +
             std::to_string(stats.decode.jumpsFollowed) + " jump(s), " +
             std::to_string(stats.decode.unknownCommands) + " unknown command(s), " +
             std::to_string(stats.decode.truncatedReads) + " truncated read(s), " +
             std::to_string(stats.decode.depthRefusals) + " depth refusal(s)");
  for (const std::string& line : phase.lines) stats.note(line);
  (void)abiId;
  appendMappingReport(options, phase.programMode, stats, unmapped);
}

[[nodiscard]] Result<N64Import> fail(Code code, std::string detail) {
  Result<N64Import> result;
  result.error = Error{code, std::move(detail), 0};
  return result;
}

// The final event order within a tick: a tempo change and meter precede every other event; a loop start precedes its
// body; a loop end precedes the terminator; End is last. (The NDS importer's ordering, restated because the
// model's playback applies same-tick events in list order.)
int eventRank(std::uint8_t opcode) noexcept {
  switch (opcode) {
    case 0xFD:
    case 0xFE: return 0;
    case 0xE8: return 1;
    case 0xC8: return 2;
    case 0xC9:
    case 0xCA: return 3;
    case 0xA0: return 9;
    default: return 4;
  }
}

}  // namespace

void N64ImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

// THE DELAY-0 NOTE'S SAMPLE FACTS, per model program (see n64_import.h): the transcoded PCM length in
// seconds at the rate the model actually PLAYS the row. A program the bank did not resolve has no entry and
// the note keeps the model's minimum gate, named as before in the gates report line.
//
// THE DIVISOR IS THE PLAYBACK RATE, NOT THE 32000 Hz STORAGE BASE. `pcmSamples` is the encoded frame count;
// the model consumes it at `articulation.storedRateHz`, which is the encoded rate times the TunedSample
// tuning - the Player's key-39 consumption rate (`n64_bank.cpp` buildZelda64Bank, docs/167 §167.5.4). A row
// whose tuning is 0.5 lasts TWICE as long as its frame count over 32000 Hz. Dividing by `sourceRateHz` was
// correct only while the Zelda64 builder stored `sourceRateHz = 32000 * tuning`; docs/178's tuning-dedupe
// made that field the constant 32000 base and folded the tuning into the articulation, so the old divisor
// silently cut every tuned row's delay-0 gate by the tuning (FONT_SFX_1_023: 5.48 s sample gate 2.17 s; the
// 2026-11-12 "voice playback length is being truncated again" report).
void fillBakeSampleSeconds(const N64BankBuild& build, N64ProgramBakePlan& bake) {
  for (std::size_t i = 0; i < build.samples.size(); ++i) {
    const N64TranscodedSample& sample = build.samples[i];
    if (sample.modelProgram < 0 || sample.pcmSamples == 0) continue;
    // The row's audible rate: the articulation's key-39 consumption rate when the bank carries the
    // articulation, else the source rate (a row no articulation references keeps the old, shortest reading).
    double playbackRateHz = sample.sourceRateHz;
    if (static_cast<std::size_t>(sample.modelProgram) < build.bank.articulations.size()) {
      const std::uint32_t storedRateHz =
          build.bank.articulations[static_cast<std::size_t>(sample.modelProgram)].storedRateHz;
      if (storedRateHz > 0u) playbackRateHz = static_cast<double>(storedRateHz);
    }
    if (!(playbackRateHz > 0.0)) continue;
    const double seconds = static_cast<double>(sample.pcmSamples) / playbackRateHz;
    if (!(seconds > 0.0)) continue;
    // KEYED BY THE MODEL PROGRAM, because that is what the mapper looks up: `bake.modelProgram[site]` is
    // the 0xA1 operand, and a percussion row's program is 128+ rather than its articulation index. The old
    // key (the articulation index) silently missed every drum row (and any non-zero-index arrangement).
    const int program =
        i < build.modelProgram.size() && build.modelProgram[i] >= 0 ? build.modelProgram[i] : sample.modelProgram;
    bake.sampleSeconds[program] = seconds;
  }
}

namespace {

// THE ONE CANONICAL MAPPING. Both entry points call this: `importN64SequenceOnly` hands in the caller's neutral
// decode, `importN64Set` hands in the walker's output for the set's chosen Sequence blob. The report is built
// by the caller (the sequence-only and full-set reports have different prefixes but share
// `appendMappingReport`), so the mapped MODEL can never differ between the two entry points except for the
// program bake, which is exactly the `bake` argument (nullptr = no bank was built and no 0xA1 is emitted).
void mapDecodedSequence(const MmlSequence& mml, const MmlAbi& abi, const N64ImportOptions& options,
                        N64Import& out, std::map<std::string, int>& unmapped,
                        const N64ProgramBakePlan* bake = nullptr) {
  N64ImportStats& stats = out.stats;
  out.abi = abi.id;
  out.velocitySquared =
      abi.id == MmlAbiId::Sm64 || abi.id == MmlAbiId::Oot || abi.id == MmlAbiId::Mm;
  out.mml = mml;
  // THE SOURCE'S NOTE POOL, FROM THE ABI'S OWN AUDIO SPEC (docs/200 §200.9): OoT/MM allocate 24 notes
  // (`gAudioSpecs[0]`: "32000 Hz, 1 tick-set, 24 notes, 4 players", docs/166 §5), SM64's spec is not cited here so
  // it keeps the renderer's 16. The renderer is sized from this instead of its own default.
  out.notePoolSize = (abi.id == MmlAbiId::Oot || abi.id == MmlAbiId::Mm) ? 24 : 16;
  out.versionText = "N64 MML (" + abiLabel(abi) + " ABI)";

  // ---- 2. what the source carried ---------------------------------------------------------------
  for (const MmlChannel& channel : mml.channels) {
    if (!channel.present) continue;
    ++stats.sourceChannels;
    stats.sourceLayers += static_cast<int>(channel.layers.size());
    stats.sourceCommands += static_cast<int>(ownedCommandCount(channel));
    for (const MmlLayer& layer : channel.layers) {
      stats.sourceCommands += static_cast<int>(layer.commands.size());
      stats.sourceNotes += countNotes(layer);
      stats.loopPasses += std::max(0, layer.unrollPasses);
    }
  }
  stats.sourceCommands += static_cast<int>(ownedCommandCount(mml));

  // ---- 3. sequence-context commands: master volume, transpose, the counted classes ---------------
  std::vector<MasterVolumePoint> masterVolume;
  const std::vector<MmlCommand> sequenceCommands = collectSequenceCommands(mml);
  // THE SEQUENCE'S OWN `volscale` (OoT/MM 0xD9) is the player's third volume multiplicand: the emitted master
  // level is `masterVolume * masterVolumeScale / 128`, exactly as the engine's seqPlayer->volScale. Folding it
  // into the MasterVolumePoint timeline keeps it applied by every channel's folded 0xA3.
  int masterVolumeLevel = 127;
  int masterVolumeScale = 128;
  const auto foldedMaster = [&](int level) {
    return clampInt(static_cast<int>(std::lround(static_cast<double>(level) *
                                                static_cast<double>(masterVolumeScale) / 128.0)),
                    0, 127);
  };
  for (const MmlCommand& command : sequenceCommands) {
    switch (command.kind) {
      case MmlCommandKind::Volume:
        masterVolumeLevel = clampInt(argAt(command, 0), 0, 127);
        masterVolume.push_back(MasterVolumePoint{command.tick, foldedMaster(masterVolumeLevel)});
        break;
      case MmlCommandKind::ChangeVolume: {
        const int p = clampInt(argAt(command, 0), 0, 255);
        masterVolumeLevel =
            clampInt(masterVolumeLevel + signedByte(static_cast<std::uint8_t>(p)), 0, 127);
        masterVolume.push_back(MasterVolumePoint{command.tick, foldedMaster(masterVolumeLevel)});
        ++stats.volumeApproximations;
        break;
      }
      case MmlCommandKind::VolumeScale:
        masterVolumeScale = clampInt(argAt(command, 0), 0, 128);
        masterVolume.push_back(MasterVolumePoint{command.tick, foldedMaster(masterVolumeLevel)});
        break;
      case MmlCommandKind::Transpose:
      case MmlCommandKind::Rtranspose:
        ++stats.transposeEvents;
        break;
      default:
        if (countNonCarried(command.kind, stats, unmapped)) break;
        if (countFlow(command.kind, stats)) break;
        if (isStructuralKind(command.kind)) break;
        ++stats.unmappedEvents;
        ++unmapped["unclassified sequence command"];
        break;
    }
  }
  std::stable_sort(masterVolume.begin(), masterVolume.end(),
                   [](const MasterVolumePoint& a, const MasterVolumePoint& b) { return a.tick < b.tick; });

  // ---- 4. channels -> tracks (the layer policy, docs/167 §167.2.10) ------------------------------
  //
  // A channel's controls are mapped ONLY when at least one of its layers becomes a track: a counter that
  // counted an event for a discarded track would make `stats` disagree with the model, which is the one thing
  // this test suite treats as a defect (the report is an honest census of what the model got).
  std::vector<PendingTrack> pending;
  for (const MmlChannel& channel : mml.channels) {
    if (!channel.present) continue;
    if (channel.program >= 0 || channel.soundfont >= 0) ++stats.programSites;

    std::vector<const MmlLayer*> candidates;
    for (const MmlLayer& layer : channel.layers) {
      if (countNotes(layer) > 0) candidates.push_back(&layer);
    }
    const std::size_t keepCount = options.layerPolicy == N64ImportOptions::LayerPolicy::FirstLayerOnly
                                      ? std::min<std::size_t>(1, candidates.size())
                                      : candidates.size();
    std::vector<const MmlLayer*> keptLayers;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      const bool overCeiling = static_cast<int>(pending.size() + keptLayers.size()) >=
                               std::max(1, options.maxModelTracks);
      if (i >= keepCount || overCeiling) {
        ++stats.droppedTracks;
        stats.droppedLayerNotes += countNotes(*candidates[i]);
      } else {
        keptLayers.push_back(candidates[i]);
      }
    }
    if (keptLayers.empty()) continue;

    // The channel command stream is collected (and the channel transposition timeline baked) BEFORE the
    // layer walk: the layer's portamento targets need the channel's running transposition, because the
    // engine adds it to portamentoTargetNote (seqplayer.c:796-800). No events are counted here - the
    // counting stays in mapChannelControls, which only runs when a track survived.
    const std::vector<MmlCommand> channelCommands = collectChannelCommands(channel);
    std::vector<BendPoint> channelTransposes;
    {
      int channelTranspose = 0;
      for (const MmlCommand& command : channelCommands) {
        if (command.kind != MmlCommandKind::Transpose && command.kind != MmlCommandKind::Rtranspose) {
          continue;
        }
        if (command.kind == MmlCommandKind::Transpose) {
          channelTranspose = signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
        } else {
          channelTranspose += signedByte(static_cast<std::uint8_t>(argAt(command, 0)));
        }
        channelTransposes.push_back(BendPoint{command.tick, static_cast<double>(channelTranspose)});
      }
    }

    // The layer events first (no channel controls yet); a track that ends up with no audible note (e.g. every
    // note was suppressed by the format's key law) is dropped before any channel event is counted.
    std::vector<PendingTrack> channelTracks;
    for (const MmlLayer* layer : keptLayers) {
      PendingTrack track =
          mapLayerTrack({}, *layer, channel.index, bake, options, &mml.tempo, &channelTransposes, stats,
                        unmapped);
      if (track.notes == 0) {
        ++stats.droppedTracks;
        continue;
      }
      channelTracks.push_back(std::move(track));
    }
    if (channelTracks.empty()) continue;

    // THE SOURCE'S NOTE-ALLOCATION PRIORITIES (docs/200 §200.17): default notePriority 3 and released
    // someOtherPriority 1 (decomp seqplayer.c:294-295), then every notepri/setnotepriority command in tick
    // order. A zero nibble leaves that field unchanged (AudioSeq_SetChannelPriorities).
    {
      int notePriority = 3;
      int releasePriority = 1;
      out.priorityTimeline.push_back(
          N64Import::PriorityPoint{0, channel.index, notePriority, releasePriority});
      for (const MmlCommand& command : channelCommands) {
        if (command.kind != MmlCommandKind::NotePriority) continue;
        const int raw = command.argCount > 0 ? argAt(command, 0) : (command.opcode & 0x0F);
        const int low = raw & 0x0F;
        const int high = (raw >> 4) & 0x0F;
        if (low == 0 && high == 0) continue;
        if (low != 0) notePriority = low;
        if (high != 0) releasePriority = high;
        if (!out.priorityTimeline.empty() && out.priorityTimeline.back().channel == channel.index &&
            out.priorityTimeline.back().tick == command.tick) {
          out.priorityTimeline.back().priority = notePriority;
          out.priorityTimeline.back().releasePriority = releasePriority;
        } else {
          out.priorityTimeline.push_back(
              N64Import::PriorityPoint{command.tick, channel.index, notePriority, releasePriority});
        }
      }
    }

    std::vector<BendPoint> channelBends;
    std::vector<PanLawPoint> channelPan;
    std::vector<Event> channelControls =
        mapChannelControls(channel, channelCommands, masterVolume, &channelBends, nullptr, &channelPan, stats,
                           unmapped);
    // THE N64 VIBRATO / PITCH-LFO FAMILY (docs/245): the channel's vibrato state timeline becomes
    // the model's own 0xB4/0xB5 events (the source's own operands), copied onto every track the channel
    // became. The EffectRack Vibrato tab reads those 0xB5 depth points; the hub projection applies the
    // N64 rate/depth law to the pair (akao_projection.cpp).
    {
      std::vector<Event> vibratoEvents = buildN64VibratoEvents(channelCommands, abi.id, stats);
      channelControls.insert(channelControls.end(), vibratoEvents.begin(), vibratoEvents.end());
    }
    if (!channelControls.empty()) {
      for (PendingTrack& track : channelTracks) {
        track.events.insert(track.events.begin(), channelControls.begin(), channelControls.end());
      }
    }
    // THE MERGED PITCH CARRY, per surviving track: the channel register's timeline composed with the
    // layer's own bends and portamento glide-ins, written as the model's persistent 0xC0/0xD8 registers
    // plus one 0xA4 ramp per glide.
    for (PendingTrack& track : channelTracks) {
      applyBendCarry(track.events, channelBends, track.layerBends, track.glides, stats);
    }
    // THE STEREO BLEND, per surviving track (see applyPanLaw): the channel pan register's timeline and the
    // layer's own, blended at the stereo weight the game/sequence states.
    for (PendingTrack& track : channelTracks) {
      applyPanLaw(track, channelPan, stats);
    }
    for (PendingTrack& track : channelTracks) pending.push_back(std::move(track));
  }
  stats.keptTracks = static_cast<int>(pending.size());

  // ---- 5. the tempo and meter lane, on the first kept track (the NDS importer's convention) -----
  if (!pending.empty()) {
    // 0xFD TimeSignature (ticksPerBeat=48, numerator=4 for 4/4 meter) + 0xFE Measure (1, 0)
    Event sigEvent;
    sigEvent.tick = 0;
    sigEvent.opcode = 0xFD;
    sigEvent.category = Category::Meter;
    sigEvent.mnemonic = "TimeSignature";
    sigEvent.operandBytes = 2;
    sigEvent.raw[0] = static_cast<std::uint8_t>(codec::akao::kPpqn);
    sigEvent.raw[1] = 4;
    sigEvent.operand = codec::akao::kPpqn | (4 << 8);
    pending.front().events.push_back(sigEvent);

    Event measEvent;
    measEvent.tick = 0;
    measEvent.opcode = 0xFE;
    measEvent.category = Category::Meter;
    measEvent.mnemonic = "Measure";
    measEvent.operandBytes = 2;
    measEvent.raw[0] = 1;
    measEvent.raw[1] = 0;
    measEvent.operand = 1;
    pending.front().events.push_back(measEvent);

    if (!mml.tempo.empty()) {
      for (const MmlTempo& tempo : mml.tempo) {
        const int period = tempoPeriod(tempo.bpm);
        Event event;
        event.tick = tempo.tick;
        event.opcode = 0xE8;
        event.category = Category::Tempo;
        event.mnemonic = "Tempo";
        event.operandBytes = 2;
        event.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
        event.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
        event.operand = period;
        pending.front().events.push_back(event);
        ++stats.tempoEvents;
      }
    }
  }

  // ---- 6. loop + End, sort, and the model tracks ------------------------------------------------
  const bool loopValid = options.loopStartTick >= 0 && options.loopEndTick > options.loopStartTick;
  for (PendingTrack& pendingTrack : pending) {
    int lastEventTick = -1;
    for (const Event& event : pendingTrack.events) lastEventTick = std::max(lastEventTick, event.tick);
    int endTick = std::max(pendingTrack.endTick, lastEventTick + 1);
    if (loopValid) {
      pendingTrack.events.push_back(
          makeControl(options.loopStartTick, 0xC8, Category::Loop, "LoopStart", {}));
      if (options.loopPasses > 0) {
        pendingTrack.events.push_back(makeControl(options.loopEndTick, 0xC9, Category::Loop, "LoopUntil",
                                                  {clampInt(options.loopPasses, 0, 0xFF)}));
      } else {
        pendingTrack.events.push_back(
            makeControl(options.loopEndTick, 0xCA, Category::Loop, "LoopAgain", {}));
      }
      endTick = std::max(endTick, static_cast<int>(options.loopEndTick));
      ++stats.loops;
    }
    pendingTrack.events.push_back(makeControl(endTick, 0xA0, Category::End, "End", {}));

    std::stable_sort(pendingTrack.events.begin(), pendingTrack.events.end(),
                     [](const Event& a, const Event& b) {
                       if (a.tick != b.tick) return a.tick < b.tick;
                       return eventRank(a.opcode) < eventRank(b.opcode);
                     });
    for (std::size_t i = 0; i < pendingTrack.events.size(); ++i) {
      pendingTrack.events[i].offset = static_cast<std::uint32_t>(i);
    }

    Track modelTrack;
    modelTrack.offset = 0;
    modelTrack.endTick = endTick;
    modelTrack.reachedEnd = true;
    modelTrack.loops = loopValid;
    modelTrack.voiceKind = VoiceKind::Melodic;
    if (loopValid) {
      for (std::size_t i = 0; i < pendingTrack.events.size(); ++i) {
        const std::uint8_t opcode = pendingTrack.events[i].opcode;
        if (opcode == 0xC8) modelTrack.loopPoint = pendingTrack.events[i].offset;
        if (opcode == 0xC9 || opcode == 0xCA) modelTrack.loopEnd = pendingTrack.events[i].offset;
      }
    }
    stats.emittedEvents += static_cast<int>(pendingTrack.events.size());
    const auto trackIndex = static_cast<std::uint8_t>(out.sequence.tracks.size());
    std::size_t velIdx = 0;
    for (const Event& ev : pendingTrack.events) {
      if (ev.category != Category::Note) continue;
      if (velIdx < pendingTrack.noteVelocities.size()) {
        const int vel = pendingTrack.noteVelocities[velIdx++];
        if (vel >= 0) {
          out.velocities.set(trackIndex, ev.offset,
                             clampInt(vel, edit::NoteVelocities::kMin, edit::NoteVelocities::kMax));
        }
      }
    }
    modelTrack.events = std::move(pendingTrack.events);
    out.sequence.tracks.push_back(std::move(modelTrack));
    out.modelTrackChannel.push_back(pendingTrack.sourceChannel);
  }

  // ---- 7. sequence identity --------------------------------------------------------------------
  Sequence& sequence = out.sequence;
  sequence.driver = SourceDriver::Akao;  // docs/167 §167.2.10: an import is canonical-model, not a new driver
  sequence.ppqn = codec::akao::kPpqn;    // 48 ticks/beat on both sides
  sequence.offset = 0;                   // image-less: the events are the model's, not a byte image
  sequence.vma = 0;
  sequence.size = 0;
  sequence.length = 0;
  sequence.id = 0;
  // The source's reverb PRESET index has no PSX preset home (G3b), so the sequence header names the TARGET's
  // preset: the send is carried by the 0xC2/0xEA events and reverbType 0 would configure the Player's reverb
  // unit with no preset at all, making the carried send inaudible - the silent drop Q6 forbids. With no send
  // stated the header stays 0 (dry), which is the honest reading of a source with no send.
  sequence.reverbType = stats.reverbSendEvents > 0
                            ? static_cast<std::uint16_t>(clampInt(options.targetReverbType, 1, 6))
                            : 0;
  const std::size_t trackCount = sequence.tracks.size();
  sequence.trackBits = trackCount == 0      ? 0ull
                       : trackCount >= 64 ? ~0ull
                                          : (1ull << static_cast<unsigned>(trackCount)) - 1ull;
  sequence.noteCount = static_cast<std::size_t>(stats.notes);

  // ---- 8. the converted timeline's seconds (reported, not used for playback) --------------------
  const int endTick = sequenceEndTick(mml);
  stats.sequenceSeconds = secondsAtTempo(mml.tempo, endTick);

  // ---- 9. the dropped-event total --------------------------------------------------------------
  // The bend sites are NOT part of this total any more: the pitch-bend carry (2026-11-10 audit) carries them
  // as 0xC0/0xD8, and their accounting lives in pitchBendEvents/bendCarryEvents/bendClampEvents.
  stats.droppedEvents = stats.perNotePanEvents + stats.randomEvents +
                        stats.engineEvents + stats.filterEvents + stats.selfModifyingEvents +
                        stats.unmappedEvents;
}

}  // namespace

namespace {

// RECOVERING THE OoT SEQUENCE-TABLE ID FROM THE SET ITSELF (measured defect, 2026-11-12).
//
// The set image's WIRE FORMAT carries no blob names: `buildSetImage` writes kind/offset/size/reserved only and
// `parseSetImage` reconstructs `name` empty (n64_set.h:150-167). The `n64` input driver hands `importN64Set`
// the BYTES (`InputBytes::image`, builtin_inputs.cpp), so by the time the import runs, the
// "seq_<tableId>.aseq" name the ROM locator stamped on every Sequence blob is gone. The e71107bb fix read that
// name to map a dense blob ordinal back to the game's sequence-table id; with no name it fell back to the
// dense ordinal as if it were a table id. Every OoT sequence-table id after the size-0 alias row is one higher
// than its blob ordinal (the locator packs exactly the nonzero-size rows, skipping the alias), so the fallback
// read a NEIGHBOURING sequence's font list. Measured on End Credits A, same ROM, two call routes: in-memory
// (table id 103) font list [33], 147/147 uses resolved; bytes route (fallback id 102) font list [9], 126/147
// resolved, 21 notes keeping another program. That is the user's "End Credits plays the wrong samples".
//
// The AudioTables descriptor the set carries still lists the sequence table with the per-row SIZES the locator
// sliced the blobs by, so the table row is recoverable without the name: the nonzero-size rows, in order, are
// exactly the packed Sequence blobs, in order. A row-vs-blob count disagreement is NOT guessed at - the note
// names why and the caller keeps the dense-index fallback (a USF-only set's AudioTables describe the whole
// game's table while the set carries only the songs the rip could extract, so its count legitimately differs).
struct RecoveredBankSequenceId {
  int id = -1;
  std::string note;  // the report line; empty only when `id` came from a blob name instead
};

[[nodiscard]] RecoveredBankSequenceId recoverZeldaBankSequenceId(
    const N64SetImage& set, const std::vector<N64DescriptorTable>& tables, int sequenceIndex) {
  RecoveredBankSequenceId out;
  const std::string fallback =
      " using the dense blob index " + std::to_string(sequenceIndex) + " instead (only a table id when no "
      "zero-size row precedes it)";
  const N64DescriptorTable* sequenceTable = findDescriptorTable(tables, N64DescriptorKind::SequenceTable);
  if (sequenceTable == nullptr) {
    out.note = "sequence table id not recoverable from the AudioTables descriptor (the payload carries no "
               "SequenceTable row)" +
               fallback;
    return out;
  }
  std::vector<int> tableRows;
  std::vector<std::uint32_t> tableSizes;
  for (std::size_t row = 0; row < sequenceTable->entries.size(); ++row) {
    if (sequenceTable->entries[row].size == 0) continue;  // the locator made no blob for an alias row
    tableRows.push_back(static_cast<int>(row));
    tableSizes.push_back(sequenceTable->entries[row].size);
  }
  const int blobCount = static_cast<int>(set.blobCount(N64BlobKind::Sequence));
  if (static_cast<int>(tableRows.size()) != blobCount) {
    out.note = "sequence table id not recoverable from the AudioTables descriptor (" +
               std::to_string(tableRows.size()) + " non-empty sequence-table row(s) vs " +
               std::to_string(blobCount) + " Sequence blob(s))" + fallback;
    return out;
  }
  // The count agreeing is the locator's own law; the sizes are the independent check that the two lists are the
  // same list and not merely the same length. A size disagreement is named, and the COUNT still decides (the
  // locator packed exactly the non-empty rows in order).
  bool sizesAgree = true;
  int firstSizeMismatch = -1;
  for (int blob = 0; blob < blobCount; ++blob) {
    if (static_cast<std::uint32_t>(set.blob(N64BlobKind::Sequence, blob).size()) !=
        tableSizes[static_cast<std::size_t>(blob)]) {
      sizesAgree = false;
      if (firstSizeMismatch < 0) firstSizeMismatch = blob;
    }
  }
  out.id = tableRows[static_cast<std::size_t>(sequenceIndex)];
  out.note = "sequence table id " + std::to_string(out.id) +
             " recovered from the AudioTables descriptor's non-empty rows and their sizes (the set image carries "
             "no blob names, so the dense blob index " +
             std::to_string(sequenceIndex) + " is not used as a table id)";
  if (!sizesAgree) {
    out.note += "; WARNING: Sequence blob " + std::to_string(firstSizeMismatch) +
                "'s byte size disagrees with its table row's, so the row order is not fully corroborated";
  }
  return out;
}

}  // namespace

Result<N64Import> importN64SequenceOnly(const MmlSequence& mml, const MmlAbi& abi,
                                        const N64ImportOptions& options, const N64ProgramBakePlan* bake) {
  // ---- the ABI is not a guess ------------------------------------------------------------------
  if (abi.id == MmlAbiId::Unknown) {
    return fail(Code::UnsupportedValue,
                "N64 import: the ABI is Unknown; a sequence-only import needs the ABI's own opcode table "
                "(MmlAbiId::Sm64/Oot/Mm)");
  }
  if (mml.abi != MmlAbiId::Unknown && mml.abi != abi.id) {
    return fail(Code::UnsupportedValue,
                "N64 import: the neutral decode was made for the " + std::string(abiIdName(mml.abi)) +
                    " ABI, but the " + std::string(abiIdName(abi.id)) +
                    " ABI table was supplied (the import refuses a table mismatch instead of guessing)");
  }

  N64Import out;
  out.bankLabel = "N64 sample bank (EMPTY: sequence-only import, bank not built)";
  out.gameName.clear();
  out.hasBank = false;  // the NDS `hasBank` convention: sequence-only
  std::map<std::string, int> unmapped;
  // The walker's own loop span (the sequence script's top-level back edge) fills in only when the caller
  // states no loop; an explicit caller pair always wins.
  N64ImportOptions resolvedOptions = options;
  if (options.loopStartTick < 0 && options.loopEndTick < 0 && mml.loopStartTick >= 0 &&
      mml.loopEndTick > mml.loopStartTick) {
    resolvedOptions.loopStartTick = mml.loopStartTick;
    resolvedOptions.loopEndTick = mml.loopEndTick;
  }
  mapDecodedSequence(mml, abi, resolvedOptions, out, unmapped, bake);
  buildReport(out.mml, resolvedOptions, abiLabel(abi), out.stats, unmapped);

  Result<N64Import> result;
  result.value = std::move(out);
  return result;
}

Result<N64Import> importN64Set(const N64SetImage& set, const N64ImportOptions& options) {
  // ---- 1. a set image with no bytes is not a set image ------------------------------------------
  if (set.bytes.empty()) {
    return fail(Code::TooSmall,
                "N64 set import: the set image carries no bytes; an imported set must be built by "
                "buildSetImage/buildSetFromExtractedFiles or parsed by parseSetImage first");
  }
  // ---- 2. sequence selection -------------------------------------------------------------------
  const int sequenceCount = static_cast<int>(set.blobCount(N64BlobKind::Sequence));
  if (sequenceCount <= 0) {
    return fail(Code::NoSequence,
                "N64 set import: the set image carries no Sequence blob; there is nothing to import");
  }
  if (options.sequenceIndex < 0 || options.sequenceIndex >= sequenceCount) {
    return fail(Code::UnsupportedValue,
                "N64 set import: sequence index " + std::to_string(options.sequenceIndex) +
                    " is outside the set's " + std::to_string(sequenceCount) + " Sequence blob(s)");
  }
  const std::span<const std::uint8_t> sequenceBytes =
      set.blob(N64BlobKind::Sequence, options.sequenceIndex);
  if (sequenceBytes.empty()) {
    return fail(Code::TooSmall, "N64 set import: the set's Sequence blob " +
                                    std::to_string(options.sequenceIndex) + " is empty");
  }
  std::string sequenceName;
  std::optional<std::uint32_t> parsedSequenceId;
  {
    int seen = 0;
    for (const N64SetBlob& blob : set.blobs) {
      if (blob.kind != N64BlobKind::Sequence) continue;
      if (seen == options.sequenceIndex) {
        sequenceName = blob.name;
        parsedSequenceId = parseOotSequenceId(blob.name);
        break;
      }
      ++seen;
    }
  }

  // The bank/font lookups need the GAME's sequence-table id, not the dense blob ordinal. A named blob says it
  // directly ("seq_103.aseq", the extracted/ROM in-memory routes); the byte route loses the name, so it is
  // recovered below from the AudioTables descriptor after both have been parsed.

  // ---- 3. descriptor payload (needed for detection, the bank set, and the Zelda64 fonts) --------
  std::vector<N64DescriptorTable> tables;
  bool haveTables = false;
  const std::span<const std::uint8_t> audioTablesBlob = set.blob(N64BlobKind::AudioTables, 0);
  if (!audioTablesBlob.empty()) {
    auto parsedTables = parseAudioTables(audioTablesBlob);
    if (!parsedTables.ok()) {
      Result<N64Import> result;
      result.error = Error{parsedTables.error.code,
                           "N64 set import: the set's AudioTables descriptor payload could not be parsed: " +
                               parsedTables.error.detail,
                           parsedTables.error.offset};
      return result;
    }
    tables = std::move(parsedTables.value);
    haveTables = true;
  }

  // ---- 4. the ABI is resolved from the set's claim, then its descriptor shape --------------------
  const auto abiChoice = resolveSetAbi(options.abi, set.abiHint, haveTables ? &tables : nullptr);
  if (!abiChoice.ok()) {
    return fail(abiChoice.error.code, abiChoice.error.detail);
  }
  // ---- 4a. THE COMPACT-SEQUENCE FAMILY (Conker, GoldenEye 007): not an MML machine, so it has its own ------
  // decoder and import
  //
  // The set's `ConkerControl`/`SampleBank` blobs (and Conker's `Soundfont`) and its per-sequence Sequence blobs
  // are `conker.h`'s container; `conker_import.h` maps them into the same canonical model and PS1 bank the MML
  // path produces, so every consumer downstream (Player, hub, N64 renderer) is unchanged.
  //
  // GOLDENEYE 007 IS THE SDK PLAYER (`goldeneye.h`): the same import with the family's own words and defaults,
  // its bank file read as the plain-offset `ALBankFile` it is, and its track-local pattern loops expanded to
  // the timeline the engine plays (`expandConkerLoops`). Conker's own route is unchanged: Rare's pointer
  // encoding and the linear stream.
  //
  // BANJO-KAZOOIE IS THE SAME FAMILY (`banjo.h`): its MidiBins decode with the same ALCSeq reader, its bank
  // is the plain-offset `B1` file, and its six slot players share one 24-voice synth - so it reads through the
  // GoldenEye route with its own names, its own asset-table container and its own defaults.
  const bool goldenEye = abiChoice.value.abi == MmlAbiId::GoldenEye;
  const bool banjoKazooie = abiChoice.value.abi == MmlAbiId::BanjoKazooie;
  const bool dk64 = abiChoice.value.abi == MmlAbiId::Dk64;
  const bool banjoTooie = abiChoice.value.abi == MmlAbiId::BanjoTooie;
  if (abiChoice.value.abi == MmlAbiId::Conker || goldenEye || banjoKazooie || dk64 || banjoTooie) {
    ConkerImportOptions conkerOptions;
    conkerOptions.sequenceIndex = options.sequenceIndex;
    conkerOptions.songLabel = sequenceName;
    conkerOptions.bakeVelocity = options.bakeVelocity;
    conkerOptions.targetReverbType = options.targetReverbType;
    conkerOptions.bank = options.bank;
    if (goldenEye || banjoKazooie || dk64 || banjoTooie) {
      conkerOptions.family = dk64           ? &kDk64Family
                             : banjoTooie   ? &kBanjoTooieFamily
                             : banjoKazooie ? &kBanjoKazooieFamily
                                            : &kGoldenEyeFamily;
      conkerOptions.bankPointers = dk64           ? ConkerBankPointers::PlainOffsetsDirect
                                   : banjoTooie   ? ConkerBankPointers::BanjoTooieFlat
                                   : banjoKazooie ? ConkerBankPointers::PlainOffsetsAtBase
                                                  : ConkerBankPointers::PlainOffsets;
      conkerOptions.sequenceLayout = banjoTooie ? ConkerSequenceLayout::BanjoTooie32
                                                : ConkerSequenceLayout::Standard16;
      conkerOptions.expandLoops = true;
      conkerOptions.bank.bankModelName = dk64           ? "dk64"
                                         : banjoTooie   ? "banjo-tooie"
                                         : banjoKazooie ? "banjo-kazooie"
                                                        : "goldeneye";
    } else if (set.compactBankPointers != 0) {
      // A generic compact-MIDI set (no family tag) whose bank was rebuilt from a USF save state: the hint
      // names the pointer vocabulary the rebuilt blob uses. Absent the hint the Conker default (RareEncoded)
      // is kept, so standalone B1 sets are unchanged.
      conkerOptions.bankPointers = static_cast<ConkerBankPointers>(set.compactBankPointers);
    }
    auto conker = importConkerSequenceSet(set, conkerOptions);
    if (!conker.ok()) {
      Result<N64Import> refused;
      refused.error = conker.error;
      return refused;
    }
    N64Import out;
    auto conkerFx = std::make_shared<const ConkerFxUsage>(std::move(conker->fx));
    ConkerLoopFacts loopFacts = conker->loopFacts;
    fillN64ImportFromConker(out, std::move(*conker));
    // THE MAPPER NAMES CONKER; the set's own ABI is the family the song came from.
    out.abi = abiChoice.value.abi;
    out.conkerFx = std::move(conkerFx);
    out.compactLoops = std::move(loopFacts);
    Result<N64Import> conkerResult;
    conkerResult.value = std::move(out);
    return conkerResult;
  }
  const MmlAbi* abiRow = mmlAbi(abiChoice.value.abi);
  if (abiRow == nullptr) {
    return fail(Code::UnsupportedValue,
                "N64 set import: the resolved ABI " + std::string(abiIdName(abiChoice.value.abi)) +
                    " has no opcode table in this build");
  }

  // ---- 4b. the bank's SEQUENCE-TABLE ID: name first, then the descriptor, dense index last -------------
  // Order is deliberate: a named blob (in-memory/extracted/ROM routes) is authoritative; the byte route the
  // driver actually uses has no names, so the set's own AudioTables descriptor recovers the id; only when
  // neither can answer does the dense ordinal stand (and the report says so, because it is only a table id
  // when no zero-size alias row precedes it).
  int bankSequenceId = options.sequenceIndex;
  std::string bankSequenceIdNote;
  if (parsedSequenceId.has_value()) {
    const N64DescriptorKind seqKind = abiRow->bankModel == MmlAbi::BankModel::Sm64Ctl
                                          ? N64DescriptorKind::Sm64SequenceTable
                                          : N64DescriptorKind::SequenceTable;
    const N64DescriptorTable* seqTable =
        haveTables ? findDescriptorTable(tables, seqKind) : nullptr;
    if (seqTable != nullptr &&
        static_cast<std::size_t>(*parsedSequenceId) >= seqTable->entries.size()) {
      bankSequenceIdNote = "blob name sequence id " + std::to_string(*parsedSequenceId) +
                           " is outside the " + std::to_string(seqTable->entries.size()) +
                           "-entry sequence table; falling back to dense ordinal " +
                           std::to_string(options.sequenceIndex);
    } else {
      bankSequenceId = static_cast<int>(*parsedSequenceId);
    }
  } else if (haveTables && abiRow->bankModel == MmlAbi::BankModel::OotSoundfont) {
    const RecoveredBankSequenceId recovered = recoverZeldaBankSequenceId(set, tables, options.sequenceIndex);
    if (recovered.id >= 0) bankSequenceId = recovered.id;
    bankSequenceIdNote = recovered.note;
  }
  // ---- 5. decode the chosen sequence with that ABI's row ---------------------------------------
  MmlDecodeOptions decodeOptions;
  decodeOptions.length = static_cast<std::uint32_t>(sequenceBytes.size());
  MmlDecodeStats decodeStats;
  const auto decoded = decodeMmlSequence(sequenceBytes, abiRow->id, decodeOptions, &decodeStats);
  if (!decoded.ok()) {
    Result<N64Import> result;
    result.error = Error{decoded.error.code,
                         "N64 set import: the set's Sequence blob " + std::to_string(options.sequenceIndex) +
                             (sequenceName.empty() ? std::string() : " '" + sequenceName + "'") +
                             " did not decode with the " + std::string(abiIdName(abiRow->id)) +
                             " ABI: " + decoded.error.detail,
                         decoded.error.offset};
    return result;
  }

  // ---- 6. the bank path, per bank model (BEFORE the mapper: the mapper bakes the bank's programs) ----
  //
  // The bank phase needs only the decoded sequence, and it produces the program bake's plan (the per-note
  // uses' 0xA1 operands). Running it first lets the canonical mapper emit the model's ProgramChange events in
  // the same pass it builds the notes (docs/167 §167.5.3), so the model is complete when it leaves here.
  N64Import out;
  out.gameName = set.sourceName;
  out.mml = *decoded;  // provenance for the bank phase and for the report's decode lines
  out.stats.decode = decodeStats;
  std::map<std::string, int> unmapped;
  SetImportContext ctx{set,
                       haveTables ? &tables : nullptr,
                       out.mml,
                       *abiRow,
                       options,
                       options.sequenceIndex,
                       bankSequenceId,
                       bankSequenceIdNote,
                       sequenceName.empty() ? std::string("sequence ") + std::to_string(options.sequenceIndex)
                                            : sequenceName,
                       out,
                       BankPhase{}};
  if (abiRow->bankModel == MmlAbi::BankModel::Sm64Ctl) {
    sm64BankPhase(ctx);
  } else {
    zeldaBankPhase(ctx);
  }
  // THE BANK'S IDENTITY, ALWAYS (docs/167 §167.2.7: `bankLabel` is "the built bank's identity", and for a
  // degraded result the named reason). Both bank phases already put that in `phase.label`; filling it only on
  // the degraded path left a BUILT bank reporting an empty label, which the shell's Song Info and report
  // printed as a blank where the bank belongs.
  out.bankLabel = ctx.phase.label;
  if (!out.hasBank) {
    out.bank = play::AkaoBank{};
  }
  // ---- 7. the canonical mapper (the same one the sequence-only entry point uses), with the program bake --
  N64ImportOptions resolvedOptions = options;
  if (options.loopStartTick < 0 && options.loopEndTick < 0 && decoded->loopStartTick >= 0 &&
      decoded->loopEndTick > decoded->loopStartTick) {
    resolvedOptions.loopStartTick = decoded->loopStartTick;
    resolvedOptions.loopEndTick = decoded->loopEndTick;
  }
  mapDecodedSequence(*decoded, *abiRow, resolvedOptions, out, unmapped,
                     ctx.phase.bake.active() ? &ctx.phase.bake : nullptr);
  // ---- 8. the full-set report -----------------------------------------------------------------
  buildSetReport(set, out.mml, resolvedOptions, abiRow->id, abiLabel(*abiRow), abiChoice.value.source,
                 options.sequenceIndex, sequenceName, static_cast<int>(sequenceBytes.size()), ctx.phase,
                 out.stats, unmapped);
  Result<N64Import> result;
  result.value = std::move(out);
  return result;
}

Result<N64Import> importN64Set(std::span<const std::uint8_t> setImageBytes,
                               const N64ImportOptions& options) {
  const auto parsed = parseSetImage(setImageBytes);
  if (!parsed.ok()) {
    Result<N64Import> result;
    result.error = Error{parsed.error.code,
                         "N64 set import: the set image envelope was refused: " + parsed.error.detail,
                         parsed.error.offset};
    return result;
  }
  return importN64Set(parsed.value, options);
}

}  // namespace akseq::codec::n64



