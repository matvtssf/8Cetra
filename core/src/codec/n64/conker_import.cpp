// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64): the canonical-model import.
// See `conker_import.h` for the mapping and the laws it translates.

#include "akseq/codec/n64/conker_import.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

// The FF7 driver's tempo divisor (`akao_effect_map.h`: BPM = tempo / 214.998204).
constexpr double kFf7TempoDivisor = 214.998204;
// Full-wet reverb depth on the Player's scale (`chip/psx_reverb.h`).
constexpr int kPsxReverbDepthFullWet = 10240;
// The game's controller numbers (`n_cspctrl.c`'s dispatch table).
constexpr int kCcVolume = 7;
constexpr int kCcPan = 10;
constexpr int kCcPriority = 16;
constexpr int kCcMp3Trigger = 26;
constexpr int kCcMp3Major = 27;
constexpr int kCcNotify = 30;
constexpr int kCcInstrumentMajor = 32;
constexpr int kCcFilterEnable = 33;
constexpr int kCcFilterPitch = 34;
constexpr int kCcFilter11 = 35;
constexpr int kCcSustain = 64;
constexpr int kCcSurround = 65;
constexpr int kCcFxMix = 91;
constexpr int kCcFxBus = 92;

int clampInt(int value, int lo, int hi) { return std::clamp(value, lo, hi); }

// The model's note-length ladder: the AKAO note byte's own duration table. A gate longer than the note's
// byte is the note plus a chain of Ties (the NDS/N64-MML fold, `codec::akao::deltaTimeTable`).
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
  int noteTicks = 1;
  std::vector<int> tieIndexes;
  bool shortFall = false;
};

GatePlan planGate(int gateTicks) {
  GatePlan plan;
  const int clamped = std::max(1, gateTicks);
  plan.noteIndex = ladderIndexFor(clamped);
  if (plan.noteIndex < 0) {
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

// The engine's voice gain is LINEAR in velocity (`n_seqplayer.c`: `(tremelo * velocity * envGain) >> 6`),
// so the model's Expression carries the velocity directly (not the EAL square law).
int bakedExpression(int velocity) {
  return clampInt(std::lround(static_cast<double>(clampInt(velocity, 0, 127))), 0, 127);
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

// One track's mapping state. The engine keeps exactly these per channel (`n_seqplayer.c`'s reset).
struct TrackState {
  int instrumentMajor = 0;
  int programByte = 1;   // every channel starts on instrument 1 (`__n_initFromBank`)
  int instrument = 1;
  int bendRange = 200;   // cents
  int channelVolume = 127;
  int channelPan = 64;
  int bendWhole = 0;     // the model's 0xC0 register as last written
  int bendRaw = 0;       // the model's 0xD8 register as last written
  int lastProgram = -1;  // the model's 0xA1 program as last written
  int lastExpression = -1;
  bool reverbOn = false;
  bool noteSeen = false;
};

// The model program a use resolves to: the bank build's `modelProgram`, or -1 when the bank is not built.
int modelProgramFor(const N64BankBuild* build, int useIndex) {
  if (build == nullptr || useIndex < 0 || static_cast<std::size_t>(useIndex) >= build->modelProgram.size()) {
    return -1;
  }
  return build->modelProgram[static_cast<std::size_t>(useIndex)];
}

}  // namespace

void ConkerImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

Result<ConkerImport> importConkerSequence(const ConkerSequence& sequence, const ConkerBank& bank,
                                          std::span<const std::uint8_t> samples,
                                          const ConkerImportOptions& options) {
  Result<ConkerImport> result;
  ConkerImport& out = result.value;
  const auto fail = [&result](Code code, std::string message) {
    result.error = Error{code, std::move(message), 0};
    return result;
  };
  if (sequence.division <= 0) return fail(Code::CorruptHeader, "the sequence declares no tick division");
  if (sequence.activeTracks == 0) return fail(Code::NoSequence, "the sequence has no active track");
  for (const ConkerTrack& track : sequence.tracks) {
    for (const ConkerEvent& event : track.events) {
      if (event.kind == ConkerEventKind::NoteOn) ++out.stats.sourceNotes;
      if (event.kind == ConkerEventKind::Tempo) ++out.stats.sourceTempos;
      if (event.kind == ConkerEventKind::LoopStart) ++out.stats.sourceLoopPairs;
    }
  }
  out.stats.sourceTracks = sequence.activeTracks;
  out.stats.sourceDivision = sequence.division;
  out.stats.notePoolSize = 44;  // `maxVoices = 0x2C` (`n_csplayer.c`)
  out.gameName = "Conker's Bad Fur Day";
  out.versionText = "Conker BFD (N64 compact MIDI)";

  // ---- 0. the tick conversion: the corpus's divisions are exact multiples of the model's 48 ----------
  const double tickScale = 48.0 / static_cast<double>(sequence.division);
  const auto toTicks = [&tickScale](int sourceTicks) {
    return static_cast<int>(std::llround(static_cast<double>(sourceTicks) * tickScale));
  };

  // ---- 1. PASS ONE: every (instrument, key, velocity) the song sounds ---------------------------------
  struct UseKey {
    int instrument = 0;
    int key = 0;
    int velocity = 0;
    [[nodiscard]] bool operator<(const UseKey& other) const noexcept {
      return std::tie(instrument, key, velocity) < std::tie(other.instrument, other.key, other.velocity);
    }
  };
  std::map<UseKey, int> useIndexByKey;
  std::vector<ConkerFxTrack> fxTracks(sequence.tracks.size());
  out.fx.tracks.resize(sequence.tracks.size());
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    fxTracks[t].track = static_cast<int>(t);
    out.fx.tracks[t].track = static_cast<int>(t);
  }
  for (const ConkerTrack& track : sequence.tracks) {
    if (track.events.empty()) continue;
    TrackState state;
    for (const ConkerEvent& event : track.events) {
      switch (event.kind) {
        case ConkerEventKind::ProgramChange: {
          state.programByte = clampInt(event.data1, 0, 127);
          const int instrument = (state.instrumentMajor << 7) + state.programByte;
          if (instrument >= 0 && static_cast<std::size_t>(instrument) < bank.instruments.size() &&
              bank.instruments[static_cast<std::size_t>(instrument)].present) {
            state.instrument = instrument;
            const ConkerInstrument& record = bank.instruments[static_cast<std::size_t>(instrument)];
            state.bendRange = record.bendRange;
          }
          break;
        }
        case ConkerEventKind::ControlChange:
          if (event.data1 == kCcInstrumentMajor) {
            state.instrumentMajor = clampInt(event.data2, 0, 127);
          }
          break;
        case ConkerEventKind::NoteOn: {
          if (event.data2 == 0) break;
          const UseKey key{state.instrument, event.data1, event.data2};
          if (useIndexByKey.find(key) == useIndexByKey.end()) {
            ConkerImportUse use;
            use.instrument = key.instrument;
            use.key = key.key;
            use.velocity = key.velocity;
            use.sound = conkerLookupSound(bank, key.instrument, key.key, key.velocity);
            useIndexByKey.emplace(key, static_cast<int>(out.uses.size()));
            out.uses.push_back(use);
          }
          break;
        }
        default:
          break;
      }
    }
  }
  out.stats.bankUses = static_cast<int>(out.uses.size());

  // ---- 2. the bank -----------------------------------------------------------------------------------
  N64BankBuild bankBuild;
  std::vector<ConkerUse> bankUses;
  bankUses.reserve(out.uses.size());
  for (const ConkerImportUse& use : out.uses) {
    ConkerUse row;
    row.instrument = use.instrument;
    row.key = use.key;
    row.velocity = use.velocity;
    row.sound = use.sound;
    bankUses.push_back(row);
  }
  out.stats.bankBuildAttempted = options.buildBank;
  N64BankOptions bankOptions = options.bank;
  if (bankOptions.songLabel.empty()) {
    bankOptions.songLabel = options.songLabel.empty() ? out.gameName : options.songLabel;
  }
  bool bankBuilt = false;
  if (options.buildBank && !bankUses.empty()) {
    auto built = buildConkerBank(bank, samples, bankUses, bankOptions);
    if (built.ok() && built->usesResolved > 0) {
      bankBuilt = true;
      for (const std::string& line : built->diagnostics) out.stats.note("bank: " + line);
      out.stats.bankUsesResolved = built->usesResolved;
      out.stats.bankUsesUnresolved = built->usesUnresolved;
      out.stats.bankArticulations = static_cast<int>(built->bank.articulations.size());
      out.stats.bankSamples = built->samplesTranscoded;
      out.stats.bankSourceSampleBytes = static_cast<int>(built->sourceSampleBytes);
      out.stats.bankEncodedSampleBytes = static_cast<int>(built->encodedSampleBytes);
      out.stats.bankLoopedSamples = built->loopedSamples;
      out.stats.bankLoopFitSamples = built->loopFitSamples;
      out.stats.bankLoopDropSamples = built->loopDroppedSamples;
      out.stats.bankWorstSnrDb = built->worstSnrDb;
      out.stats.bankWorstSnrCappedAt100 = built->worstSnrCappedAt100;
      out.stats.bankFitsAram = built->fitsAram;
      out.bank = std::move(built->bank);
      out.nativeBank.samples = std::move(built->nativeSamples);
      out.samples = std::move(built->samples);
      out.instrumentRows = std::move(built->rows);
      bankBuild = std::move(*built);
      out.bankLabel = "Conker B1 bank: " + std::to_string(out.stats.bankArticulations) +
                      " row(s), " + std::to_string(out.stats.bankSamples) + " sample(s), " +
                      std::to_string(out.stats.bankEncodedSampleBytes) + " encoded bytes";
    } else if (built.ok()) {
      out.stats.note("bank: built but resolved no use; the song will play with no bank");
      out.bankLabel = "Conker B1 bank (EMPTY: the bank build resolved no use)";
    } else {
      out.stats.note("bank: " + std::string(base::codeName(built.error.code)) + ": " + built.error.detail);
      out.bankLabel = "Conker B1 bank (not built: " + built.error.detail + ")";
    }
  } else if (!options.buildBank) {
    out.stats.note("bank: not built (the caller asked for the model only)");
    out.bankLabel = "Conker B1 bank (not built: model-only import)";
  } else {
    out.stats.note("bank: the song sounds no note, so no bank was built");
    out.bankLabel = "Conker B1 bank (not built: the song sounds no note)";
  }
  out.hasBank = bankBuilt;
  out.stats.bankBuilt = bankBuilt;

  // ---- 3. PASS TWO: the canonical tracks --------------------------------------------------------------
  Sequence& model = out.sequence;
  model.ppqn = codec::akao::kPpqn;
  model.driver = SourceDriver::Akao;
  model.reverbType = 0;
  std::uint64_t trackBits = 0;
  // THE SONG LOOP: the first track that states one (the format's loop markers are track-local, but a song
  // loop is what the model can carry; the extra pairs are counted).
  int loopStartTick = -1;
  int loopEndTick = -1;
  for (const ConkerTrack& track : sequence.tracks) {
    int start = -1;
    for (const ConkerEvent& event : track.events) {
      if (event.kind == ConkerEventKind::LoopStart) {
        start = toTicks(event.tick);
      } else if (event.kind == ConkerEventKind::LoopEnd && start >= 0) {
        const int end = toTicks(event.tick);
        if (end > start) {
          loopStartTick = start;
          loopEndTick = end;
        }
        break;
      }
    }
    if (loopStartTick >= 0) break;
  }

  for (const ConkerTrack& source : sequence.tracks) {
    if (source.events.empty()) continue;
    Track track;
    track.offset = source.startOffset;
    TrackState state;
    int noteOrdinal = 0;
    std::uint32_t nextNoteOffset = 0;
    std::vector<std::pair<std::uint32_t, int>> velocityByNoteOffset;
    bool anyNote = false;
    for (const ConkerEvent& event : source.events) {
      const int tick = toTicks(event.tick);
      switch (event.kind) {
        case ConkerEventKind::Tempo: {
          const long long period = std::llround(
              (60000000.0 / static_cast<double>(std::max(1, event.tempoMicrosPerQuarter))) *
              kFf7TempoDivisor);
          Event tempo = makeControl(tick, 0xE8, Category::Tempo, "Tempo",
                                    {static_cast<int>(period & 0xFF),
                                     static_cast<int>((period >> 8) & 0xFF)});
          track.events.push_back(tempo);
          ++out.stats.tempoEvents;

          break;
        }
        case ConkerEventKind::LoopStart:
        case ConkerEventKind::LoopEnd:
        case ConkerEventKind::EndOfTrack:
          break;
        case ConkerEventKind::ProgramChange: {
          state.programByte = clampInt(event.data1, 0, 127);
          const int instrument = (state.instrumentMajor << 7) + state.programByte;
          if (instrument >= 0 && static_cast<std::size_t>(instrument) < bank.instruments.size() &&
              bank.instruments[static_cast<std::size_t>(instrument)].present) {
            const ConkerInstrument& record = bank.instruments[static_cast<std::size_t>(instrument)];
            state.instrument = instrument;
            state.bendRange = record.bendRange;
            // The engine copies the instrument's volume/pan into the channel at the load.
            if (record.volume != state.channelVolume) {
              state.channelVolume = clampInt(record.volume, 0, 127);
              track.events.push_back(makeControl(tick, 0xA3, Category::Control, "Volume",
                                                 {state.channelVolume}));
              ++out.stats.volumeEvents;
              ++fxTracks[static_cast<std::size_t>(source.index)].volumeSites;
            }
            if (record.pan != state.channelPan) {
              state.channelPan = clampInt(record.pan, 0, 127);
              track.events.push_back(
                  makeControl(tick, 0xAA, Category::Control, "Pan", {state.channelPan}));
              ++out.stats.panEvents;
              ++fxTracks[static_cast<std::size_t>(source.index)].panSites;
            }
          }
          break;
        }
        case ConkerEventKind::ControlChange: {
          ConkerFxTrack& fx = fxTracks[static_cast<std::size_t>(source.index)];
          switch (event.data1) {
            case kCcVolume:
              state.channelVolume = clampInt(event.data2, 0, 127);
              track.events.push_back(
                  makeControl(tick, 0xA3, Category::Control, "Volume", {state.channelVolume}));
              ++out.stats.volumeEvents;
              ++fx.volumeSites;
              ++out.fx.volumeSites;
              break;
            case kCcPan:
              state.channelPan = clampInt(event.data2, 0, 127);
              track.events.push_back(makeControl(tick, 0xAA, Category::Control, "Pan", {state.channelPan}));
              ++out.stats.panEvents;
              ++fx.panSites;
              ++out.fx.panSites;
              break;
            case kCcInstrumentMajor:
              state.instrumentMajor = clampInt(event.data2, 0, 127);
              break;
            case kCcFxMix: {
              const int send = clampInt(event.data2, 0, 127);
              if (!state.reverbOn && send > 0) {
                track.events.push_back(makeControl(tick, 0xC2, Category::Control, "ReverbOn", {}));
                state.reverbOn = true;
                ++out.stats.reverbSendEvents;
              }
              const int depth = static_cast<int>(std::lround(
                  static_cast<double>(send) / 127.0 * static_cast<double>(kPsxReverbDepthFullWet)));
              track.events.push_back(
                  makeControl(tick, 0xEA, Category::Control, "ReverbDepth", {depth & 0xFF, (depth >> 8) & 0xFF}));
              ++out.stats.reverbSendEvents;
              ++fx.reverbSites;
              ++out.fx.reverbSites;
              out.fx.reverbDepthMin = std::min(out.fx.reverbDepthMin, send);
              out.fx.reverbDepthMax = std::max(out.fx.reverbDepthMax, send);
              break;
            }
            case kCcSurround:
              fx.surround = clampInt(event.data2, 0, 127) != 0;
              ++fx.surroundSites;
              ++out.fx.surroundSites;
              break;
            case kCcFilterEnable:
              fx.filterEnabled = clampInt(event.data2, 0, 127) != 0;
              ++out.fx.filterEnableSites;
              ++fx.filterSites;
              break;
            case kCcFilterPitch:
              fx.filterCutoff = clampInt(event.data2, 0, 127);
              ++out.fx.filterCutoffSites;
              out.fx.cutoffMin = std::min(out.fx.cutoffMin, fx.filterCutoff);
              out.fx.cutoffMax = std::max(out.fx.cutoffMax, fx.filterCutoff);
              break;
            case kCcFilter11:
              fx.filterSmoothing = clampInt(event.data2, 0, 63);
              ++out.fx.filterSmoothingSites;
              break;
            case kCcSustain: ++out.fx.sustainSites; break;
            case kCcPriority:
              fx.priority = clampInt(event.data2, 0, 255);
              ++out.fx.prioritySites;
              break;
            case kCcFxBus:
              ++out.fx.fxBusSites;
              break;
            case kCcMp3Major:
            case kCcMp3Trigger:
              ++out.fx.mp3Sites;
              break;
            case kCcNotify: ++out.fx.notifySites; break;
            default:
              if (event.data1 >= 252) {
                ++out.fx.fadeSites;
              } else {
                ++out.fx.unmappedSites;
              }
              break;
          }
          break;
        }
        case ConkerEventKind::PitchBend: {
          const int raw = (clampInt(event.data2, 0, 127) << 7) | clampInt(event.data1, 0, 127);
          const double cents =
              static_cast<double>(state.bendRange) * static_cast<double>(raw - 8192) / 8192.0;
          const double semitones = cents / 100.0;
          const int whole = clampInt(static_cast<int>(std::lround(semitones)), -127, 127);
          const double residual = semitones - static_cast<double>(whole);
          const int rawTuning = clampInt(static_cast<int>(std::lround(residual * 128.0 / 12.0)), -128, 127);
          if (whole != state.bendWhole) {
            track.events.push_back(
                makeControl(tick, 0xC0, Category::Control, "Transpose", {whole & 0xFF}));
            state.bendWhole = whole;
            ++out.stats.bendCarryEvents;
          }
          if (rawTuning != state.bendRaw) {
            track.events.push_back(
                makeControl(tick, 0xD8, Category::Control, "Tuning", {rawTuning & 0xFF}));
            state.bendRaw = rawTuning;
            ++out.stats.bendCarryEvents;
          }
          ++fxTracks[static_cast<std::size_t>(source.index)].bendSites;
          ++out.fx.bendSites;
          break;
        }
        case ConkerEventKind::NoteOn: {
          if (event.data2 == 0) {
            ++out.stats.velocityZeroNotes;
            break;
          }
          const UseKey key{state.instrument, event.data1, event.data2};
          const auto found = useIndexByKey.find(key);
          const int useIndex = found == useIndexByKey.end() ? -1 : found->second;
          ConkerNoteSite site;
          site.track = static_cast<int>(model.tracks.size());
          site.noteOrdinal = noteOrdinal++;
          site.useIndex = useIndex;
          out.noteSites.push_back(site);
          if (useIndex < 0 || out.uses[static_cast<std::size_t>(useIndex)].sound < 0) {
            ++out.stats.unresolvedNotes;
            break;
          }
          if (key.key < 0 || key.key > 127) {
            ++out.stats.suppressedNotes;
            break;
          }
          if (options.bakeVelocity && event.data2 != state.lastExpression) {
            const int expression = bakedExpression(event.data2);
            if (expression != state.lastExpression) {
              track.events.push_back(
                  makeControl(tick, 0xA8, Category::Control, "Expression", {expression}));
              state.lastExpression = expression;
              ++out.stats.expressionEvents;
            }
          }
          const int program = modelProgramFor(bankBuilt ? &bankBuild : nullptr, useIndex);
          if (program >= 0 && program != state.lastProgram) {
            track.events.push_back(
                makeControl(tick, 0xA1, Category::Control, "ProgramChange", {program}));
            state.lastProgram = program;
            ++out.stats.programChanges;
          }
          const int gateTicks = std::max(1, toTicks(event.durationTicks));
          const GatePlan plan = planGate(gateTicks);
          const int pitchClass = ((key.key % 12) + 12) % 12;
          Event note;
          note.tick = tick;
          note.opcode = static_cast<std::uint8_t>(pitchClass * 11 + clampInt(plan.noteIndex, 0, 10));
          note.category = Category::Note;
          note.mnemonic = "Note";
          note.key = key.key;
          note.duration = std::max(plan.noteTicks, 1);
          note.deltaTime = note.duration;
          track.events.push_back(note);
          note.offset = nextNoteOffset++;
          if (!options.bakeVelocity) velocityByNoteOffset.emplace_back(note.offset, key.velocity);
          ++out.stats.notes;
          anyNote = true;
          int tieTick = note.tick + note.duration;
          for (const int tieIndex : plan.tieIndexes) {
            Event tie;
            tie.tick = tieTick;
            tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
            tie.category = Category::Tie;
            tie.mnemonic = "Tie";
            tie.key = key.key;
            tie.duration = ladderValue(tieIndex);
            tie.deltaTime = tie.duration;
            track.events.push_back(tie);
            ++out.stats.ties;
            tieTick += tie.duration;
          }
          break;
        }
        default:
          break;
      }
    }
    // An empty track is dropped unless the caller keeps it; a kept one still gets its End.
    if (!anyNote && options.mergeEmptyTracks) continue;
    const int endTick = std::max(toTicks(source.endTick), 0);
    track.events.push_back(makeControl(endTick, 0xA0, Category::End, "End", {}));
    track.endTick = endTick;
    track.reachedEnd = true;
    if (loopStartTick >= 0 && loopEndTick > loopStartTick && loopEndTick <= endTick + 1) {
      track.events.push_back(makeControl(loopStartTick, 0xC8, Category::Loop, "LoopStart", {}));
      track.events.push_back(makeControl(loopEndTick, 0xCA, Category::Loop, "LoopAgain", {}));
      track.loops = true;
      ++out.stats.loops;
    }
    std::stable_sort(track.events.begin(), track.events.end(),
                     [](const Event& a, const Event& b) { return a.tick < b.tick; });
    out.stats.emittedEvents += static_cast<int>(track.events.size());
    if (track.endTick > 0) {
      if (model.tracks.size() < 64) trackBits |= 1ull << model.tracks.size();
    }
    const int modelTrackIndex = static_cast<int>(model.tracks.size());
    for (const auto& entry : velocityByNoteOffset) {
      out.velocities.set(static_cast<std::uint8_t>(modelTrackIndex), entry.first,
                         clampInt(entry.second, edit::NoteVelocities::kMin, edit::NoteVelocities::kMax));
    }
    model.tracks.push_back(std::move(track));
  }
  if (model.tracks.empty()) {
    // A sequence can hold a track with no notes at all (a jingle that only fires an engine message). The
    // model still has to be well formed, so it gets ONE empty track that ends where the source does: an
    // import that refused here would make a whole title unopenable over a silent song.
    Track empty;
    empty.endTick = toTicks(sequence.lengthTicks);
    empty.reachedEnd = true;
    empty.events.push_back(makeControl(empty.endTick, 0xA0, Category::End, "End", {}));
    trackBits |= 1ull;
    model.tracks.push_back(std::move(empty));
    out.stats.note("model: the source carries no note at all; one empty track was emitted so the model is "
                   "well formed");
  }
  model.trackBits = trackBits;
  model.noteCount = static_cast<std::size_t>(out.stats.notes);
  out.stats.tracks = static_cast<int>(model.tracks.size());
  out.stats.loopStartTick = loopStartTick;
  out.stats.loopEndTick = loopEndTick;
  // The length at the source's tempo map, from the tempo that is in force at the song's start.
  int tempoMicros = 500000;
  for (const ConkerTrack& track : sequence.tracks) {
    for (const ConkerEvent& event : track.events) {
      if (event.kind == ConkerEventKind::Tempo) {
        tempoMicros = std::max(1, event.tempoMicrosPerQuarter);
        break;
      }
    }
    break;
  }
  int longestTicks = 0;
  for (const Track& track : model.tracks) longestTicks = std::max(longestTicks, track.endTick);
  out.stats.sequenceSeconds = static_cast<double>(longestTicks) * static_cast<double>(tempoMicros) /
                              static_cast<double>(sequence.division) / 1e6;
  model.reverbType = static_cast<std::uint16_t>(out.fx.reverbSites > 0 ? options.targetReverbType : 0);

  // ---- 4. the report ------------------------------------------------------------------------------
  out.fx.tracks = std::move(fxTracks);
  out.stats.note("source: Conker BFD compact sequence, division " + std::to_string(sequence.division) +
                 " ticks/quarter, " + std::to_string(sequence.activeTracks) + " active track(s), " +
                 std::to_string(out.stats.sourceNotes) + " note-on");
  out.stats.note("timing: " + std::to_string(out.stats.tempoEvents) + " tempo point(s) on the model's 48 "
                 "ticks/quarter grid, " + std::to_string(out.stats.notes) + " note(s), " +
                 std::to_string(out.stats.ties) + " tie(s); " +
                 std::to_string(out.stats.sequenceSeconds).substr(0, 6) + " s at the opening tempo");
  out.stats.note("players: linear velocity -> 0xA8 Expression (" +
                 std::to_string(out.stats.expressionEvents) + " site(s)), " +
                 std::to_string(out.stats.volumeEvents) + " volume and " +
                 std::to_string(out.stats.panEvents) + " pan event(s), " +
                 std::to_string(out.stats.bendCarryEvents) + " pitch-register write(s) from " +
                 std::to_string(out.fx.bendSites) + " bend site(s)");
  if (out.fx.reverbSites > 0) {
    out.stats.note("reverb: CC91 carried as 0xC2 ReverbOn + 0xEA ReverbDepth on the '" +
                   std::to_string(options.targetReverbType) + "' preset (send " +
                   std::to_string(out.fx.reverbDepthMin) + ".." + std::to_string(out.fx.reverbDepthMax) +
                   " of 127)");
  }
  if (out.fx.filterEnableSites + out.fx.filterCutoffSites + out.fx.filterSmoothingSites > 0) {
    out.stats.note("filter: the per-voice low-pass has no model home; carried in the import's effect table "
                   "only (CC33 " + std::to_string(out.fx.filterEnableSites) + ", CC34 " +
                   std::to_string(out.fx.filterCutoffSites) + " site(s) spanning cutoff " +
                   std::to_string(out.fx.cutoffMin) + ".." + std::to_string(out.fx.cutoffMax) + " of 127, CC35 " +
                   std::to_string(out.fx.filterSmoothingSites) + ")");
  }
  if (out.fx.surroundSites + out.fx.sustainSites + out.fx.prioritySites + out.fx.fxBusSites +
          out.fx.mp3Sites + out.fx.notifySites + out.fx.fadeSites + out.fx.unmappedSites >
      0) {
    out.stats.note("not carried: surround " + std::to_string(out.fx.surroundSites) + ", sustain " +
                   std::to_string(out.fx.sustainSites) + ", priority " + std::to_string(out.fx.prioritySites) +
                   ", aux-bus " + std::to_string(out.fx.fxBusSites) + ", MP3 trigger " +
                   std::to_string(out.fx.mp3Sites) + ", engine notify " + std::to_string(out.fx.notifySites) +
                   ", fades " + std::to_string(out.fx.fadeSites) + ", unmapped CC " +
                   std::to_string(out.fx.unmappedSites) + " site(s)");
  }
  if (out.stats.loopStartTick >= 0) {
    out.stats.note("loop: ticks " + std::to_string(out.stats.loopStartTick) + ".." +
                   std::to_string(out.stats.loopEndTick) + " on " + std::to_string(out.stats.loops) +
                   " track(s) (" + std::to_string(out.stats.sourceLoopPairs) + " source marker(s))");
  } else {
    out.stats.note("loop: the sequence states no loop pair");
  }
  if (out.stats.unresolvedNotes > 0) {
    out.stats.note("unresolved: " + std::to_string(out.stats.unresolvedNotes) +
                   " note(s) matched no bank sound and sound nothing (the engine would too)");
  }
  if (out.stats.velocityZeroNotes > 0) {
    out.stats.note("velocity: " + std::to_string(out.stats.velocityZeroNotes) +
                   " note-on(s) with velocity 0 are note-offs in this dialect and emit nothing");
  }
  if (out.stats.programChanges == 0 && out.hasBank) {
    out.stats.note("program: no 0xA1 was emitted (the bank built but no note resolved to a program)");
  }
  return result;
}

Result<ConkerImport> importConkerSequence(std::span<const std::uint8_t> sequenceBytes,
                                          const ConkerBank& bank, std::span<const std::uint8_t> samples,
                                          const ConkerImportOptions& options) {
  auto decoded = decodeConkerSequence(sequenceBytes);
  if (!decoded.ok()) {
    Result<ConkerImport> refused;
    refused.error = decoded.error;
    return refused;
  }
  return importConkerSequence(*decoded, bank, samples, options);
}

Result<ConkerImport> importConkerSequenceSet(const N64SetImage& set, const ConkerImportOptions& options) {
  const auto failSet = [](Code code, std::string message) {
    Result<ConkerImport> result;
    result.error = Error{code, std::move(message), 0};
    return result;
  };
  const auto control = set.blob(N64BlobKind::ConkerControl, 0);
  const auto external = set.blob(N64BlobKind::Soundfont, 0);
  const auto samples = set.blob(N64BlobKind::SampleBank, 0);
  if (control.empty() || external.empty() || samples.empty()) {
    return failSet(Code::UnsupportedValue,
                   "the set image is not a Conker set: it needs a ConkerControl blob, a Soundfont blob and a "
                   "SampleBank blob (it carries " + std::to_string(set.blobCount(N64BlobKind::ConkerControl)) +
                       "/" + std::to_string(set.blobCount(N64BlobKind::Soundfont)) + "/" +
                       std::to_string(set.blobCount(N64BlobKind::SampleBank)) + ")");
  }
  const int sequenceCount = static_cast<int>(set.blobCount(N64BlobKind::Sequence));
  if (sequenceCount <= 0) {
    return failSet(Code::NoSequence, "the set image carries no Sequence blob");
  }
  if (options.sequenceIndex < 0 || options.sequenceIndex >= sequenceCount) {
    return failSet(Code::UnsupportedValue,
                   "sequence index " + std::to_string(options.sequenceIndex) + " is outside the set's " +
                       std::to_string(sequenceCount) + " Sequence blob(s)");
  }
  const auto sequenceBytes = set.blob(N64BlobKind::Sequence, options.sequenceIndex);
  if (sequenceBytes.empty()) {
    return failSet(Code::TooSmall,
                   "Sequence blob " + std::to_string(options.sequenceIndex) + " is empty");
  }
  auto bank = parseConkerBank(control, external, samples);
  if (!bank.ok()) {
    Result<ConkerImport> refused;
    refused.error = Error{bank.error.code,
                          "the set's B1 bank could not be parsed: " + bank.error.detail,
                          bank.error.offset};
    return refused;
  }
  auto sequence = decodeConkerSequence(sequenceBytes);
  if (!sequence.ok()) {
    Result<ConkerImport> refused;
    refused.error = Error{
        sequence.error.code,
        "Sequence blob " + std::to_string(options.sequenceIndex) + ": " + sequence.error.detail,
        sequence.error.offset};
    return refused;
  }
  auto imported = importConkerSequence(*sequence, *bank, samples, options);
  if (!imported.ok()) return imported;
  imported->gameName = set.sourceName.empty() ? "Conker's Bad Fur Day" : set.sourceName;
  std::string sequenceName;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind == N64BlobKind::Sequence && blob.name.size() > 0) {
      // blobs are in table order; find the index-th Sequence blob's name
    }
  }
  std::size_t seen = 0;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind != N64BlobKind::Sequence) continue;
    if (seen++ != static_cast<std::size_t>(options.sequenceIndex)) continue;
    sequenceName = blob.name;
    break;
  }
  if (!sequenceName.empty()) {
    imported->stats.note("sequence: blob " + std::to_string(options.sequenceIndex) + " '" + sequenceName + "' (" +
                         std::to_string(sequenceBytes.size()) + " byte(s))");
  }
  imported->stats.bankUses = imported->stats.bankUses;  // kept for the report
  return imported;
}

Result<ConkerImport> importConkerSequenceSet(std::span<const std::uint8_t> setImageBytes,
                                             const ConkerImportOptions& options) {
  auto parsed = parseSetImage(setImageBytes);
  if (!parsed.ok()) {
    Result<ConkerImport> refused;
    refused.error = parsed.error;
    return refused;
  }
  return importConkerSequenceSet(*parsed, options);
}

Result<ConkerImport> importConkerSound(const ConkerBank& bank, std::span<const std::uint8_t> samples,
                                       const ConkerSoundImportOptions& options) {
  const auto failSound = [](Code code, std::string message) {
    Result<ConkerImport> result;
    result.error = Error{code, std::move(message), 0};
    return result;
  };
  if (options.sound < 0 || static_cast<std::size_t>(options.sound) >= bank.sounds.size()) {
    return failSound(Code::UnsupportedValue,
                     "sound index " + std::to_string(options.sound) + " is outside the bank's " +
                         std::to_string(bank.sounds.size()) + " sound(s)");
  }
  const ConkerSound& sound = bank.sounds[static_cast<std::size_t>(options.sound)];
  const ConkerKeyMap* keyMap =
      sound.keyMap >= 0 && static_cast<std::size_t>(sound.keyMap) < bank.keyMaps.size()
          ? &bank.keyMaps[static_cast<std::size_t>(sound.keyMap)]
          : nullptr;
  const int key = keyMap != nullptr ? std::clamp(keyMap->keyBase, 0, 127) : 60;
  const int velocity = std::clamp(options.velocity, 1, 127);
  // The bank first: the model's 0xA1 operand is the build's own program number.
  std::vector<ConkerUse> uses;
  ConkerUse use;
  use.instrument = 0;
  use.key = key;
  use.velocity = velocity;
  use.sound = options.sound;
  uses.push_back(use);
  N64BankBuild build;
  if (options.buildBank) {
    N64BankOptions bankOptions = options.bank;
    if (bankOptions.songLabel.empty()) bankOptions.songLabel = "Conker sound " + std::to_string(options.sound);
    auto built = buildConkerBank(bank, samples, uses, bankOptions);
    if (!built.ok()) {
      return failSound(built.error.code, "Conker sound " + std::to_string(options.sound) + ": " +
                                             built.error.detail);
    }
    build = std::move(*built);
  }
  // The document: one track - tempo, the sound's 0xA1 program, the note, the end.
  ConkerImport out;
  out.gameName = "Conker's Bad Fur Day";
  out.versionText = "Conker BFD (N64 compact MIDI)";
  out.stats.sourceTracks = 1;
  out.stats.sourceNotes = 1;
  out.stats.sourceTempos = 1;
  out.stats.sourceDivision = 384;
  out.stats.notePoolSize = 44;
  out.stats.bankUses = 1;
  out.stats.bankBuildAttempted = options.buildBank;
  out.stats.bankBuilt = options.buildBank && build.usesResolved > 0;
  out.hasBank = out.stats.bankBuilt;
  if (out.hasBank) {
    for (const std::string& line : build.diagnostics) out.stats.note("bank: " + line);
    out.stats.bankUsesResolved = build.usesResolved;
    out.stats.bankUsesUnresolved = build.usesUnresolved;
    out.stats.bankArticulations = static_cast<int>(build.bank.articulations.size());
    out.stats.bankSamples = build.samplesTranscoded;
    out.stats.bankSourceSampleBytes = static_cast<int>(build.sourceSampleBytes);
    out.stats.bankEncodedSampleBytes = static_cast<int>(build.encodedSampleBytes);
    out.stats.bankLoopedSamples = build.loopedSamples;
    out.stats.bankFitsAram = build.fitsAram;
    out.bank = std::move(build.bank);
    out.nativeBank.samples = std::move(build.nativeSamples);
    out.samples = std::move(build.samples);
    out.instrumentRows = std::move(build.rows);
    out.bankLabel = "Conker B1 bank: 1 row, " + std::to_string(out.stats.bankEncodedSampleBytes) +
                    " encoded bytes";
  } else {
    out.stats.note("bank: not built for this sound");
    out.bankLabel = "Conker B1 bank (not built)";
  }
  const int program = out.stats.bankBuilt ? build.modelProgram.empty() ? -1 : build.modelProgram.front() : -1;
  Sequence& model = out.sequence;
  model.ppqn = codec::akao::kPpqn;
  model.driver = SourceDriver::Akao;
  model.reverbType = 0;
  Track track;
  const long long period =
      std::llround((60000000.0 / 500000.0) * kFf7TempoDivisor);  // 120 BPM, the documented default
  track.events.push_back(makeControl(0, 0xE8, Category::Tempo, "Tempo",
                                     {static_cast<int>(period & 0xFF),
                                      static_cast<int>((period >> 8) & 0xFF)}));
  if (program >= 0) {
    track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", {program}));
    out.stats.programChanges = 1;
  }
  const int gateTicks = std::max(1, options.gateTicks);
  const GatePlan plan = planGate(gateTicks);
  const int pitchClass = ((key % 12) + 12) % 12;
  Event note;
  note.tick = 0;
  note.opcode = static_cast<std::uint8_t>(pitchClass * 11 + clampInt(plan.noteIndex, 0, 10));
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.key = key;
  note.duration = std::max(plan.noteTicks, 1);
  note.deltaTime = note.duration;
  track.events.push_back(note);
  ++out.stats.notes;
  int tieTick = note.tick + note.duration;
  for (const int tieIndex : plan.tieIndexes) {
    Event tie;
    tie.tick = tieTick;
    tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
    tie.category = Category::Tie;
    tie.mnemonic = "Tie";
    tie.key = key;
    tie.duration = ladderValue(tieIndex);
    tie.deltaTime = tie.duration;
    track.events.push_back(tie);
    ++out.stats.ties;
    tieTick += tie.duration;
  }
  track.events.push_back(makeControl(gateTicks, 0xA0, Category::End, "End", {}));
  track.endTick = gateTicks;
  track.reachedEnd = true;
  out.stats.emittedEvents = static_cast<int>(track.events.size());
  out.stats.tracks = 1;
  model.tracks.push_back(std::move(track));
  model.trackBits = 1ull;
  model.noteCount = 1;
  out.stats.tempoEvents = 1;
  out.stats.sequenceSeconds = static_cast<double>(gateTicks) * 500000.0 / 384.0 / 1e6;
  out.stats.note("sound: bank record " + std::to_string(options.sound) + ", wave " +
                 std::to_string(sound.wave) + ", key " + std::to_string(key) + " (the sound's keyBase: it "
                 "plays at its recorded rate), velocity " + std::to_string(velocity) + ", gate " +
                 std::to_string(gateTicks) + " tick(s)");
  out.stats.note("instrument 0 carries no usable key map (the records' key_map is degenerate), which is why "
                 "this route selects the sound by index - the engine's own selection");
  return Result<ConkerImport>{std::move(out), Error{}};
}

void fillN64ImportFromConker(N64Import& out, ConkerImport&& in) {
  out.sequence = std::move(in.sequence);
  out.bank = std::move(in.bank);
  out.nativeBank = std::move(in.nativeBank);
  out.samples = std::move(in.samples);
  out.instrumentRows = std::move(in.instrumentRows);
  out.velocities = std::move(in.velocities);
  out.abi = MmlAbiId::Conker;
  out.bankLabel = std::move(in.bankLabel);
  out.versionText = std::move(in.versionText);
  out.gameName = std::move(in.gameName);
  out.hasBank = in.hasBank;
  out.notePoolSize = in.stats.notePoolSize;
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (std::size_t i = 0; i < in.samples.size(); ++i) {
    const int art = in.samples[i].modelProgram;
    if (art >= 0 && static_cast<std::size_t>(art) < out.programArtIds.size()) {
      out.programArtIds[static_cast<std::size_t>(art)] = static_cast<int>(i);
    }
  }
  out.stats.keptTracks = in.stats.tracks;
  out.stats.notes = in.stats.notes;
  out.stats.ties = in.stats.ties;
  out.stats.emittedEvents = in.stats.emittedEvents;
  out.stats.tempoEvents = in.stats.tempoEvents;
  out.stats.volumeEvents = in.stats.volumeEvents;
  out.stats.expressionEvents = in.stats.expressionEvents;
  out.stats.panEvents = in.stats.panEvents;
  out.stats.reverbSendEvents = in.stats.reverbSendEvents;
  out.stats.programChanges = in.stats.programChanges;
  out.stats.pitchBendEvents = in.fx.bendSites;
  out.stats.bendCarryEvents = in.stats.bendCarryEvents;
  out.stats.priorityEvents = in.fx.prioritySites;
  out.stats.filterEvents =
      in.fx.filterEnableSites + in.fx.filterCutoffSites + in.fx.filterSmoothingSites;
  out.stats.unmappedEvents = in.fx.unmappedSites;
  out.stats.loops = in.stats.loops;
  out.stats.sequenceSeconds = in.stats.sequenceSeconds;
  out.stats.bankBuildAttempted = in.stats.bankBuildAttempted;
  out.stats.bankBuilt = in.hasBank;
  out.stats.bankRecords = 1;  // one B1 bank file
  out.stats.bankUses = in.stats.bankUses;
  out.stats.bankUsesResolved = in.stats.bankUsesResolved;
  out.stats.bankUsesUnresolved = in.stats.bankUsesUnresolved;
  out.stats.bankArticulations = in.stats.bankArticulations;
  out.stats.bankSamples = in.stats.bankSamples;
  out.stats.bankSourceSampleBytes = in.stats.bankSourceSampleBytes;
  out.stats.bankEncodedSampleBytes = in.stats.bankEncodedSampleBytes;
  out.stats.bankLoopedSamples = in.stats.bankLoopedSamples;
  out.stats.bankLoopFitSamples = in.stats.bankLoopFitSamples;
  out.stats.bankLoopDroppedSamples = in.stats.bankLoopDropSamples;
  out.stats.bankWorstSnrDb = in.stats.bankWorstSnrDb;
  out.stats.bankWorstSnrCappedAt100 = in.stats.bankWorstSnrCappedAt100;
  out.stats.bankFitsAram = in.stats.bankFitsAram;
  for (const std::string& line : in.stats.diagnostics) out.stats.note(line);
}

}  // namespace akseq::codec::n64
