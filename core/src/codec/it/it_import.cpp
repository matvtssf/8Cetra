// Akao Sequencer — Impulse Tracker (.it): the IMPORT driver (Module -> the FF7-shaped model).
//
// The contract, the timing law and the mapping ledger are in it_import.h and docs/140-it-import.md. Every
// per-tick law below is ITTECH.TXT's, cross-checked against the official 1990s player source
// (https://github.com/herrnst/impulsetracker: IT_M_EFF.INC for the effect init/update routines, IT_MUSIC.ASM
// for UpdateEnvelope/UpdateInstruments/Command*/the linear-slide tables). The citations are by routine name so
// the next round can find the lines again.
//
// The importer is two passes:
//
//   PASS 1 — the TIMELINE WALK. Orders -> rows -> ticks, exactly as the tracker plays them: Axx changes the row
//            spacing, Txx changes the BPM (emitted as 0xE8), S6x/SEx extend a row, SBx repeats one, Bxx/Cxx
//            jump/break, and a backward jump is the song loop. It produces, per channel, the cells with their
//            ABSOLUTE tick, plus the tempo lane and the global-volume lane.
//
//   PASS 2 — the CHANNEL SIMULATION. One tick at a time, per channel: IT's note/instrument/volume-column
//            interpretation, effect memories and per-tick updates, the three envelopes (25 points, sustain,
//            loop, fade), the LFOs (vibrato/tremolo/panbrello/sample autovibrato), slides and glides. Every
//            value the model has no byte for is BAKED as an event: 0xA3 level, 0xAA pan, 0xD8 tuning and 0xA4
//            pitch slides. Notes learn their sounding span when they stop, and are emitted as Note + Tie
//            events afterwards so their duration is the span the audio actually has.
//
// What is deliberately NOT here: the sample bytes (it_bank.cpp), the file format (it_module.cpp), the output
// direction (it_write.cpp). This file is the only one that knows the canonical model.

#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_filter.h"
#include "akseq/codec/it/it_lfo_map.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/song_edit.h"  // edit::periodForBpm: the one tempo law

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::it {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;
using codec::akao::VoiceKind;

// ---- the effect column's letters, as ITTECH.TXT numbers them ---------------------------------------------
constexpr int kFxA = 1;
constexpr int kFxB = 2;
constexpr int kFxC = 3;
constexpr int kFxD = 4;
constexpr int kFxE = 5;
constexpr int kFxF = 6;
constexpr int kFxG = 7;
constexpr int kFxH = 8;
constexpr int kFxI = 9;
constexpr int kFxJ = 10;
constexpr int kFxK = 11;
constexpr int kFxL = 12;
constexpr int kFxM = 13;
constexpr int kFxN = 14;
constexpr int kFxO = 15;
constexpr int kFxP = 16;
constexpr int kFxQ = 17;
constexpr int kFxR = 18;
constexpr int kFxS = 19;
constexpr int kFxT = 20;
constexpr int kFxU = 21;
constexpr int kFxV = 22;
constexpr int kFxW = 23;
constexpr int kFxX = 24;
constexpr int kFxY = 25;
constexpr int kFxZ = 26;

// S subcommands.
constexpr int kSubS3 = 3;   // set vibrato waveform
constexpr int kSubS4 = 4;   // set tremolo waveform
constexpr int kSubS5 = 5;   // set panbrello waveform
constexpr int kSubS6 = 6;   // pattern delay, x ticks
constexpr int kSubS7 = 7;   // instrument controls (S70..S7C)
constexpr int kSubS8 = 8;   // set pan
constexpr int kSubS9 = 9;   // surround / reverb switches
constexpr int kSubSA = 10;  // high sample offset
constexpr int kSubSB = 11;  // pattern loop
constexpr int kSubSC = 12;  // note cut after x ticks
constexpr int kSubSD = 13;  // note delay x ticks
constexpr int kSubSE = 14;  // pattern delay, x rows
constexpr int kSubSF = 15;  // MIDI macro select

// ---- limits and conversions ------------------------------------------------------------------------------

// IT's linear-slide unit: 768 per octave, 64 per semitone (ITTECH.TXT "Mathematics": frequency * 2^(slide/768)).
constexpr double kItSlideUnitsPerSemitone = 64.0;
// The model's 0xD8 Tuning unit: raw/128 octave -> 12/128 = 0.09375 semitone = 9.375 cents (player.cpp 0xD8).
constexpr double kItTuningUnitSemitones = 0.09375;
constexpr double kItTuningMaxSemitones = 127.0 * kItTuningUnitSemitones;
constexpr int kItPitchSlideOperandMax = 127;

constexpr double kPi = 3.141592653589793;
constexpr std::array<int, 9> kItVolumePortaTable = {1, 4, 8, 16, 32, 64, 96, 128, 255};
// IT's Amiga-slide base period at C-5: period = 1712 * 2^(-(note - 60)/12) (IT_MUSIC.ASM PitchSlide*Amiga).
constexpr double kItAmigaC5Period = 1712.0;
// ITTECH.TXT flags bit 4 (Old Effects): H's vibrato depth is doubled (InitCommandH adds AH to itself).
constexpr int kOldEffectsVibratoDepthScale = 2;

// ---- small helpers ---------------------------------------------------------------------------------------

int clampInt(int value, int low, int high) { return value < low ? low : (value > high ? high : value); }

double clampDouble(double value, double low, double high) {
  return value < low ? low : (value > high ? high : value);
}

// ASM `SAR AX, n`: C++20 defines signed >> as an arithmetic shift, so this is the exact equivalent (a division
// would round toward zero and disagree with IT at negative values).
int sar8(int value) { return value >> 8; }

bool containsAsciiCaseInsensitive(const std::string& haystack, const char* needle) {
  const std::size_t needleLength = std::char_traits<char>::length(needle);
  if (needleLength == 0 || haystack.size() < needleLength) return false;
  const auto lower = [](char c) -> char {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  };
  for (std::size_t i = 0; i + needleLength <= haystack.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < needleLength; ++j) {
      if (lower(haystack[i + j]) != lower(needle[j])) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

// ---- the model's note-length ladder (the NDS import's scheme) --------------------------------------------

int ladderIndexFor(int span) {
  const auto& table = codec::akao::deltaTimeTable();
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

int ladderValue(int index) {
  const auto& table = codec::akao::deltaTimeTable();
  if (index < 0 || index >= static_cast<int>(table.size())) return 0;
  return static_cast<int>(table[static_cast<std::size_t>(index)]);
}

int shortestLadderIndex() {
  const auto& table = codec::akao::deltaTimeTable();
  int best = 0;
  for (int i = 1; i < static_cast<int>(table.size()); ++i) {
    if (static_cast<int>(table[static_cast<std::size_t>(i)]) <
        static_cast<int>(table[static_cast<std::size_t>(best)])) {
      best = i;
    }
  }
  return best;
}

// ---- event constructors ----------------------------------------------------------------------------------

Event makeControl(int tick, std::uint8_t opcode, Category category, const char* mnemonic,
                  std::initializer_list<int> operands) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t index = 0;
  std::int32_t packed = 0;
  for (const int operand : operands) {
    if (index < event.raw.size()) {
      event.raw[index] = static_cast<std::uint8_t>(operand & 0xFF);
      packed |= static_cast<std::int32_t>(operand & 0xFF) << (8 * static_cast<int>(index));
    }
    ++index;
  }
  event.operand = packed;
  event.signedOperand = (packed & 0x80) ? packed - 0x100 : packed;
  return event;
}

Event makeTempo(int tick, std::uint16_t period) {
  Event event;
  event.tick = tick;
  event.opcode = 0xE8;
  event.category = Category::Tempo;
  event.mnemonic = "Tempo";
  event.operandBytes = 2;
  event.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
  event.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
  event.operand = period;
  return event;
}

// ---- IT's LFO waveform tables (ITTECH.TXT "Internal Tables") --------------------------------------------
//
// All three LFOs read one 256-entry table selected by the waveform byte:
//   0 sine        FineSineData            round(64 * sin(2*pi*i/256))
//   1 ramp down   FineRampDownData        64 - round(i/2)
//   2 square      FineSquareWave          128 x +64, then 128 x 0
//   3 random      a new value on every tick (and, for panbrello, the "speed" is a delay)
//
// IT's user manual lists S3x as "0 sine, 1 square, 2 ramp down", but the actual table order (and the sample
// header's own ViT byte) is sine, ramp-down, square: the source is the authority (docs/140 §4).
int itSine64(int index) {
  const double radians = 2.0 * kPi * static_cast<double>(index & 0xFF) / 256.0;
  return static_cast<int>(std::lround(64.0 * std::sin(radians)));
}

int itLfoWave(int waveform, int position) {
  const int pos = position & 0xFF;
  switch (waveform & 3) {
    case 0: return itSine64(pos);
    case 1: return 64 - ((pos + 1) / 2);   // FineRampDownData, round-half-up: entry 1 is 63
    case 2: return pos < 128 ? 64 : 0;
    default: return 0;                     // random: the caller substitutes its deterministic sequence
  }
}

// A deterministic pseudo-random value in [-64, 64]: IT's random waveforms. The sequence is a pure function of
// (track, tick, kind), so the same module always imports to the same bytes (docs/140 §4 — IT seeds its own
// `Random` from the timer, which a deterministic importer cannot reproduce).
int itRandomWave(int track, int tick, int kind) {
  std::uint32_t x = 0x9E3779B9u * static_cast<std::uint32_t>(track * 4 + kind + 1) +
                    static_cast<std::uint32_t>(tick) * 0x85EBCA6Bu;
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return static_cast<int>((x >> 8) & 0x7Fu) - 64;
}

int itWaveValue(int waveform, int position, int track, int tick, int kind) {
  if ((waveform & 3) == 3) return itRandomWave(track, tick, kind);
  return itLfoWave(waveform, position);
}

// IT's LFO amplitude law (InitCommandH/R/Y, CommandH/R/Y, UpdateVibrato): `delta = (wave * depth * 4 + 128)
// >> 8`, wave in -64..64. For the pitch LFOs the result is in linear-slide units (64 per semitone); for the
// volume LFO it is 0..64 volume units; for panbrello 0..64 pan units.
int itLfoDelta(int wave, int depth) { return (wave * depth * 4 + 128) >> 8; }

// ---- the envelope runner ---------------------------------------------------------------------------------
//
// One IT envelope, evaluated exactly as IT_MUSIC.ASM `UpdateEnvelope` does:
//   * linear interpolation between nodes, one node-tick per sequencer tick;
//   * a SUSTAIN loop holds while the note is keyed and releases at key-off;
//   * a NORMAL loop runs after the sustain loop is released (or from the start with no sustain loop);
//   * running off the last node without a loop turns the envelope off — for the volume envelope that is what
//     starts the note fade in IT (UpdateInstruments rule 3).
struct EnvelopeRunner {
  bool enabled = false;
  bool loopEnabled = false;
  bool sustainEnabled = false;
  int pointCount = 0;
  std::array<int, kEnvelopePoints> ticks{};
  std::array<int, kEnvelopePoints> values{};
  int loopBegin = 0;
  int loopEnd = 0;
  int sustainBegin = 0;
  int sustainEnd = 0;

  int node = 0;
  int position = 0;
  int endPosition = 0;
  double value = 0.0;
  double delta = 0.0;
  bool released = false;
  bool finished = false;

  // Returns true when the envelope is a FILTER envelope (pitch-envelope bit 7): its values are filter
  // coefficients, not pitch, so the caller reports it and leaves it disabled.
  bool configure(const Envelope& envelope) {
    enabled = envelope.enabled;
    loopEnabled = envelope.loopEnabled;
    sustainEnabled = envelope.sustainEnabled;
    pointCount = clampInt(envelope.pointCount, 0, kEnvelopePoints);
    for (int i = 0; i < pointCount; ++i) {
      ticks[static_cast<std::size_t>(i)] = envelope.points[static_cast<std::size_t>(i)].tick;
      values[static_cast<std::size_t>(i)] = envelope.points[static_cast<std::size_t>(i)].value;
    }
    const int last = pointCount > 0 ? pointCount - 1 : 0;
    loopBegin = clampInt(envelope.loopBegin, 0, last);
    loopEnd = clampInt(envelope.loopEnd, 0, last);
    sustainBegin = clampInt(envelope.sustainBegin, 0, last);
    sustainEnd = clampInt(envelope.sustainEnd, 0, last);
    if (pointCount < 2) enabled = false;
    if (envelope.filter) {
      enabled = false;
      return true;
    }
    return false;
  }

  void restart() {
    released = false;
    finished = !enabled;
    node = 0;
    position = pointCount > 0 ? ticks[0] : 0;
    value = pointCount > 0 ? static_cast<double>(values[0]) : 0.0;
    setSegment(0);
  }

  void release() { released = true; }
  [[nodiscard]] bool running() const noexcept { return enabled && !finished; }

  void setSegment(int at) {
    node = clampInt(at, 0, pointCount > 0 ? pointCount - 1 : 0);
    if (node + 1 >= pointCount) {
      position = node < pointCount ? ticks[static_cast<std::size_t>(node)] : 0;
      endPosition = position;
      value = node < pointCount ? static_cast<double>(values[static_cast<std::size_t>(node)]) : 0.0;
      delta = 0.0;
      return;
    }
    const int startTick = ticks[static_cast<std::size_t>(node)];
    const int nextTick = ticks[static_cast<std::size_t>(node + 1)];
    position = startTick;
    endPosition = nextTick;
    value = static_cast<double>(values[static_cast<std::size_t>(node)]);
    const int span = nextTick - startTick;
    delta = span > 0 ? (static_cast<double>(values[static_cast<std::size_t>(node + 1)]) -
                        static_cast<double>(values[static_cast<std::size_t>(node)])) /
                           static_cast<double>(span)
                     : 0.0;
  }

  // The value at `position`, evaluated from the node values rather than accumulated: a long envelope has up to
  // 10,000 ticks and repeated `value += delta` drifts in the last bit, which flipped a level by one step at a
  // node in the test (63 instead of 64). This is exact whenever the segment divides evenly.
  [[nodiscard]] double interpolatedValue() const {
    if (node + 1 >= pointCount) return node < pointCount ? static_cast<double>(values[static_cast<std::size_t>(node)]) : 0.0;
    const int startTick = ticks[static_cast<std::size_t>(node)];
    const int endTick = ticks[static_cast<std::size_t>(node + 1)];
    const int span = endTick - startTick;
    if (span <= 0) return static_cast<double>(values[static_cast<std::size_t>(node + 1)]);
    const double fraction = static_cast<double>(position - startTick) / static_cast<double>(span);
    return static_cast<double>(values[static_cast<std::size_t>(node)]) +
           (static_cast<double>(values[static_cast<std::size_t>(node + 1)]) -
            static_cast<double>(values[static_cast<std::size_t>(node)])) *
               fraction;
  }

  void step() {
    if (!running()) return;
    int loopStart = -1;
    int loopEndNode = -1;
    if (sustainEnabled && !released) {
      loopStart = sustainBegin;
      loopEndNode = sustainEnd;
    } else if (loopEnabled) {
      loopStart = loopBegin;
      loopEndNode = loopEnd;
    }
    // THE LOOP'S LAST NODE IS HELD, NOT DESCENDED PAST. IT's loop is the node RANGE loopBegin..loopEnd; the
    // segment from loopEnd to loopEnd+1 is not part of the loop. Once the current node is loopEnd and its tick
    // has been reached, the next tick replays from loopBegin. (Stepping through that segment is what made a
    // sustained note sag to zero and jump back, instead of holding, and it played the release segment once per
    // sustain cycle.)
    if (loopStart >= 0 && loopEndNode >= loopStart) {
      const int endNode = clampInt(loopEndNode, 0, pointCount > 0 ? pointCount - 1 : 0);
      if (node >= endNode && position >= ticks[static_cast<std::size_t>(endNode)]) {
        setSegment(loopStart);
        if (loopStart < endNode && position < endPosition) {
          ++position;
          value = interpolatedValue();
        }
        return;
      }
    }
    if (position < endPosition) {
      ++position;
      value = interpolatedValue();
      return;
    }
    const int next = node + 1;
    if (next >= pointCount) {
      finished = true;
      return;
    }
    setSegment(next);
  }
};

// ---- the per-channel simulation state --------------------------------------------------------------------

struct NoteRecord {
  int tick = 0;
  int modelKey = 0;
  int endTick = -1;
  int velocity = 127;
  int program = -1;
  // THE SOURCE IDENTITY (for NNA): the module instrument and sample this note was played with. The sound's
  // end is decided later by the new note's New Note Action, which needs to know whether the old sample is a
  // one-shot (continue can let it ring) or a loop (continue would ring forever in this one-note-per-track
  // model).
  int instrumentNumber = 0;
  int sampleNumber = 0;
  // Instrument initial filter defaults (`IFC`/`IFR` bit 7 set), -1 when unset.
  int initialFilterCutoff = -1;
  int initialFilterResonance = -1;
};

struct Lfo {
  bool active = false;
  int waveform = 0;
  int position = 0;
  int speed = 0;
  int depth = 0;
};

struct ChannelState {
  std::size_t nextSlot = 0;
  int rowTick = 0;
  int rowTicks = 0;
  int rowEffect = 0;
  int rowParam = 0;
  bool rowNoteData = false;  // a note column byte was present in this row (Qxy counter init rule)
  // THE MIDI MACRO SELECTOR AND THE FILTER STATE (docs/221). `SFx` selects which parametered macro the
  // channel's `Z00`-`Z7F` commands run (SF0 by default). The two values are IT's per-channel filter state:
  // a Zxx that sets the same value again emits no new model event, so a static filter does not bloat the
  // lane. IT starts with the filter open (cutoff 127, no resonance) - the bypass values it documents.
  int activeParameteredMacro = 0;
  int filterCutoff = 127;
  int filterResonance = 0;
  int dataTick = 0;
  bool dataPending = false;
  int pendingNote = kNone;
  int pendingInstrument = kNone;
  int pendingVolume = kNone;

  bool noteActive = false;
  bool releasing = false;
  bool slurActive = false;   // the sounding note was retuned by a GFF slur (0xCC emitted, 0xCD owes)
  bool rowSlurred = false;   // this row IS a GFF slur (so its G cell counts as carried and no 0xA1 is sent)
  int noteRecord = -1;
  int noteStartTick = 0;
  int scheduledCutTick = -1;
  int activeNna = 0;  // NNA of the currently sounding note (instrument's +0x11 or S73..S76 override)
  int writtenNote = -1;
  int modelKey = -1;
  int glideTargetKey = -1;
  int instrument = 0;
  int sampleNumber = 0;
  int sampleIndex = -1;
  int instrumentIndex = -1;
  int program = -1;
  int noteVolume = 64;
  int velocity = 127;
  int channelVolume = 64;
  int globalVolume = 128;
  double panBase = 32.0;
  int sampleGlobalVolume = 64;
  int instrumentGlobalVolume = 128;
  bool linearSlides = true;
  bool oldEffects = false;
  bool linkEffectMemory = false;
  int separation = 128;
  bool usesDrumMaterial = false;

  EnvelopeRunner volumeEnv;
  EnvelopeRunner panEnv;
  EnvelopeRunner pitchEnv;
  bool volumeEnvForcedOff = false;
  bool panEnvForcedOff = false;
  bool pitchEnvForcedOff = false;
  bool volumeBaked = false;
  int fadeOut = 0;
  int fadeLevel = 1024;
  bool fadeActive = false;

  Lfo vibrato;
  Lfo tremolo;
  Lfo panbrello;
  int vibratoSpeedMemory = 0;
  int vibratoDepthMemory = 0;
  int tremoloSpeedMemory = 0;
  int tremoloDepthMemory = 0;
  int panbrelloSpeedMemory = 0;
  int panbrelloDepthMemory = 0;
  double vibratoSemitones = 0.0;
  int tremoloVolume = 0;
  int panbrelloPan = 0;

  // THE NATIVE LFO MAPPING (user 2026-10-24: "vibrato should be mapping to its own effect not baking to the
  // pitch wheel (tremolo and vibrato should be their own effects with their own tabs which we should be able
  // to wire to)"). These fields describe what the row ASKS FOR; `syncNativeLfos` turns the difference against
  // what has already been emitted into 0xB4/0xB5/0xB6 (vibrato), 0xB8/0xB9/0xBA (tremolo) and
  // 0xBC/0xBD/0xBE (pan LFO) events, which is what gives the rack its own Vibrato/Tremolo/Pan tabs.
  bool vibratoWanted = false;
  int vibratoWantedSpeed = 0;        // IT's x nibble (H/U/R)
  int vibratoWantedDepthUnits = 0;   // IT's depth after its own init (y*4 for H, y for U, Old Effects doubled)
  bool nativeVibratoActive = false;
  int nativeVibratoRate = -1;
  int nativeVibratoShape = -1;
  int nativeVibratoDepth = -1;
  bool tremoloWanted = false;
  int tremoloWantedSpeed = 0;
  int tremoloWantedDepthUnits = 0;   // y*2 (InitCommandR: ShL AH,1)
  bool nativeTremoloActive = false;
  int nativeTremoloRate = -1;
  int nativeTremoloShape = -1;
  int nativeTremoloDepth = -1;
  bool panLfoWanted = false;
  int panLfoWantedSpeed = 0;
  int panLfoWantedDepthUnits = 0;    // y*2 (InitCommandY: ShL AH,1)
  bool nativePanLfoActive = false;
  int nativePanLfoRate = -1;
  int nativePanLfoShape = -1;
  int nativePanLfoDepth = -1;

  bool autovibratoActive = false;
  int autovibratoWaveform = 0;
  int autovibratoSpeed = 0;
  int autovibratoDepth = 0;
  int autovibratoRate = 0;
  int autovibratoPosition = 0;
  int autovibratoAccum = 0;
  double autovibratoSemitones = 0.0;

  double linearPitch = 0.0;
  int pitchSlideUnits = 0;
  bool glideActive = false;
  int glideUnits = 0;
  double glideSemitones = 0.0;
  double amigaPeriod = 1.0;
  double amigaBasePeriod = 1.0;
  double amigaTargetPeriod = 1.0;
  bool amigaGlide = false;
  bool arpeggioActive = false;
  int arpeggioX = 0;
  int arpeggioY = 0;
  int arpeggioBase = 0;
  int arpeggioOffset = 0;

  int volumeSlidePerTick = 0;
  int fineVolume = 0;
  int channelVolumeSlide = 0;
  int panSlide = 0;
  bool tremorActive = false;
  int tremorOnTicks = 1;
  int tremorOffTicks = 1;
  int tremorCounter = 1;
  bool tremorOn = true;
  bool retriggerActive = false;
  int retriggerInterval = 1;
  int retriggerCounter = 0;
  int retriggerVolumeDelta = 0;
  int retriggerNumerator = 1;
  int retriggerDenominator = 1;
  int sampleOffset = 0;
  bool volumeColumnVibrato = false;

  int memoryD = 0;
  int memoryEFG = 0;
  int memoryG = 0;
  int memoryI = 0;
  int memoryJ = 0;
  int memoryM = 0;
  int memoryN = 0;
  int memoryO = 0;
  int memoryX = 0;
  int retriggerMemory = 0;
  int volumeColumnMemory = 0;
  int volumeColumnPitchMemory = 0;
  int volumeColumnPortaSpeed = 0;

  int lastLevel = -1;
  int lastPan = -1;
  int lastTuning = 0;
  int emittedSlide = 0;
  std::array<std::uint8_t, 8> emittedAdsr{};
  bool adsrKnown = false;
  bool started = false;
  int channelEndTick = 0;
};

// ---- the effect-name tables (English, like every driver's report) ---------------------------------------

constexpr std::array<const char*, 26> kEffectNames = {
    "A set speed",        "B position jump",     "C pattern break",       "D volume slide",
    "E portamento down",  "F portamento up",     "G tone portamento",     "H vibrato",
    "I tremor",           "J arpeggio",          "K vibrato + volslide",  "L toneporta + volslide",
    "M channel volume",   "N channel volslide",  "O sample offset",       "P pan slide",
    "Q retrigger",        "R tremolo",           "S subcommand",          "T set tempo",
    "U fine vibrato",     "V global volume",     "W global volslide",     "X set pan",
    "Y panbrello",        "Z filter / macro",
};

constexpr std::array<const char*, 16> kSubcommandNames = {
    "S0x (unused)",         "S1x glissando",       "S2x finetune",        "S3x vibrato waveform",
    "S4x tremolo waveform", "S5x panbrello wave",  "S6x pattern delay",   "S7x instrument control",
    "S8x set pan",          "S9x surround/reverb", "SAx high offset",     "SBx pattern loop",
    "SCx note cut",         "SDx note delay",      "SEx pattern delay",   "SFx MIDI macro",
};

constexpr std::array<const char*, 10> kVolumeColumnNames = {
    "set volume",       "fine volume up",    "fine volume down", "volume slide up",   "volume slide down",
    "pitch slide down", "pitch slide up",    "set panning",      "tone portamento",   "vibrato depth",
};

constexpr std::array<const char*, static_cast<std::size_t>(ItLfoClass::Count)> kLfoNames = {
    "vibrato", "tremolo", "panbrello", "sample autovibrato",
};

// ---- pass 1: the timeline walk --------------------------------------------------------------------------

struct RowSlot {
  int tick = 0;
  int rowTicks = 1;
  int note = kNone;
  int instrument = kNone;
  int volume = kNone;
  int effect = 0;
  int param = 0;
  int dataDelay = 0;
};

struct TimelineWalk {
  std::array<std::vector<RowSlot>, kMaxChannels> slots;
  std::vector<std::pair<int, int>> tempoChanges;         // (tick, BPM), excluding the initial tempo
  std::vector<std::pair<int, int>> globalVolumeChanges;  // (tick, 0..128), excluding the header value
  int songEndTick = 0;
  int loopStartTick = -1;
  int loopEndTick = -1;
  bool hasLoop = false;
  bool capped = false;
  int rowsWalked = 0;
  int orderVisits = 0;
  int patternLoops = 0;
  int maxPatternChannels = 0;  // the widest channel span any visited pattern addresses
};

int itLetterOf(int effectByte) { return (effectByte >= 1 && effectByte <= 26) ? effectByte : -1; }

TimelineWalk walkTimeline(const Module& module, ItImportStats& stats, std::vector<std::string>& diagnostics) {
  TimelineWalk walk;
  const Header& header = module.header;
  // THE "PLAY THE PATTERN" MODULES. A few of the user's files (hihat.it, hsnare.it, fflbbass.it) carry an order
  // list whose first entry is 255 — no playable order at all; the tracker user auditions PATTERN 0 and the
  // user's reference render is exactly that audition. Falling back to one pass of pattern 0 is what makes
  // those files sound; the diagnostic names the fallback and no loop is emitted.
  std::vector<std::uint8_t> fallbackOrders;
  bool usingFallbackOrders = false;
  // THE PATTERNLESS SAMPLE/KIT MODULES. A handful of the user's files (hihat.it) are sample auditions: no
  // order entry, and no pattern cell at all. There is no music to map, but the file DOES sound (the user's
  // reference WAV for hihat is the sample itself). Import one audition note of the first reachable sample for
  // its own natural length so the module is not silent; the diagnostic says exactly what this is.
  const bool hasPatternContent = [&module]() {
    for (const Pattern& pattern : module.patterns) {
      if (!pattern.present) continue;
      for (const Row& row : pattern.rowsData) {
        for (const Cell& entry : row.cells) {
          if (entry.note != kNone || entry.volume != kNone) return true;
        }
      }
    }
    return false;
  }();
  if (!hasPatternContent && !module.samples.empty()) {
    const bool sampleMode = !module.header.useInstruments;
    int sampleNumber = 0;
    int writtenKey = 60;  // C-5: the model's unity key is key 72
    int instrumentNumber = 0;
    if (sampleMode) {
      for (int i = 0; i < static_cast<int>(module.samples.size()); ++i) {
        if (module.samples[static_cast<std::size_t>(i)].present) {
          sampleNumber = i + 1;
          break;
        }
      }
    } else {
      for (int i = 0; i < static_cast<int>(module.instruments.size()) && sampleNumber == 0; ++i) {
        const Instrument& instrument = module.instruments[static_cast<std::size_t>(i)];
        if (!instrument.present) continue;
        instrumentNumber = i + 1;
        if (instrument.keyboardSample[60] > 0) {
          sampleNumber = instrument.keyboardSample[60];
          writtenKey = 60;
        } else {
          for (int key = 0; key < kKeyboardKeys; ++key) {
            if (instrument.keyboardSample[static_cast<std::size_t>(key)] > 0) {
              sampleNumber = instrument.keyboardSample[static_cast<std::size_t>(key)];
              writtenKey = key;
              break;
            }
          }
        }
      }
    }
    if (sampleNumber > 0 && sampleNumber <= static_cast<int>(module.samples.size())) {
      const Sample& sample = module.samples[static_cast<std::size_t>(sampleNumber - 1)];
      const double rate = sample.c5Speed > 0 ? static_cast<double>(sample.c5Speed) : 44100.0;
      const double seconds = static_cast<double>(sample.lengthFrames) / rate;
      const int tempo = clampInt(module.header.initialTempo, 32, 255);
      int ticks = static_cast<int>(std::lround(seconds * static_cast<double>(tempo) * 2.0 / 5.0));
      ticks = clampInt(ticks, std::max(1, module.header.initialSpeed), 600);
      RowSlot audition;
      audition.tick = 0;
      audition.rowTicks = ticks;
      audition.note = writtenKey;
      audition.instrument = sampleMode ? sampleNumber : instrumentNumber;
      walk.slots[0].push_back(audition);
      walk.songEndTick = ticks;
      ++stats.rowsWalked;
      ++stats.patternsWalked;
      ++stats.sourceCells;
      diagnostics.push_back(
          "pattern data: the module has no pattern cells at all (a sample/kit module with no playable "
          "order); one audition note of its first reachable sample is imported for its natural length so the "
          "file is not silent (orders len " + std::to_string(module.orders.size()) + ")");
      stats.timelineTicks = ticks;
      return walk;
    }
  }
  const int carriedPatterns = static_cast<int>(module.patterns.size());
  const bool hasPlayableOrder = [&module, carriedPatterns]() {
    for (const std::uint8_t order : module.orders) {
      if (order == kOrderSkip || order == kOrderEnd) continue;
      if (static_cast<int>(order) < carriedPatterns) return true;
    }
    return false;
  }();
  if (!hasPlayableOrder && !module.patterns.empty()) {
    fallbackOrders = {0, static_cast<std::uint8_t>(kOrderEnd)};
    usingFallbackOrders = true;
    diagnostics.push_back("orders: the module has NO playable order entry (the list is empty, starts with "
                          "end/skip markers, or names patterns the module does not carry); PATTERN 0 is "
                          "imported once so the module is auditionable, with no loop");
  }
  const std::vector<std::uint8_t>& orders = usingFallbackOrders ? fallbackOrders : module.orders;
  (void)usingFallbackOrders;
  const int orderCount = static_cast<int>(orders.size());
  const int patternCount = static_cast<int>(module.patterns.size());

  int speed = clampInt(header.initialSpeed, 1, 255);
  int tempo = clampInt(header.initialTempo, 32, 255);
  int globalVolume = clampInt(header.globalVolume, 0, 128);
  int tick = 0;
  int orderIndex = 0;
  int row = 0;
  std::array<int, kMaxChannels> sbLoopRow{};
  std::array<int, kMaxChannels> sbCounter{};
  std::array<int, kMaxChannels> sbStartSet{};
  std::array<bool, kMaxChannels> mutedChannelSeen{};
  std::vector<std::vector<int>> firstPassRowTick(static_cast<std::size_t>(std::max(orderCount, 0)));
  std::vector<int> firstPassOrderTick(static_cast<std::size_t>(std::max(orderCount, 0)), -1);
  int memoryW = 0;

  const auto capReached = [&](const std::string& reason) {
    walk.capped = true;
    stats.capsBound = true;
    diagnostics.push_back("timeline: " + reason + "; the timeline is truncated there");
  };

  bool stopped = false;
  while (!stopped) {
    if (tick > kItMaxTimelineTicks) {
      capReached("the timeline exceeded the " + std::to_string(kItMaxTimelineTicks) + "-tick cap");
      walk.songEndTick = tick;
      break;
    }
    if (walk.rowsWalked > kItMaxRowsWalked) {
      capReached("the walk exceeded the " + std::to_string(kItMaxRowsWalked) + "-row cap");
      walk.songEndTick = tick;
      break;
    }
    if (walk.orderVisits > kItMaxOrderVisits) {
      capReached("the walk exceeded the " + std::to_string(kItMaxOrderVisits) + "-order cap");
      walk.songEndTick = tick;
      break;
    }
    if (orderIndex < 0 || orderIndex >= orderCount) {
      walk.songEndTick = tick;
      break;
    }
    const int orderValue = static_cast<int>(orders[static_cast<std::size_t>(orderIndex)]);
    if (orderValue == static_cast<int>(kOrderEnd)) {
      walk.songEndTick = tick;
      break;
    }
    if (orderValue == static_cast<int>(kOrderSkip)) {
      ++orderIndex;
      ++walk.orderVisits;
      continue;
    }
    if (orderValue >= patternCount) {
      // A malformed order entry is SKIPPED (as a player has to), not fatal: HISS.IT lists [1, 0, 255] with one
      // pattern, and pattern 0 is real music — ending the walk there silenced the song.
      diagnostics.push_back("order " + std::to_string(orderIndex) + " names pattern " +
                            std::to_string(orderValue) + ", which the module does not carry; the entry is "
                            "skipped");
      ++orderIndex;
      row = 0;
      continue;
    }
    const Pattern& pattern = module.patterns[static_cast<std::size_t>(orderValue)];
    const int patternRows = std::max(pattern.rows, 1);
    // First visit to this ORDER POSITION — it may be entered at a nonzero row by Bxx+Cxx or a pattern break,
    // so the first-pass map is allocated on the order's first visit, not on row 0.
    if (firstPassOrderTick[static_cast<std::size_t>(orderIndex)] < 0) {
      ++walk.orderVisits;
      ++stats.patternsWalked;
      firstPassOrderTick[static_cast<std::size_t>(orderIndex)] = tick;
      firstPassRowTick[static_cast<std::size_t>(orderIndex)].assign(static_cast<std::size_t>(patternRows), -1);
    }
    if (row >= patternRows) {
      row = 0;
      ++orderIndex;
      while (orderIndex < orderCount &&
             orders[static_cast<std::size_t>(orderIndex)] == kOrderSkip) {
        ++orderIndex;
      }
      continue;
    }

    ++walk.rowsWalked;
    ++stats.rowsWalked;
    const int rowStart = tick;
    if (row < static_cast<int>(firstPassRowTick[static_cast<std::size_t>(orderIndex)].size()) &&
        firstPassRowTick[static_cast<std::size_t>(orderIndex)][static_cast<std::size_t>(row)] < 0) {
      firstPassRowTick[static_cast<std::size_t>(orderIndex)][static_cast<std::size_t>(row)] = rowStart;
    }
    const int channels = clampInt(pattern.channels, 0, kMaxChannels);
    walk.maxPatternChannels = std::max(walk.maxPatternChannels, channels);

    // ---- 1. Axx changes this row's own length (IT applies it as the row starts). Highest channel wins.
    int rowSpeed = speed;
    for (int channel = 0; channel < channels; ++channel) {
      const Cell& cell = pattern.cell(row, channel);
      if (itLetterOf(cell.effect) == kFxA && cell.param != 0) {
        rowSpeed = clampInt(cell.param, 1, 255);
        ++stats.effects[static_cast<std::size_t>(kFxA - 1)].seen;
        ++stats.effects[static_cast<std::size_t>(kFxA - 1)].carried;
        ++stats.speedChanges;
      }
    }
    speed = rowSpeed;

    // ---- 2. Timing/global scans: S6x ticks, SEx rows, B/C, SB, T, V/W.
    int extraTicks = 0;
    int extraRows = 0;
    int jumpOrder = -1;
    int breakRow = -1;
    int patternLoopJumpRow = -1;
    int tempoParam = -1;
    int globalVolumeSet = -1;
    int globalVolumeSlideParam = -2;
    for (int channel = 0; channel < channels; ++channel) {
      const Cell& cell = pattern.cell(row, channel);
      if (!cell.empty()) ++stats.sourceCells;
      const int letter = itLetterOf(cell.effect);
      if (cell.effect > 26) {
        ++stats.undefinedEffects;
        ++stats.droppedEvents;
        diagnostics.push_back("effect byte " + std::to_string(cell.effect) +
                              " is not an IT effect letter (1..26); the cell has no effect");
        continue;
      }
      if (letter < 0 || cell.effect == 0) continue;
      switch (letter) {
        case kFxB:
          jumpOrder = clampInt(cell.param, 0, 255);
          ++stats.effects[static_cast<std::size_t>(kFxB - 1)].seen;
          ++stats.effects[static_cast<std::size_t>(kFxB - 1)].carried;
          break;
        case kFxC:
          breakRow = clampInt(cell.param, 0, 255);
          ++stats.effects[static_cast<std::size_t>(kFxC - 1)].seen;
          ++stats.effects[static_cast<std::size_t>(kFxC - 1)].carried;
          break;
        case kFxS: {
          const int sub = (cell.param >> 4) & 0x0F;
          const int value = cell.param & 0x0F;
          if (sub == kSubS6) {
            extraTicks += value;
            ++stats.patternDelays;
            ++stats.effects[static_cast<std::size_t>(kFxS - 1)].seen;
            ++stats.effects[static_cast<std::size_t>(kFxS - 1)].carried;
            ++stats.subcommands[static_cast<std::size_t>(kSubS6)].seen;
            ++stats.subcommands[static_cast<std::size_t>(kSubS6)].carried;
          } else if (sub == kSubSE && extraRows == 0) {
            extraRows = value;
            ++stats.patternDelays;
            ++stats.effects[static_cast<std::size_t>(kFxS - 1)].seen;
            ++stats.effects[static_cast<std::size_t>(kFxS - 1)].approximated;
            ++stats.subcommands[static_cast<std::size_t>(kSubSE)].seen;
            ++stats.subcommands[static_cast<std::size_t>(kSubSE)].approximated;
            ++stats.approximatedEvents;
          } else if (sub == kSubSB) {
            if (value == 0) {
              sbLoopRow[static_cast<std::size_t>(channel)] = row;
              sbStartSet[static_cast<std::size_t>(channel)] = 1;
            } else {
              int& counter = sbCounter[static_cast<std::size_t>(channel)];
              if (counter == 0) counter = value;
              if (counter > 0) {
                --counter;
                if (counter > 0) {
                  patternLoopJumpRow = sbStartSet[static_cast<std::size_t>(channel)] != 0
                                          ? sbLoopRow[static_cast<std::size_t>(channel)]
                                          : std::max(0, row - 1);
                } else {
                  sbLoopRow[static_cast<std::size_t>(channel)] = row + 1;
                }
              }
            }
            ++stats.effects[static_cast<std::size_t>(kFxS - 1)].seen;
            ++stats.effects[static_cast<std::size_t>(kFxS - 1)].carried;
            ++stats.subcommands[static_cast<std::size_t>(kSubSB)].seen;
            ++stats.subcommands[static_cast<std::size_t>(kSubSB)].carried;
          } else if (sub == kSubSD) {
            ++stats.noteDelays;
          }
          break;
        }
        case kFxT:
          tempoParam = cell.param;
          break;
        case kFxV:
          if (cell.param <= 0x80) globalVolumeSet = clampInt(cell.param, 0, 128);
          ++stats.effects[static_cast<std::size_t>(kFxV - 1)].seen;
          ++stats.effects[static_cast<std::size_t>(kFxV - 1)].carried;
          break;
        case kFxW:
          globalVolumeSlideParam = cell.param;
          ++stats.effects[static_cast<std::size_t>(kFxW - 1)].seen;
          ++stats.effects[static_cast<std::size_t>(kFxW - 1)].carried;
          break;
        default:
          break;
      }
    }

    const int rowTicks = std::max(1, rowSpeed * (1 + extraRows) + extraTicks);

    // ---- 3. Tempo: Txx sets at the row start; T0x/T1x slide by x every non-row frame (integrated per tick,
    //        which the model carries exactly: one 0xE8 per changed tick).
    if (tempoParam >= 0) {
      ++stats.effects[static_cast<std::size_t>(kFxT - 1)].seen;
      if (tempoParam >= 0x20) {
        tempo = clampInt(tempoParam, 32, 255);
        walk.tempoChanges.emplace_back(rowStart, tempo);
        ++stats.tempoEvents;
        ++stats.effects[static_cast<std::size_t>(kFxT - 1)].carried;
      } else {
        const int amount = tempoParam & 0x0F;
        const bool up = (tempoParam & 0xF0) == 0x10;
        for (int t = 1; t < rowTicks; ++t) {
          tempo = clampInt(tempo + (up ? amount : -amount), 32, 255);
          walk.tempoChanges.emplace_back(rowStart + t, tempo);
          ++stats.tempoEvents;
        }
        ++stats.effects[static_cast<std::size_t>(kFxT - 1)].approximated;
        ++stats.approximatedEvents;
      }
    }

    // ---- 4. Global volume: Vxx sets, Wxy slides (the D pattern on a 0..128 register, with W memory).
    if (globalVolumeSet >= 0 && globalVolumeSet != globalVolume) {
      globalVolume = globalVolumeSet;
      walk.globalVolumeChanges.emplace_back(rowStart, globalVolume);
      ++stats.globalVolumeEvents;
    }
    if (globalVolumeSlideParam >= -1) {
      int param = globalVolumeSlideParam == -1 ? 0 : globalVolumeSlideParam;
      if (param == 0) param = memoryW;
      else memoryW = param;
      const int x = (param >> 4) & 0x0F;
      const int y = param & 0x0F;
      const auto applyGlobal = [&](int atTick, int delta) {
        const int next = clampInt(globalVolume + delta, 0, 128);
        if (next != globalVolume) {
          globalVolume = next;
          walk.globalVolumeChanges.emplace_back(atTick, globalVolume);
          ++stats.globalVolumeEvents;
        }
      };
      if (y == 0) {
        // WxF is "add x straight away" ONCE (ITTECH W section), not +15 on every tick of the row.
        if (x == 0x0F) {
          applyGlobal(rowStart, x);
        } else {
          for (int t = 1; t < rowTicks; ++t) applyGlobal(rowStart + t, x);
        }
      } else if (x == 0) {
        if (y == 0x0F) {
          applyGlobal(rowStart, -y);
        } else {
          for (int t = 1; t < rowTicks; ++t) applyGlobal(rowStart + t, -y);
        }
      } else if (y == 0x0F) {
        applyGlobal(rowStart, x);
      } else if (x == 0x0F) {
        applyGlobal(rowStart, -y);
      } else {
        for (int t = 1; t < rowTicks; ++t) {
          applyGlobal(rowStart + t, x);
          applyGlobal(rowStart + t, -y);
        }
      }
    }

    // ---- 5. Store the per-channel cells pass 2 simulates. Timing/global commands are consumed here.
    for (int channel = 0; channel < channels; ++channel) {
      const Cell& cell = pattern.cell(row, channel);
      if (cell.empty()) continue;
      if (header.channelMuted[static_cast<std::size_t>(channel)]) {
        // Counted per CHANNEL (not per cell); the flag is the module disabling the channel.
        if (!mutedChannelSeen[static_cast<std::size_t>(channel)]) {
          mutedChannelSeen[static_cast<std::size_t>(channel)] = true;
          ++stats.channelsDroppedByMute;
        }
        continue;
      }
      RowSlot slot;
      slot.tick = rowStart;
      slot.rowTicks = rowTicks;
      slot.note = cell.note;
      slot.instrument = cell.instrument;
      slot.volume = cell.volume;
      slot.effect = cell.effect;
      slot.param = cell.param;
      const int letter = itLetterOf(cell.effect);
      if (letter == kFxA || letter == kFxB || letter == kFxC || letter == kFxT || letter == kFxV ||
          letter == kFxW) {
        slot.effect = 0;
      } else if (letter == kFxS) {
        const int sub = (cell.param >> 4) & 0x0F;
        if (sub == kSubS6 || sub == kSubSE || sub == kSubSB) slot.effect = 0;
        if (sub == kSubSD) slot.dataDelay = cell.param & 0x0F;
      }
      const bool hasData = slot.note != kNone || slot.instrument != kNone || slot.volume != kNone;
      if (!hasData && slot.effect == 0) continue;
      walk.slots[static_cast<std::size_t>(channel)].push_back(slot);
    }

    // ---- 6. Advance.
    tick = rowStart + rowTicks;
    if (jumpOrder >= 0 || breakRow >= 0) {
      const int targetRowRaw = breakRow >= 0 ? breakRow : 0;
      int targetOrder = jumpOrder >= 0 ? jumpOrder : orderIndex + 1;
      while (targetOrder >= 0 && targetOrder < orderCount &&
             orders[static_cast<std::size_t>(targetOrder)] == kOrderSkip) {
        ++targetOrder;
      }
      if (targetOrder < 0 || targetOrder >= orderCount ||
          orders[static_cast<std::size_t>(targetOrder)] == kOrderEnd) {
        walk.songEndTick = tick;
        break;
      }
      int targetTick = -1;
      if (targetOrder < static_cast<int>(firstPassRowTick.size()) && targetRowRaw >= 0 &&
          targetRowRaw < static_cast<int>(firstPassRowTick[static_cast<std::size_t>(targetOrder)].size())) {
        targetTick = firstPassRowTick[static_cast<std::size_t>(targetOrder)]
                                              [static_cast<std::size_t>(targetRowRaw)];
      }
      if (targetTick >= 0 && targetTick <= rowStart) {
        // THE INFINITE SONG LOOP: the jump goes back to a tick the first pass already collected.
        walk.hasLoop = true;
        walk.loopStartTick = targetTick;
        walk.loopEndTick = tick;
        walk.songEndTick = tick;
        ++stats.loops;
        break;
      }
      orderIndex = targetOrder;
      const int targetPatternRows =
          std::max(module.patterns[static_cast<std::size_t>(
                       orders[static_cast<std::size_t>(targetOrder)])].rows, 1);
      row = clampInt(targetRowRaw, 0, targetPatternRows - 1);
      continue;
    }
    if (patternLoopJumpRow >= 0) {
      ++walk.patternLoops;
      ++stats.patternLoops;
      if (walk.patternLoops > kItPatternLoopCap) {
        capReached("the SBx pattern-loop cap (" + std::to_string(kItPatternLoopCap) + ") bound");
        walk.songEndTick = tick;
        break;
      }
      row = clampInt(patternLoopJumpRow, 0, patternRows - 1);
      continue;
    }
    ++row;
    if (row >= patternRows) {
      row = 0;
      ++orderIndex;
      while (orderIndex < orderCount &&
             orders[static_cast<std::size_t>(orderIndex)] == kOrderSkip) {
        ++orderIndex;
      }
    }
  }
  if (walk.songEndTick <= 0) walk.songEndTick = std::max(1, tick);
  std::stable_sort(walk.tempoChanges.begin(), walk.tempoChanges.end(),
                   [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.first < b.first; });
  std::stable_sort(walk.globalVolumeChanges.begin(), walk.globalVolumeChanges.end(),
                   [](const std::pair<int, int>& a, const std::pair<int, int>& b) { return a.first < b.first; });
  stats.timelineTicks = walk.songEndTick;
  return walk;
}

// ---- the disposed-of-a-site ledger ----------------------------------------------------------------------

enum class Disposition : std::uint8_t { Carried, Approximated, Dropped };

void countEffect(ItEffectStat& stat, Disposition disposition) {
  ++stat.seen;
  switch (disposition) {
    case Disposition::Carried: ++stat.carried; break;
    case Disposition::Approximated: ++stat.approximated; break;
    case Disposition::Dropped: ++stat.dropped; break;
  }
}

// ---- pass 2: the channel simulation ---------------------------------------------------------------------

struct CellResolution {
  int instrumentIndex = -1;
  int instrumentNumber = 0;
  int sampleIndex = -1;
  int sampleNumber = 0;
  int playedNote = -1;
  int modelKey = -1;
  int program = -1;
};

// Resolve a pattern cell through the bank's key law (it_bank.h):
//   * instrument mode: the instrument's 120-key map gives the 1-based sample and the played IT note;
//   * sample mode: the instrument column is a sample number and the written key is the played note.
CellResolution resolveCell(const Module& module, const ItBankResult* bank, int instrument, int sampleNumber,
                           int writtenKey, bool sampleMode) {
  CellResolution out;
  if (writtenKey < kNoteMin || writtenKey > kNoteMax) return out;
  if (sampleMode) {
    int sample = sampleNumber > 0 ? sampleNumber : instrument;
    if (sample <= 0 || sample > static_cast<int>(module.samples.size())) return out;
    out.sampleIndex = sample - 1;
    out.sampleNumber = sample;
    out.playedNote = writtenKey;
    out.modelKey = writtenKey + kItNoteModelKeyOffset;
    if (bank != nullptr) {
      const int program = bank->programFor(0, sample, writtenKey);
      out.program = program;
      const int emitted = bank->emittedKey(0, sample, writtenKey);
      if (emitted >= 0) out.modelKey = emitted;
    }
    return out;
  }
  if (instrument <= 0 || instrument > static_cast<int>(module.instruments.size())) return out;
  const Instrument& source = module.instruments[static_cast<std::size_t>(instrument - 1)];
  if (!source.present) return out;
  const int played = source.keyboardNote[static_cast<std::size_t>(writtenKey)];
  const int sample = source.keyboardSample[static_cast<std::size_t>(writtenKey)];
  if (sample <= 0 || sample > static_cast<int>(module.samples.size())) return out;
  out.instrumentIndex = instrument - 1;
  out.instrumentNumber = instrument;
  out.sampleIndex = sample - 1;
  out.sampleNumber = sample;
  out.playedNote = played >= 0 ? played : writtenKey;
  out.modelKey = out.playedNote + kItNoteModelKeyOffset;
  if (bank != nullptr) {
    const int program = bank->programFor(instrument, sample, writtenKey);
    out.program = program;
    const int emitted = bank->emittedKey(instrument, sample, writtenKey);
    if (emitted >= 0) out.modelKey = emitted;
  }
  return out;
}

struct Simulation {
  std::array<std::vector<Event>, kMaxChannels> events;
  std::array<std::vector<NoteRecord>, kMaxChannels> notes;
  std::array<bool, kMaxChannels> used{};
  std::array<bool, kMaxChannels> drumEvidence{};
  int cappedTracks = 0;
  int noteShortfalls = 0;
  bool truncated = false;
};

// Install a note's instrument/sample state (IT's InitNoCommand + InitPlayInstrument): globals, envelope
// configuration, sample autovibrato, pitch-pan separation.
void installInstrument(ChannelState& state, const Module& module, const CellResolution& resolution,
                       bool sampleMode, std::vector<std::string>& diagnostics, bool& reportedFilterEnvelope) {
  state.sampleIndex = resolution.sampleIndex;
  state.sampleNumber = resolution.sampleNumber;
  state.instrumentIndex = resolution.instrumentIndex;
  state.instrument = resolution.instrumentNumber;
  // `state.program` is DELIBERATELY not updated here: the caller emits the 0xA1 from the comparison between
  // `resolution.program` and the program in force, and pre-assigning it made that comparison always equal
  // (every track stayed on program 0 — the measured "no program changes" defect).

  state.sampleGlobalVolume = 64;
  state.instrumentGlobalVolume = 128;
  state.fadeOut = 0;
  state.volumeEnv.enabled = false;
  state.panEnv.enabled = false;
  state.pitchEnv.enabled = false;
  state.autovibratoActive = false;
  state.noteVolume = 64;

  if (resolution.sampleIndex >= 0 && resolution.sampleIndex < static_cast<int>(module.samples.size())) {
    const Sample& sample = module.samples[static_cast<std::size_t>(resolution.sampleIndex)];
    state.sampleGlobalVolume = clampInt(sample.globalVolume, 0, 64);
    state.noteVolume = clampInt(sample.volume, 0, 64);
    state.autovibratoWaveform = sample.vibratoWaveform & 3;
    state.autovibratoSpeed = clampInt(sample.vibratoSpeed, 0, 64);
    state.autovibratoDepth = clampInt(sample.vibratoDepth, 0, 64);
    state.autovibratoRate = clampInt(sample.vibratoSweep, 0, 64);
    state.autovibratoActive = state.autovibratoDepth > 0 && state.autovibratoSpeed > 0;
    if (!sampleMode && sample.hasDefaultPan) {
      state.panBase = clampDouble(static_cast<double>(sample.defaultPan), 0.0, 64.0);
    }
    if (containsAsciiCaseInsensitive(sample.name, "drum") ||
        containsAsciiCaseInsensitive(sample.name, "perc") ||
        containsAsciiCaseInsensitive(sample.name, "snare") ||
        containsAsciiCaseInsensitive(sample.name, "kick") ||
        containsAsciiCaseInsensitive(sample.name, "hat") ||
        containsAsciiCaseInsensitive(sample.name, "kit") ||
        containsAsciiCaseInsensitive(sample.filename, "drum") ||
        containsAsciiCaseInsensitive(sample.filename, "perc")) {
      state.usesDrumMaterial = true;
    }
  }
  if (!sampleMode && resolution.instrumentIndex >= 0 &&
      resolution.instrumentIndex < static_cast<int>(module.instruments.size())) {
    const Instrument& instrument = module.instruments[static_cast<std::size_t>(resolution.instrumentIndex)];
    state.instrumentGlobalVolume = clampInt(instrument.globalVolume, 0, 128);
    state.fadeOut = clampInt(instrument.fadeOut, 0, 128);
    if (state.volumeEnv.configure(instrument.volumeEnvelope)) {
      if (!reportedFilterEnvelope) {
        reportedFilterEnvelope = true;
        diagnostics.push_back("instrument pitch envelopes flagged as FILTER envelopes (IT 2.14) are not "
                              "pitch automation; they are reported and left unapplied (the PSX SPU has no "
                              "per-voice filter)");
      }
    }
    state.panEnv.configure(instrument.panEnvelope);
    state.pitchEnv.configure(instrument.pitchEnvelope);
    if (instrument.defaultPan != 128) {
      state.panBase = clampDouble(static_cast<double>(instrument.defaultPan & 0x7F), 0.0, 64.0);
    }
    if (resolution.playedNote >= 0) {
      const double separation = static_cast<double>(clampInt(instrument.pitchPanSeparation, -32, 32));
      state.panBase +=
          static_cast<double>(resolution.playedNote - instrument.pitchPanCentre) * separation / 8.0;
      state.panBase = clampDouble(state.panBase, 0.0, 64.0);
    }
    if (containsAsciiCaseInsensitive(instrument.name, "drum") ||
        containsAsciiCaseInsensitive(instrument.name, "perc") ||
        containsAsciiCaseInsensitive(instrument.name, "kit") ||
        containsAsciiCaseInsensitive(instrument.filename, "drum")) {
      state.usesDrumMaterial = true;
    }
  }
  if (state.volumeEnvForcedOff) state.volumeEnv.enabled = false;
  if (state.panEnvForcedOff) state.panEnv.enabled = false;
  if (state.pitchEnvForcedOff) state.pitchEnv.enabled = false;
}

Simulation simulateChannels(const Module& module, const TimelineWalk& walk, const ItBankResult* bank,
                            const ItImportOptions& options, ItImportStats& stats,
                            std::vector<std::string>& diagnostics) {
  Simulation sim;
  const bool sampleMode = !module.header.useInstruments;
  const Header& header = module.header;
  std::array<ChannelState, kMaxChannels> states{};
  bool reportedFilterEnvelope = false;
  bool reportedSlurFallback = false;
  bool reportedUnresolvedFilterMacro = false;

  for (int channel = 0; channel < kMaxChannels; ++channel) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    state.linearSlides = header.linearSlides;
    state.oldEffects = header.oldEffects;
    state.linkEffectMemory = header.linkEffectMemory;
    state.separation = clampInt(header.separation, 0, 128);
    state.channelVolume = clampInt(header.channelVolume[static_cast<std::size_t>(channel)], 0, 64);
    const int panByte = header.channelPan[static_cast<std::size_t>(channel)];
    state.panBase = panByte == 100 || panByte == 101 ? 32.0 : clampDouble(static_cast<double>(panByte), 0.0, 64.0);
    state.globalVolume = clampInt(header.globalVolume, 0, 128);
  }

  const auto pushEvent = [&](int channel, Event event) {
    std::vector<Event>& events = sim.events[static_cast<std::size_t>(channel)];
    if (static_cast<int>(events.size()) >= kItMaxBakedEventsPerTrack) {
      if (!sim.truncated) {
        sim.truncated = true;
        ++sim.cappedTracks;
        stats.tracksTruncated = sim.cappedTracks;
        stats.capsBound = true;
        diagnostics.push_back("baked automation: a track exceeded the " +
                              std::to_string(kItMaxBakedEventsPerTrack) +
                              "-event cap; its baked events are truncated there (the notes still import)");
      }
      return;
    }
    events.push_back(std::move(event));
  };
  const auto pushBaked = [&](int channel, int tick, std::uint8_t opcode, Category category,
                             const char* mnemonic, std::initializer_list<int> operands) {
    pushEvent(channel, makeControl(tick, opcode, category, mnemonic, operands));
  };

  const auto emitAdsrFields = [&](int channel, int tick, const std::array<std::uint8_t, 8>& fields) {
    pushBaked(channel, tick, 0xAD, Category::Control, "AdsrAttackRate", {fields[0]});
    pushBaked(channel, tick, 0xAE, Category::Control, "AdsrDecayRate", {fields[1]});
    pushBaked(channel, tick, 0xAF, Category::Control, "AdsrSustainLevel", {fields[2]});
    pushBaked(channel, tick, 0xB1, Category::Control, "AdsrSustainRate", {fields[3]});
    pushBaked(channel, tick, 0xB2, Category::Control, "AdsrReleaseRate", {fields[4]});
    pushBaked(channel, tick, 0xB7, Category::Control, "AdsrAttackMode", {fields[5]});
    pushBaked(channel, tick, 0xBB, Category::Control, "AdsrSustainMode", {fields[6]});
    pushBaked(channel, tick, 0xBF, Category::Control, "AdsrReleaseMode", {fields[7]});
    ++stats.adsrResets;
  };

  // ---- THE NATIVE LFO MAPPING ----------------------------------------------------------------------------
  //
  // User, 2026-10-24: "vibrato should be mapping to its own effect not baking to the pitch wheel (tremolo and
  // vibrato should be their own effects with their own tabs which we should be able to wire to)". So the IT
  // LFOs become the model's own effects, emitted at row boundaries:
  //   0xB4 (delay, rate, shape) + 0xB5 depth, 0xB6 off   -> Vibrato tab (0xB4/0xB5/0xB6 = VibratoDepth kind)
  //   0xB8 (delay, rate, shape) + 0xB9 depth, 0xBA off   -> Tremolo tab
  //   0xBC (rate, shape)        + 0xBD depth, 0xBE off   -> Pan tab's Pan LFO nodes
  // The arm event is re-emitted only when the rate or shape changes; the depth only when it changes. The rate
  // code is derived from the ROW'S BPM because the driver's rate is code-relative, so a tempo change re-arms.
  // The approximation (AKAO's table and asymmetric vibrato vs IT's symmetric sine) is documented in
  // it_lfo_map.h and docs/140 §4.
  const auto syncNativeLfos = [&](int channel, int tick, int bpm) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    const auto shaped = [&](int itWaveform) { return akaoShapeForItWaveform(itWaveform); };
    // VIBRATO ---------------------------------------------------------------
    if (state.vibratoWanted) {
      const int shape = shaped(state.vibrato.waveform);
      const double hz = itVibratoHzForSpeedNibble(state.vibratoWantedSpeed, bpm);
      const int rate = akaoRateCodeForHz(hz, shape);
      const int depth = akaoVibratoDepthForIt(state.vibratoWantedDepthUnits);
      if (!state.nativeVibratoActive || rate != state.nativeVibratoRate ||
          shape != state.nativeVibratoShape) {
        pushBaked(channel, tick, 0xB4, Category::Control, "Vibrato", {0, rate, shape});
        state.nativeVibratoActive = true;
        state.nativeVibratoRate = rate;
        state.nativeVibratoShape = shape;
        state.nativeVibratoDepth = -1;  // the arm was re-sent; a depth follows below
      }
      if (depth != state.nativeVibratoDepth) {
        pushBaked(channel, tick, 0xB5, Category::Control, "VibratoDepth", {depth});
        state.nativeVibratoDepth = depth;
      }
    } else if (state.nativeVibratoActive) {
      pushBaked(channel, tick, 0xB6, Category::Control, "VibratoOff", {});
      state.nativeVibratoActive = false;
      state.nativeVibratoDepth = -1;
    }
    // TREMOLO ---------------------------------------------------------------
    if (state.tremoloWanted) {
      const int shape = shaped(state.tremolo.waveform);
      const double hz = itVibratoHzForSpeedNibble(state.tremoloWantedSpeed, bpm);
      const int rate = akaoRateCodeForHz(hz, shape);
      const int depth = akaoVolumeSwingDepthForIt(state.tremoloWantedDepthUnits);
      if (!state.nativeTremoloActive || rate != state.nativeTremoloRate ||
          shape != state.nativeTremoloShape) {
        pushBaked(channel, tick, 0xB8, Category::Control, "Tremolo", {0, rate, shape});
        state.nativeTremoloActive = true;
        state.nativeTremoloRate = rate;
        state.nativeTremoloShape = shape;
        state.nativeTremoloDepth = -1;
      }
      if (depth != state.nativeTremoloDepth) {
        pushBaked(channel, tick, 0xB9, Category::Control, "TremoloDepth", {depth});
        state.nativeTremoloDepth = depth;
      }
    } else if (state.nativeTremoloActive) {
      pushBaked(channel, tick, 0xBA, Category::Control, "TremoloOff", {});
      state.nativeTremoloActive = false;
      state.nativeTremoloDepth = -1;
    }
    // PAN LFO (panbrello) ---------------------------------------------------
    if (state.panLfoWanted) {
      const int shape = shaped(state.panbrello.waveform);
      const double hz = itPanbrelloHzForSpeedNibble(state.panLfoWantedSpeed, bpm);
      const int rate = akaoRateCodeForHz(hz, shape);
      const int depth = akaoVolumeSwingDepthForIt(state.panLfoWantedDepthUnits);
      if (!state.nativePanLfoActive || rate != state.nativePanLfoRate ||
          shape != state.nativePanLfoShape) {
        pushBaked(channel, tick, 0xBC, Category::Control, "PanLfo", {rate, shape});
        state.nativePanLfoActive = true;
        state.nativePanLfoRate = rate;
        state.nativePanLfoShape = shape;
        state.nativePanLfoDepth = -1;
      }
      if (depth != state.nativePanLfoDepth) {
        pushBaked(channel, tick, 0xBD, Category::Control, "PanLfoDepth", {depth});
        state.nativePanLfoDepth = depth;
      }
    } else if (state.nativePanLfoActive) {
      pushBaked(channel, tick, 0xBE, Category::Control, "PanLfoOff", {});
      state.nativePanLfoActive = false;
      state.nativePanLfoDepth = -1;
    }
  };

  const auto endCurrentNote = [&](int channel, int tick) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (!state.noteActive) return;
    // A SLUR ENDS WHERE ITS NOTE ENDS: the canonical pair is 0xCC SlurOn immediately before the slurred note and
    // 0xCD SlurOff at the tick the slurred note stops (the Player turns the track slur flag off there).
    if (state.slurActive) {
      pushBaked(channel, tick, 0xCD, Category::Control, "SlurOff", {});
      state.slurActive = false;
    }
    std::vector<NoteRecord>& notes = sim.notes[static_cast<std::size_t>(channel)];
    if (state.noteRecord >= 0 && state.noteRecord < static_cast<int>(notes.size())) {
      NoteRecord& record = notes[static_cast<std::size_t>(state.noteRecord)];
      record.endTick = std::max(tick, record.tick + 1);
    }
    state.noteActive = false;
    state.releasing = false;
    state.noteRecord = -1;
    state.scheduledCutTick = -1;
    state.activeNna = 0;
  };

  const auto startNote = [&](int channel, int tick, int writtenKey, const CellResolution& resolution,
                             int velocity) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (state.noteActive) {
      // NEW NOTE ACTION (IT instrument header +0x11). NNA belongs to the CURRENTLY SOUNDING note
      // (set when that note began, or updated by S73..S76), NOT the incoming note's instrument: e.g., when
      // an NNA 1 Continue cymbal (Ins 9) is followed on the same channel by an NNA 0 Cut snare (Ins 7),
      // the crash continues ringing instead of being cut by the snare's NNA.
      // The model is one note per track, so a continued note can only be left to its natural end; that is
      // exact for a ONE-SHOT sample (the 909 Crash, clap and open hat in rocksolid are all NNA 1 and
      // non-looping, and used to be cut at the next note). A looping sample is still cut, because holding it
      // to the song end would be worse than the cut; that limit is reported in the diagnostics.
      int nna = state.activeNna;
      bool oldIsOneShot = false;
      int oldNaturalTicks = 1;
      if (state.noteRecord >= 0 &&
          state.noteRecord < static_cast<int>(sim.notes[static_cast<std::size_t>(channel)].size())) {
        const NoteRecord& old =
            sim.notes[static_cast<std::size_t>(channel)][static_cast<std::size_t>(state.noteRecord)];
        if (old.sampleNumber > 0 && old.sampleNumber <= static_cast<int>(module.samples.size())) {
          const Sample& oldSample = module.samples[static_cast<std::size_t>(old.sampleNumber - 1)];
          oldIsOneShot = !oldSample.looped;
          // THE ONE-SHOT'S OWN LENGTH, not the song end: leaving every continued hit open to the end of
          // the song piles up overlapping voices until the engine steals them (which is the crash being cut
          // again, just later). IT ticks are 2.5 / tempo seconds; the C-5 rate is the sample's own rate, so
          // this is the sample's natural tail.
          const double seconds = static_cast<double>(oldSample.lengthFrames) /
                                 std::max(1u, oldSample.c5Speed);
          const double tickSeconds =
              2.5 / static_cast<double>(module.header.initialTempo > 0 ? module.header.initialTempo : 125);
          oldNaturalTicks = std::max(1, static_cast<int>(std::ceil(seconds / tickSeconds)));
        }
      }
      if (nna == 1 && oldIsOneShot) {
        // NNA 1: let the old one-shot finish. Its record gets its natural end, then the new note becomes the
        // channel's active record; the sample's own tail is what was being cut at the next note.
        if (state.noteRecord >= 0 &&
            state.noteRecord < static_cast<int>(sim.notes[static_cast<std::size_t>(channel)].size())) {
          NoteRecord& old =
              sim.notes[static_cast<std::size_t>(channel)][static_cast<std::size_t>(state.noteRecord)];
          old.endTick = old.tick + oldNaturalTicks;
        }
        if (state.slurActive) {
          pushBaked(channel, tick, 0xCD, Category::Control, "SlurOff", {});
          state.slurActive = false;
        }
        ++stats.nnaContinuedNotes;
        state.noteActive = false;  // the new note becomes the channel's active record
        state.noteRecord = -1;
      } else {
        endCurrentNote(channel, tick);
      }
    }
    NoteRecord record;
    record.tick = tick;
    record.modelKey = resolution.modelKey;
    record.velocity = velocity;
    record.program = resolution.program >= 0 ? resolution.program : state.program;
    record.instrumentNumber = resolution.instrumentNumber;
    record.sampleNumber = resolution.sampleNumber;
    if (!sampleMode && resolution.instrumentIndex >= 0 &&
        resolution.instrumentIndex < static_cast<int>(module.instruments.size())) {
      const Instrument& inst = module.instruments[static_cast<std::size_t>(resolution.instrumentIndex)];
      if (inst.filterCutoffSet) {
        record.initialFilterCutoff = clampInt(inst.filterCutoff, 0, 127);
      }
      if (inst.filterResonanceSet) {
        record.initialFilterResonance = clampInt(inst.filterResonance, 0, 127);
      }
    }
    sim.notes[static_cast<std::size_t>(channel)].push_back(record);
    state.noteRecord = static_cast<int>(sim.notes[static_cast<std::size_t>(channel)].size()) - 1;
    state.noteActive = true;
    state.releasing = false;
    state.noteStartTick = tick;
    state.activeNna =
        (resolution.instrumentNumber > 0 &&
         resolution.instrumentNumber <= static_cast<int>(module.instruments.size()))
            ? module.instruments[static_cast<std::size_t>(resolution.instrumentNumber - 1)].nna
            : 0;
    state.writtenNote = writtenKey;
    state.modelKey = resolution.modelKey;
    state.velocity = velocity;
    // SAMPLE AUTOVIBRATO SITES ARE COUNTED PER NOTE HERE: the install helper does not carry the stats, and the
    // census field used to be incremented only as `baked`, so its "sites" figure was structurally zero.
    if (resolution.sampleIndex >= 0 && resolution.sampleIndex < static_cast<int>(module.samples.size())) {
      const Sample& installed = module.samples[static_cast<std::size_t>(resolution.sampleIndex)];
      if (installed.vibratoDepth > 0 && installed.vibratoSpeed > 0) {
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Autovibrato)].sites;
      }
    }
    state.glideTargetKey = -1;
    state.glideActive = false;
    state.glideSemitones = 0.0;
    state.linearPitch = 0.0;
    state.pitchSlideUnits = 0;
    state.amigaGlide = false;
    // ITTECH: C-5 is period 1712 and a semitone is a factor of 2^(1/12); Amiga-mode slides are in PERIOD units,
    // so the base period must be the note's own. It used to be 1.0, which made a gross Exx/Fxx slide (4*p period
    // units) a dimension error: p=1 added 4 to a period of 1.0 and the note played ~27.9 semitones flat.
    const int periodNote = writtenKey >= 0 ? writtenKey : 60;
    const double notePeriod = 1712.0 * std::pow(2.0, -static_cast<double>(periodNote - 60) / 12.0);
    state.amigaPeriod = notePeriod;
    state.amigaBasePeriod = notePeriod;
    state.amigaTargetPeriod = notePeriod;
    state.arpeggioActive = false;
    state.arpeggioOffset = 0;
    state.volumeSlidePerTick = 0;
    state.fineVolume = 0;
    state.fadeActive = false;
    state.fadeLevel = 1024;
    state.scheduledCutTick = -1;
    state.vibrato.position = 0;
    state.tremolo.position = 0;
    state.panbrello.position = 0;
    state.autovibratoPosition = 0;
    state.autovibratoAccum = 0;
    state.volumeEnv.restart();
    state.panEnv.restart();
    // A NEW NOTE STARTS AT ITS OWN PITCH. IT's pitch modulation — the pitch envelope, vibrato/arpeggio/glide
    // state, and the slides above — belongs to the note it was baked for. When the previous note ended with a
    // nonzero 0xD8 still in force, the next note keyed on bent by it; the user's report is exactly that:
    // "pitch bends need to automatically reset back to 0 on a new note". 0xD8 is absolute, so the reset is an
    // explicit zero event, pushed BEFORE this note's own first pitch sample (an envelope that starts
    // off-centre emits its value in `emitState` later in this same tick, so it wins).
    if (state.lastTuning != 0) {
      pushBaked(channel, tick, 0xD8, Category::Control, "Tuning", {0});
      state.lastTuning = 0;
      ++stats.tuningEvents;
    }
    state.pitchEnv.restart();
    state.volumeBaked = options.bakeAutomation && state.volumeEnv.enabled;
    if (state.volumeBaked) ++stats.volumeEnvelopeNotes;
    if (state.panEnv.enabled && options.bakeAutomation) ++stats.panEnvelopeNotes;
    if (state.pitchEnv.enabled && options.bakeAutomation) ++stats.pitchEnvelopeNotes;
    state.emittedSlide = 0;  // the Player resets the 0xA4 state at every NoteOn
    sim.used[static_cast<std::size_t>(channel)] = true;
    // `stats.notes` is counted where the Note EVENT is written (appendNoteEvents), so a note that is later
    // dropped by a cap is not counted twice.
  };

  // The level/pan/pitch output for one tick, change-detected and tick-ordered.
  const auto emitState = [&](int channel, int tick) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (!state.noteActive) {
      if (state.lastLevel != 0) {
        pushBaked(channel, tick, 0xA3, Category::Control, "Volume", {0});
        state.lastLevel = 0;
        state.lastPan = -1;
        // `lastTuning` IS NOT RESET HERE (the user's 2026-10-24 report: "pitch bends need to automatically
        // reset back to 0 on a new note"). 0xD8 is an ABSOLUTE register, and this branch writes no 0xD8: the
        // render is still holding whatever pitch the last baked sample left, so pretending the bake's change
        // detector reads zero is exactly how the next note skipped its own reset and keyed on detuned. The
        // reset belongs at the next note's start, where it is emitted.
        ++stats.volumeEvents;
      }
      return;
    }
    // LEVEL = Vol * SV * IV * CV * GV * VEV * NFC / 2^41 (ITTECH.TXT "Mathematics", instrument mode).
    const int volNow = clampInt(state.noteVolume + state.tremoloVolume, 0, 64);
    double level = static_cast<double>(volNow) / 64.0;
    level *= static_cast<double>(state.channelVolume) / 64.0;
    level *= static_cast<double>(state.globalVolume) / 128.0;
    level *= static_cast<double>(state.sampleGlobalVolume) / 64.0;
    level *= static_cast<double>(state.instrumentGlobalVolume) / 128.0;
    if (state.volumeBaked && state.volumeEnv.enabled) {
      level *= clampDouble(state.volumeEnv.value / 64.0, 0.0, 1.0);
    }
    // A note starting at volume 0 (00 in the volume column) that fades in via Dxy, volume-column slide, or
    // volume envelope already carries its ramp in baked 0xA3 Volume events; leaving `record.velocity = 0` in
    // `out.velocities` would make `Player` multiply the entire note by 0 (silence).
    if (state.noteRecord >= 0 && state.noteRecord < static_cast<int>(sim.notes[static_cast<std::size_t>(channel)].size())) {
      NoteRecord& activeRecord = sim.notes[static_cast<std::size_t>(channel)][static_cast<std::size_t>(state.noteRecord)];
      if (activeRecord.velocity == 0 &&
          (state.noteVolume > 0 || state.volumeSlidePerTick > 0 || state.fineVolume > 0 ||
           (state.volumeBaked && state.volumeEnv.enabled))) {
        activeRecord.velocity = -1;
      } else if (activeRecord.velocity > 0 && activeRecord.velocity < kVoiceColumnFull) {
        // `out.velocities` already carries `Set Volume` (`vXX`) as per-note velocity, which the Player,
        // `SdspEngine`, and `.it` writer multiply on top of `0xA3`. Factor that initial velocity out of
        // `0xA3` so `vXX < 64` is not squared (-6 dB on `v32` in `rocksolid.it` Ins 20 pat 43..45).
        const double velGain =
            static_cast<double>(velocityForVolumeColumn(activeRecord.velocity)) / 127.0;
        if (velGain > 0.0) level = std::min(1.0, level / velGain);
      }
    }
    if (state.fadeActive) level *= static_cast<double>(state.fadeLevel) / 1024.0;
    if (state.tremorActive && !state.tremorOn) level = 0.0;
    const int level7 = clampInt(static_cast<int>(std::lround(level * 127.0)), 0, 127);
    if (level7 != state.lastLevel) {
      pushBaked(channel, tick, 0xA3, Category::Control, "Volume", {level7});
      state.lastLevel = level7;
      ++stats.volumeEvents;
    }

    // PAN: base + panbrello, then the pan envelope, then the header's separation (IT UpdateInstruments).
    double pan = clampDouble(state.panBase + static_cast<double>(state.panbrelloPan), 0.0, 64.0);
    if (state.panEnv.enabled && options.bakeAutomation) {
      const double centered = clampDouble(state.panEnv.value, 0.0, 64.0) - 32.0;
      const double folded = pan <= 32.0 ? pan : 64.0 - pan;
      pan = clampDouble(pan + centered * folded / 32.0, 0.0, 64.0);
    }
    const double separated = (pan - 32.0) * (static_cast<double>(state.separation) / 128.0) + 32.0;
    const int panModel =
        clampInt(static_cast<int>(std::lround(clampDouble(separated, 0.0, 64.0) * 127.0 / 64.0)), 0, 127);
    if (panModel != state.lastPan) {
      pushBaked(channel, tick, 0xAA, Category::Control, "Pan", {panModel});
      state.lastPan = panModel;
      ++stats.panEvents;
    }

    // PITCH: slides + glides + LFOs + arpeggio + pitch envelope, in semitones from the note's own key.
    double offset = 0.0;
    if (state.linearSlides) {
      offset = state.linearPitch + state.glideSemitones;
    } else if (state.amigaBasePeriod > 0.0) {
      offset = 12.0 * std::log2(state.amigaBasePeriod / std::max(1.0e-6, state.amigaPeriod));
    }
    if (state.arpeggioActive) offset += static_cast<double>(state.arpeggioOffset);
    offset += state.vibratoSemitones;
    offset += state.autovibratoSemitones;
    if (state.pitchEnv.enabled && options.bakeAutomation) {
      offset += clampDouble(state.pitchEnv.value, -32.0, 32.0) / 2.0;
    }
    int slideTarget = 0;
    if (offset > kItTuningMaxSemitones) {
      slideTarget = static_cast<int>(std::floor(offset - kItTuningMaxSemitones + 0.5));
    } else if (offset < -kItTuningMaxSemitones) {
      slideTarget = static_cast<int>(std::ceil(offset + kItTuningMaxSemitones - 0.5));
    }
    slideTarget = clampInt(slideTarget, -kItPitchSlideOperandMax * 8, kItPitchSlideOperandMax * 8);
    if (options.bakeAutomation && options.finePitchBaking && slideTarget != state.emittedSlide) {
      const int delta = clampInt(slideTarget - state.emittedSlide, -kItPitchSlideOperandMax,
                                 kItPitchSlideOperandMax);
      if (delta != 0) {
        pushBaked(channel, tick, 0xA4, Category::Control, "PitchSlide",
                  {1, delta < 0 ? delta + 0x100 : delta});
        state.emittedSlide += delta;
        ++stats.pitchSlideEvents;
      }
    }
    const double residual = offset - static_cast<double>(state.emittedSlide);
    if (options.bakeAutomation && options.finePitchBaking) {
      const int tuningRaw =
          clampInt(static_cast<int>(std::lround(residual / kItTuningUnitSemitones)), -127, 127);
      if (tuningRaw != state.lastTuning) {
        pushBaked(channel, tick, 0xD8, Category::Control, "Tuning",
                  {tuningRaw < 0 ? tuningRaw + 0x100 : tuningRaw});
        state.lastTuning = tuningRaw;
        ++stats.tuningEvents;
      }
    }
  };

  // What a row's note/instrument/volume columns do (IT's InitNoCommand).
  const auto applyNoteData = [&](int channel, int tick, int note, int instrument, int volumeByte) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (instrument > 0) {
      if (sampleMode) {
        state.sampleNumber = instrument;
        state.instrument = 0;
      } else {
        state.instrument = instrument;
      }
    }
    // THE NOTE COLUMN'S THREE COMMAND BYTES (ITTECH.TXT: 253 fade, 254 cut, 255 note off). They arrive in the
    // NOTE field, not the volume column, and each has distinct semantics: note-off is a key-off (the envelopes
    // release, the note fade follows), cut stops the note at once, and fade starts the fade with no key-off.
    if (note == static_cast<int>(kNoteOff)) {
      ++stats.keyOffs;
      if (state.noteActive) {
        state.releasing = true;
        state.volumeEnv.release();
        if (!state.volumeEnv.enabled) state.fadeActive = true;
        if (state.volumeEnv.enabled && state.volumeEnv.loopEnabled) state.fadeActive = true;
      }
      return;
    }
    if (note == static_cast<int>(kNoteCut)) {
      ++stats.noteCutsColumn;
      endCurrentNote(channel, tick);
      return;
    }
    if (note == static_cast<int>(kNoteFade)) {
      ++stats.noteFades;
      if (state.noteActive) {
        state.fadeActive = true;
        state.releasing = true;
      }
      return;
    }
    if (note > kNoteMax) {
      ++stats.invalidNotes;
      return;
    }
    const bool hasNote = note >= kNoteMin && note <= kNoteMax;
    if (hasNote) {
      const CellResolution resolution =
          resolveCell(module, bank, state.instrument, state.sampleNumber, note, sampleMode);
      if (resolution.modelKey < 0) {
        ++stats.droppedEvents;
        diagnostics.push_back("a pattern note names a sample the instrument map does not reach; the cell "
                              "is silent");
        return;
      }
      // THE USER'S GFF SLUR RULE (2026-10-24): a NOTE cell whose effect column is G with parameter FF is IT
      // tone portamento at full speed, which the user's FF remixes use as a SLUR marker. That is exactly the
      // canonical model's "suppress the key-on re-attack and retune the sounding voice", so it becomes
      // 0xCC SlurOn immediately before the note and 0xCD SlurOff where the slurred note ends; no 0xA4 glide and
      // no 0xA1 (the sounding articulation is kept, as IT tone portamento keeps the sounding sample).
      const int rowLetter = itLetterOf(state.rowEffect);
      const bool gffCell = rowLetter == kFxG && state.rowParam == 0xFF;
      // THE USER'S G9 RULE (2026-11-07: "the GFF or volume column G9 effect needs to be used for slurs").
      // The volume column's tone portamento byte 202 is IT's fastest SlideTable entry — the same full-speed
      // retune the effect-column GFF marks — so a 202 on a NOTE row with a sounding note is the slur
      // marker too. Slower portamento bytes (193..201) stay pitch slides.
      const bool g9Cell = volumeByte == 202;
      const bool slurredNote = (gffCell || g9Cell) && state.noteActive;
      const bool gliding = rowLetter == kFxG && !gffCell && state.noteActive && !g9Cell;
      if ((gffCell || g9Cell) && !state.noteActive) {
        ++stats.slurFallbacks;
        if (!reportedSlurFallback) {
          reportedSlurFallback = true;
          diagnostics.push_back("slur: a GFF or volume-column G9 cell arrived with no sounding note on its "
                                "channel; it is played as a normal note (there is nothing to retune) — "
                                "counted in stats.slurFallbacks");
        }
      }
      const bool instrumentChanged = instrument > 0;
      if (!slurredNote && (instrumentChanged || state.sampleIndex != resolution.sampleIndex)) {
        installInstrument(state, module, resolution, sampleMode, diagnostics, reportedFilterEnvelope);
      }
      const int velocity = volumeByte >= 0 && volumeByte <= 64 ? volumeByte : -1;
      // THE PROGRAM CHANGE COMES BEFORE THE NOTE (the Player applies ProgramChange before NoteOn within a
      // frame, and the 0xA1's articulation is what the note keys with). `installInstrument` deliberately leaves
      // `state.program` alone so this comparison can see a real change; the first note of a track emits its
      // articulation because the initial state is -1.
      if (bank != nullptr && options.buildBank && !slurredNote && resolution.program >= 0 &&
          resolution.program != state.program) {
        pushBaked(channel, tick, 0xA1, Category::Control, "ProgramChange",
                  {clampInt(resolution.program, 0, 127)});
        state.program = resolution.program;
        ++stats.programSwitches;
        ++stats.programNotes;
        state.adsrKnown = false;
      }
      if (slurredNote) {
        std::vector<NoteRecord>& records = sim.notes[static_cast<std::size_t>(channel)];
        int slurOnTick = tick;
        if (state.noteRecord >= 0 && state.noteRecord < static_cast<int>(records.size())) {
          NoteRecord& previous = records[static_cast<std::size_t>(state.noteRecord)];
          previous.endTick = std::max(tick, previous.tick + 1);
          slurOnTick = previous.tick;
        }
        // Arm 0xCC SlurOn on the preceding note (Note 1) so the slur span covers [Note 1, Note 2] for
        // drivers that use the Slur tab, without re-emitting 0xCC inside a continuous GFF chain.
        if (!state.slurActive) {
          pushBaked(channel, slurOnTick, 0xCC, Category::Control, "SlurOn", {});
        }
        NoteRecord record;
        record.tick = tick;
        record.modelKey = resolution.modelKey;  // THE TARGET pitch: the slur retunes to it
        record.velocity = velocity;
        record.program = resolution.program >= 0 ? resolution.program : state.program;
        record.instrumentNumber = resolution.instrumentNumber;
        record.sampleNumber = resolution.sampleNumber;
        records.push_back(record);
        state.noteRecord = static_cast<int>(records.size()) - 1;
        state.noteActive = true;
        state.writtenNote = note;
        state.modelKey = resolution.modelKey;
        state.velocity = velocity;
        state.emittedSlide = 0;  // the Player resets the 0xA4 state at the slurred note-on
        state.slurActive = true;
        state.rowSlurred = true;
        state.noteVolume = volumeByte >= 0 && volumeByte <= 64 ? volumeByte : state.noteVolume;
        sim.used[static_cast<std::size_t>(channel)] = true;
        ++stats.slurNotes;
      } else if (gliding) {
        // Gxx TONE PORTAMENTO: the note column names the TARGET while the sounding sample keeps running. The
        // model has no "retune without re-attack", so the sounding note is kept and its pitch glides.
        state.glideTargetKey = resolution.modelKey;
        state.glideActive = true;
        state.glideSemitones = 0.0;
        if (!state.linearSlides) {
          state.amigaTargetPeriod =
              kItAmigaC5Period * std::pow(2.0, -(static_cast<double>(resolution.playedNote) - 60.0) / 12.0);
        }
        ++stats.approximatedEvents;
      } else {
        const int defaultVolume = state.noteVolume;  // installInstrument set the sample's default volume
        startNote(channel, tick, note, resolution, velocity);
        state.noteVolume = volumeByte >= 0 && volumeByte <= 64 ? volumeByte : defaultVolume;
      }
      if (bank != nullptr && options.buildBank && !slurredNote) {
        if (state.program >= 0 && state.program < static_cast<int>(bank->bank.articulations.size())) {
          const std::array<std::uint8_t, 8> articulationFields =
              bank->bank.articulations[static_cast<std::size_t>(state.program)].adsrFields;
          if (!state.adsrKnown) {
            state.emittedAdsr = articulationFields;
            state.adsrKnown = true;
          }
          const std::array<std::uint8_t, 8> desired = state.volumeBaked ? bank->transparentAdsrFields
                                                                        : articulationFields;
          if (desired != state.emittedAdsr) {
            emitAdsrFields(channel, tick, desired);
            state.emittedAdsr = desired;
          }
        }
      }
    }
    // THE VOLUME COLUMN (ITTECH.TXT "Pattern data / volume"): 0..64 set volume, 65..124 the commands,
    // 128..192 panning, 193..202 tone portamento, 203..212 vibrato depth.
    if (volumeByte < 0) return;
    if (volumeByte <= 64) {
      state.noteVolume = volumeByte;
      state.velocity = volumeByte;
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::SetVolume)].seen;
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::SetVolume)].carried;
      return;
    }
    if (volumeByte <= 124) {
      const int group = (volumeByte - 65) / 10;
      const int value = (volumeByte - 65) % 10;
      switch (group) {
        case 0:
          state.fineVolume += value;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::FineVolumeUp)].seen;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::FineVolumeUp)].carried;
          break;
        case 1:
          state.fineVolume -= value;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::FineVolumeDown)].seen;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::FineVolumeDown)].carried;
          break;
        case 2:
          state.volumeSlidePerTick = value;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::VolumeSlideUp)].seen;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::VolumeSlideUp)].carried;
          break;
        case 3:
          state.volumeSlidePerTick = -value;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::VolumeSlideDown)].seen;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::VolumeSlideDown)].carried;
          break;
        case 4:
          // Pitch slide DOWN (volume column 105..114): negative = down in `pitchSlideUnits` (see Exx/Fxx).
          state.pitchSlideUnits -= value * 4;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::PitchSlideDown)].seen;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::PitchSlideDown)].carried;
          break;
        case 5:
          // Pitch slide UP (115..124).
          state.pitchSlideUnits += value * 4;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::PitchSlideUp)].seen;
          ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::PitchSlideUp)].carried;
          break;
        default:
          break;
      }
      return;
    }
    if (volumeByte <= 192) {
      state.panBase = clampDouble(static_cast<double>(volumeByte - 128), 0.0, 64.0);
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::SetPanning)].seen;
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::SetPanning)].carried;
      return;
    }
    if (volumeByte <= 202) {
      const int value = volumeByte - 193;
      if (value > 0) {
        state.volumeColumnPortaSpeed = kItVolumePortaTable[static_cast<std::size_t>(value - 1)];
        state.glideUnits = state.volumeColumnPortaSpeed * 4;
      }
      if (state.noteActive && state.glideTargetKey >= 0) {
        state.glideActive = true;
        if (!state.linearSlides) state.amigaGlide = true;
      }
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::Portamento)].seen;
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::Portamento)].approximated;
      ++stats.approximatedEvents;
      return;
    }
    if (volumeByte <= 212) {
      const int value = volumeByte - 203;
      if (value > 0) state.vibratoDepthMemory = 4 * value;
      state.vibrato.depth = state.vibratoDepthMemory;
      state.vibrato.speed = state.vibratoSpeedMemory;
      // Volume-column vibrato is the same per-tick vibrato (VolumeEffectTable maps it to CommandH), so it
      // wants the model's own vibrato effect as well.
      state.vibratoWanted = state.vibratoSpeedMemory > 0 && state.vibratoDepthMemory > 0;
      state.vibratoWantedSpeed = state.vibratoSpeedMemory / 4;
      state.vibratoWantedDepthUnits = state.vibratoDepthMemory;
      state.volumeColumnVibrato = true;
      ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Vibrato)].sites;
      ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Vibrato)].armed;
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::VibratoDepth)].seen;
      ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::VibratoDepth)].carried;
      return;
    }
    ++stats.droppedEvents;
    ++stats.volumeColumn[static_cast<std::size_t>(ItVolumeColumnClass::SetVolume)].dropped;
    if (!reportedFilterEnvelope) {
      diagnostics.push_back("volume-column byte " + std::to_string(volumeByte) +
                            " is outside IT's 0..212 space; the volume command is ignored");
      reportedFilterEnvelope = true;
    }
  };

  // The effect-column init for this row (IT's InitCommand* routines). Runs after the note data.
  const auto applyEffectInit = [&](int channel, int tick) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    const int letter = itLetterOf(state.rowEffect);
    const int param = state.rowParam;
    if (letter != kFxQ) state.retriggerCounter = 0;  // a row without Q clears the running retrigger count
    if (letter < 0) return;
    switch (letter) {
      case kFxD: {
        int p = param;
        if (p == 0) p = state.memoryD;
        else state.memoryD = p;
        const int x = (p >> 4) & 0x0F;
        const int y = p & 0x0F;
        if (y == 0) {
          state.volumeSlidePerTick = x;
          if (x == 0x0F) state.noteVolume = clampInt(state.noteVolume + x, 0, 64);
        } else if (x == 0) {
          state.volumeSlidePerTick = -y;
          if (y == 0x0F) state.noteVolume = clampInt(state.noteVolume - y, 0, 64);
        } else if (y == 0x0F) {
          state.noteVolume = clampInt(state.noteVolume + x, 0, 64);
        } else if (x == 0x0F) {
          state.noteVolume = clampInt(state.noteVolume - y, 0, 64);
        } else {
          state.volumeSlidePerTick = x - y;
        }
        countEffect(stats.effects[static_cast<std::size_t>(kFxD - 1)], Disposition::Carried);
        break;
      }
      case kFxE:
      case kFxF: {
        int p = param;
        if (p == 0) p = state.memoryEFG;
        else state.memoryEFG = p;
        const bool down = letter == kFxE;
        const int high = (p >> 4) & 0x0F;
        const int low = p & 0x0F;
        if (high >= 0x0E) {
          // A FINE/EXTRA-FINE SLIDE WITH A ZERO AMOUNT IS STILL A SEEN SITE (audit finding): the old code
          // `break`ed here, before countEffect, so those cells vanished from the effect census. The site is now
          // counted below like every other E/F cell; only its arithmetic is skipped.
          if (low != 0) {
            const int units = high == 0x0F ? low * 4 : low;
            const double semitones = static_cast<double>(units) / kItSlideUnitsPerSemitone;
            if (state.linearSlides) {
              state.linearPitch += down ? -semitones : semitones;
            } else {
              state.amigaPeriod += down ? static_cast<double>(units) : -static_cast<double>(units);
            }
          }
        } else {
          const int units = p * 4;  // ITTECH: Exx slide value = 4 * effect value
          // POSITIVE = PITCH UP in `pitchSlideUnits` (ITTECH: Exx SlideValue = -4*EffectValue, Fxx = +).
          // The old code fed DOWN as positive here while the fine path above fed it as negative, so gross E/F
          // slides ran BACKWARDS (the user's "pitch bends seem very wrong"). One convention, one application
          // in `updateTick` (linear: += units/64 semitones; Amiga: period -= units).
          state.pitchSlideUnits += down ? -units : units;
        }
        countEffect(stats.effects[static_cast<std::size_t>(letter - 1)], Disposition::Carried);
        break;
      }
      case kFxG: {
        int p = param;
        if (state.linkEffectMemory) {
          if (p == 0) p = state.memoryG;
          else state.memoryG = p;
        } else {
          if (p == 0) p = state.memoryEFG;
          else state.memoryEFG = p;
        }
        state.glideUnits = p * 4;
        state.glideActive = state.glideTargetKey >= 0;
        if (state.glideActive && !state.linearSlides) state.amigaGlide = true;
        // A GFF note is now REPRESENTED (the 0xCC/0xCD slur pair), so its G class counts as carried; every other
        // G parameter keeps the 0xA4 tone-portamento approximation.
        if (state.rowSlurred) {
          countEffect(stats.effects[static_cast<std::size_t>(kFxG - 1)], Disposition::Carried);
        } else {
          countEffect(stats.effects[static_cast<std::size_t>(kFxG - 1)], Disposition::Approximated);
          ++stats.approximatedEvents;
        }
        break;
      }
      case kFxH:
      case kFxU: {
        const int p = param;
        if (p != 0) {
          const int speed = (p >> 4) & 0x0F;
          const int depth = p & 0x0F;
          if (speed > 0) state.vibratoSpeedMemory = speed * 4;
          if (depth > 0) {
            // ITTECH: Hxy depth = y*4, Uxy depth = y; InitCommandH/InitCommandU: Old Effects doubles the
            // depth (`Add AH, AH` in the official source). The old code only doubled H's, which made U in
            // Old-Effects songs half depth.
            int scaled = letter == kFxH ? depth * 4 : depth;
            if (state.oldEffects) scaled *= kOldEffectsVibratoDepthScale;
            state.vibratoDepthMemory = scaled;
          }
        }
        state.vibrato.speed = state.vibratoSpeedMemory;
        state.vibrato.depth = state.vibratoDepthMemory;
        // NOT BAKED ANY MORE (user 2026-10-24): IT's vibrato becomes the model's own 0xB4/0xB5/0xB6 effect,
        // which is what gives the rack its Vibrato tab. The row only says WHAT it wants; `syncNativeLfos`
        // turns the difference against what was already emitted into events.
        state.vibratoWanted = state.vibratoSpeedMemory > 0 && state.vibratoDepthMemory > 0;
        state.vibratoWantedSpeed = state.vibratoSpeedMemory / 4;
        state.vibratoWantedDepthUnits = state.vibratoDepthMemory;
        state.volumeColumnVibrato = false;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Vibrato)].sites;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Vibrato)].armed;
        countEffect(stats.effects[static_cast<std::size_t>(letter - 1)], Disposition::Carried);
        break;
      }
      case kFxI: {
        int p = param;
        if (p == 0) p = state.memoryI;
        else state.memoryI = p;
        state.tremorOnTicks = (p >> 4) & 0x0F;
        state.tremorOffTicks = p & 0x0F;
        if (state.oldEffects) {
          ++state.tremorOnTicks;
          ++state.tremorOffTicks;
        }
        if (state.tremorOnTicks <= 0) state.tremorOnTicks = 1;
        if (state.tremorOffTicks < 0) state.tremorOffTicks = 0;
        state.tremorActive = true;
        state.tremorOn = true;
        state.tremorCounter = state.tremorOnTicks;
        ++stats.tremorSites;
        countEffect(stats.effects[static_cast<std::size_t>(kFxI - 1)], Disposition::Carried);
        break;
      }
      case kFxJ: {
        int p = param;
        if (p == 0) p = state.memoryJ;
        else state.memoryJ = p;
        state.arpeggioX = (p >> 4) & 0x0F;
        state.arpeggioY = p & 0x0F;
        state.arpeggioActive = state.arpeggioX != 0 || state.arpeggioY != 0;
        state.arpeggioBase = state.rowTick;
        countEffect(stats.effects[static_cast<std::size_t>(kFxJ - 1)], Disposition::Carried);
        break;
      }
      case kFxK: {
        // Kxx is vibrato + volume slide: the vibrato half is the same per-note vibrato as H, so it wants the
        // native effect too; the slide half is baked into 0xA3 as before.
        state.vibrato.active = state.vibratoSpeedMemory > 0;
        state.vibrato.speed = state.vibratoSpeedMemory;
        state.vibrato.depth = state.vibratoDepthMemory;
        state.vibratoWanted = state.vibratoSpeedMemory > 0 && state.vibratoDepthMemory > 0;
        state.vibratoWantedSpeed = state.vibratoSpeedMemory / 4;
        state.vibratoWantedDepthUnits = state.vibratoDepthMemory;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Vibrato)].sites;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Vibrato)].armed;
        int p = param;
        if (p == 0) p = state.memoryD;
        else state.memoryD = p;
        const int x = (p >> 4) & 0x0F;
        const int y = p & 0x0F;
        if (y == 0) {
          state.volumeSlidePerTick = x;
          if (x == 0x0F) state.noteVolume = clampInt(state.noteVolume + x, 0, 64);
        } else if (x == 0) {
          state.volumeSlidePerTick = -y;
          if (y == 0x0F) state.noteVolume = clampInt(state.noteVolume - y, 0, 64);
        } else if (y == 0x0F) {
          state.noteVolume = clampInt(state.noteVolume + x, 0, 64);
        } else if (x == 0x0F) {
          state.noteVolume = clampInt(state.noteVolume - y, 0, 64);
        } else {
          state.volumeSlidePerTick = x - y;
        }
        countEffect(stats.effects[static_cast<std::size_t>(kFxK - 1)], Disposition::Carried);
        break;
      }
      case kFxL: {
        state.glideActive = state.glideTargetKey >= 0;
        if (state.glideActive && !state.linearSlides) state.amigaGlide = true;
        int p = param;
        if (p == 0) p = state.memoryD;
        else state.memoryD = p;
        const int x = (p >> 4) & 0x0F;
        const int y = p & 0x0F;
        if (y == 0) {
          state.volumeSlidePerTick = x;
          if (x == 0x0F) state.noteVolume = clampInt(state.noteVolume + x, 0, 64);
        } else if (x == 0) {
          state.volumeSlidePerTick = -y;
          if (y == 0x0F) state.noteVolume = clampInt(state.noteVolume - y, 0, 64);
        } else if (y == 0x0F) {
          state.noteVolume = clampInt(state.noteVolume + x, 0, 64);
        } else if (x == 0x0F) {
          state.noteVolume = clampInt(state.noteVolume - y, 0, 64);
        } else {
          state.volumeSlidePerTick = x - y;
        }
        countEffect(stats.effects[static_cast<std::size_t>(kFxL - 1)], Disposition::Approximated);
        ++stats.approximatedEvents;
        break;
      }
      case kFxM:
        if (param <= 0x40) {
          state.channelVolume = param;
          state.memoryM = param;
          ++stats.channelVolumeEvents;
        } else {
          ++stats.clampedValues;
        }
        countEffect(stats.effects[static_cast<std::size_t>(kFxM - 1)], Disposition::Carried);
        break;
      case kFxN: {
        int p = param;
        if (p == 0) p = state.memoryN;
        else state.memoryN = p;
        const int x = (p >> 4) & 0x0F;
        const int y = p & 0x0F;
        if (y == 0) state.channelVolumeSlide = x;
        else if (x == 0) state.channelVolumeSlide = -y;
        else if (y == 0x0F) state.channelVolume = clampInt(state.channelVolume + x, 0, 64);
        else if (x == 0x0F) state.channelVolume = clampInt(state.channelVolume - y, 0, 64);
        else state.channelVolumeSlide = x - y;
        countEffect(stats.effects[static_cast<std::size_t>(kFxN - 1)], Disposition::Carried);
        break;
      }
      case kFxO: {
        int p = param;
        if (p == 0) p = state.memoryO;
        else state.memoryO = p;
        state.sampleOffset = p * 256;
        countEffect(stats.effects[static_cast<std::size_t>(kFxO - 1)], Disposition::Dropped);
        ++stats.droppedEvents;
        break;
      }
      case kFxP: {
        // ITTECH/IT_M_EFF.INC InitCommandP: **Px0 slides LEFT by x, P0y slides RIGHT by y** (official:
        // `[DI+40h] = -x` for x0 and `+y` for 0y; pan 0 = left, 64 = right). PxF pans LEFT by x once, PFx
        // pans RIGHT by y once. A Pxy with BOTH nibbles non-F is a NO-OP in IT (InitCommandP7 returns), which
        // this used to get wrong twice: the two per-tick directions were inverted and the both-nonzero case
        // slid x-y per tick. (Audit finding, docs/140 §9.)
        const int x = (param >> 4) & 0x0F;
        const int y = param & 0x0F;
        if (y == 0) state.panSlide = -x;                              // Px0: left
        else if (x == 0) state.panSlide = y;                          // P0y: right
        else if (y == 0x0F) state.panBase = clampDouble(state.panBase - x, 0.0, 64.0);  // PxF: left now
        else if (x == 0x0F) state.panBase = clampDouble(state.panBase + y, 0.0, 64.0);  // PFx: right now
        countEffect(stats.effects[static_cast<std::size_t>(kFxP - 1)], Disposition::Carried);
        break;
      }
      case kFxQ: {
        int p = param;
        if (p == 0) p = state.retriggerMemory;
        else state.retriggerMemory = p;
        const int x = (p >> 4) & 0x0F;
        const int y = p & 0x0F;
        state.retriggerActive = state.noteActive;
        state.retriggerInterval = std::max(1, y);
        // IT's retrigger counter persists across rows.  Explicit note data reinitialises it to y;
        // without note data the tick-0 countdown runs in the main loop (IT 2.14 it2play).
        if (state.rowNoteData) state.retriggerCounter = state.retriggerInterval;
        state.retriggerVolumeDelta = 0;
        state.retriggerNumerator = 1;
        state.retriggerDenominator = 1;
        switch (x) {
          case 0: case 8: break;
          case 1: state.retriggerVolumeDelta = -1; break;
          case 2: state.retriggerVolumeDelta = -2; break;
          case 3: state.retriggerVolumeDelta = -4; break;
          case 4: state.retriggerVolumeDelta = -8; break;
          case 5: state.retriggerVolumeDelta = -16; break;
          case 6: state.retriggerNumerator = 2; state.retriggerDenominator = 3; break;
          case 7: state.retriggerNumerator = 1; state.retriggerDenominator = 2; break;
          case 9: state.retriggerVolumeDelta = 1; break;
          case 10: state.retriggerVolumeDelta = 2; break;
          case 11: state.retriggerVolumeDelta = 4; break;
          case 12: state.retriggerVolumeDelta = 8; break;
          case 13: state.retriggerVolumeDelta = 16; break;
          case 14: state.retriggerNumerator = 3; state.retriggerDenominator = 2; break;
          case 15: state.retriggerNumerator = 2; state.retriggerDenominator = 1; break;
          default: break;
        }
        countEffect(stats.effects[static_cast<std::size_t>(kFxQ - 1)], Disposition::Carried);
        break;
      }
      case kFxR: {
        const int p = param;
        if (p != 0) {
          const int speed = (p >> 4) & 0x0F;
          const int depth = p & 0x0F;
          if (speed > 0) state.tremoloSpeedMemory = speed * 4;
          // InitCommandR: `ShL AH,1` -> depth = y*2 (no Old-Effects doubling for tremolo).
          if (depth > 0) state.tremoloDepthMemory = depth * 2;
        }
        state.tremolo.speed = state.tremoloSpeedMemory;
        state.tremolo.depth = state.tremoloDepthMemory;
        // The model's own tremolo effect (0xB8/0xB9/0xBA); see syncNativeLfos.
        state.tremoloWanted = state.tremoloSpeedMemory > 0 && state.tremoloDepthMemory > 0;
        state.tremoloWantedSpeed = state.tremoloSpeedMemory / 4;
        state.tremoloWantedDepthUnits = state.tremoloDepthMemory;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Tremolo)].sites;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Tremolo)].armed;
        countEffect(stats.effects[static_cast<std::size_t>(kFxR - 1)], Disposition::Carried);
        break;
      }
      case kFxS: {
        const int sub = (param >> 4) & 0x0F;
        const int value = param & 0x0F;
        ItEffectStat& stat = stats.effects[static_cast<std::size_t>(kFxS - 1)];
        ItEffectStat& subStat = stats.subcommands[static_cast<std::size_t>(sub)];
        const auto finish = [&](Disposition disposition) {
          countEffect(stat, disposition);
          ++subStat.seen;
          switch (disposition) {
            case Disposition::Carried: ++subStat.carried; break;
            case Disposition::Approximated: ++subStat.approximated; ++stats.approximatedEvents; break;
            case Disposition::Dropped: ++subStat.dropped; ++stats.droppedEvents; break;
          }
        };
        switch (sub) {
          case kSubS3:
            state.vibrato.waveform = value & 3;
            finish(Disposition::Carried);
            break;
          case kSubS4:
            state.tremolo.waveform = value & 3;
            finish(Disposition::Carried);
            break;
          case kSubS5:
            state.panbrello.waveform = value & 3;
            state.panbrello.position = 0;
            finish(Disposition::Carried);
            break;
          case kSubS7:
            switch (value) {
              case 0: case 1: case 2:
                finish(Disposition::Dropped);  // past-note cut/off/fade: one-note-per-track cuts them anyway
                break;
              case 3: case 4: case 5: case 6:
                if (state.noteActive) state.activeNna = value - 3;
                finish(Disposition::Carried);  // S73..S76: set current foreground note's NNA (Cut/Continue/Off/Fade)
                break;
              case 7: state.volumeEnvForcedOff = true; state.volumeEnv.enabled = false; finish(Disposition::Carried); break;
              case 8: state.volumeEnvForcedOff = false; finish(Disposition::Carried); break;
              case 9: state.panEnvForcedOff = true; state.panEnv.enabled = false; finish(Disposition::Carried); break;
              case 10: state.panEnvForcedOff = false; finish(Disposition::Carried); break;
              case 11: state.pitchEnvForcedOff = true; state.pitchEnv.enabled = false; finish(Disposition::Carried); break;
              case 12: state.pitchEnvForcedOff = false; finish(Disposition::Carried); break;
              default: finish(Disposition::Dropped); break;
            }
            break;
          case kSubS8:
            state.panBase = clampDouble(static_cast<double>((value * 17 + 2) / 4), 0.0, 64.0);
            finish(Disposition::Carried);
            break;
          case kSubS9:
            finish(Disposition::Dropped);
            break;
          case kSubSA:
            state.sampleOffset |= value << 16;
            finish(Disposition::Dropped);
            break;
          case kSubSC:
            if (state.noteActive) {
              state.scheduledCutTick = tick + value;
              ++stats.noteCuts;
            }
            finish(Disposition::Carried);
            break;
          case kSubSD:  // the data delay was applied by pass 1's `dataDelay`
            finish(Disposition::Carried);
            break;
          case kSubSF:
            // SFx SELECTS THE PARAMETERED MACRO Z00-Z7F RUN from now on (docs/221). The selection has no
            // canonical event of its own: its effect is visible in what the following Z commands do, which
            // is exactly what the import resolves. A module without any SFx cell stays on SF0, IT's default.
            state.activeParameteredMacro = value & 0x0F;
            finish(Disposition::Carried);
            break;
          default:  // S0x/S1x/S2x: IT itself no-ops these (CommandSTable)
            finish(Disposition::Dropped);
            break;
        }
        break;
      }
      case kFxX: {
        const int pan = clampInt((param + 2) >> 2, 0, 64);
        state.panBase = static_cast<double>(pan);
        state.memoryX = pan;
        countEffect(stats.effects[static_cast<std::size_t>(kFxX - 1)], Disposition::Carried);
        break;
      }
      case kFxY: {
        const int p = param;
        if (p != 0) {
          const int speed = (p >> 4) & 0x0F;
          const int depth = p & 0x0F;
          // InitCommandY: speed is the raw x nibble (a 4x larger table = 4x slower); depth = y*2.
          if (speed > 0) state.panbrelloSpeedMemory = speed;
          if (depth > 0) state.panbrelloDepthMemory = depth * 2;
        }
        state.panbrello.speed = state.panbrelloSpeedMemory;
        state.panbrello.depth = state.panbrelloDepthMemory;
        // The model's own pan LFO (0xBC/0xBD/0xBE), so the Pan tab carries the panbrello nodes.
        state.panLfoWanted = state.panbrelloSpeedMemory > 0 && state.panbrelloDepthMemory > 0;
        state.panLfoWantedSpeed = state.panbrelloSpeedMemory;
        state.panLfoWantedDepthUnits = state.panbrelloDepthMemory;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Panbrello)].sites;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Panbrello)].armed;
        countEffect(stats.effects[static_cast<std::size_t>(kFxY - 1)], Disposition::Carried);
        break;
      }
      case kFxZ: {
        // THE TRACKER FILTER (docs/221). `Zxx` is the MIDI-macro command, not a fixed filter command: what
        // it does is defined by the module's own MIDI macro configuration (or IT's default one), and the
        // internal messages `F0F000xx` / `F0F001xx` / `FA`/`FC`/`FF` are the only ones this program can
        // execute. Each resolved filter message becomes a model event at this cell's tick, so the effect
        // rack's Cutoff/Resonance lanes and the IT writer read the VALUES THE FILE COMMANDS.
        ItEffectStat& stat = stats.effects[static_cast<std::size_t>(kFxZ - 1)];
        ++stats.filterZCommands;
        const FilterMacroResult resolved =
            resolveZCommand(module.midiMacros, state.activeParameteredMacro, param);
        if (resolved.unresolved) {
          ++stats.filterMacroUnresolved;
          if (!reportedUnresolvedFilterMacro) {
            reportedUnresolvedFilterMacro = true;
            diagnostics.push_back("filter: a Zxx macro could not be fully resolved (" +
                                  resolved.reason +
                                  "); every filter message that WAS resolved is carried, the rest is "
                                  "counted in stats.filterMacroUnresolved");
          }
        }
        if (!resolved.filterMessage) {
          // A Zxx that runs only MIDI/plugin messages has no canonical sink. IT's own Zxx defaults are
          // filter commands, so this is a module with a custom macro configuration; named, not guessed.
          countEffect(stat, Disposition::Dropped);
          ++stats.droppedEvents;
          ++stats.filterNonFilterZ;
          break;
        }
        NoteRecord* sameTickNote = nullptr;
        if (state.noteRecord >= 0 &&
            state.noteRecord < static_cast<int>(sim.notes[static_cast<std::size_t>(channel)].size())) {
          NoteRecord& candidate =
              sim.notes[static_cast<std::size_t>(channel)][static_cast<std::size_t>(state.noteRecord)];
          if (candidate.tick == tick) sameTickNote = &candidate;
        }
        for (const FilterCommand& command : resolved.commands) {
          switch (command.kind) {
            case FilterCommandKind::Cutoff: {
              const int value = clampInt(command.value, 0, 127);
              if (sameTickNote != nullptr) sameTickNote->initialFilterCutoff = value;
              if (value != state.filterCutoff) {
                pushBaked(channel, tick, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                          "FilterCutoff", {static_cast<std::uint8_t>(value)});
                state.filterCutoff = value;
                ++stats.filterCutoffEvents;
              }
              break;
            }
            case FilterCommandKind::Resonance: {
              const int value = clampInt(command.value, 0, 127);
              if (sameTickNote != nullptr) sameTickNote->initialFilterResonance = value;
              if (value != state.filterResonance) {
                pushBaked(channel, tick, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                          "FilterResonance", {static_cast<std::uint8_t>(value)});
                state.filterResonance = value;
                ++stats.filterResonanceEvents;
              }
              break;
            }
            case FilterCommandKind::Reset:
              if (sameTickNote != nullptr) {
                sameTickNote->initialFilterCutoff = 127;
                sameTickNote->initialFilterResonance = 0;
              }
              // FA/FC/FF: cutoff open, resonance none. Only the halves that actually CHANGE are written,
              // so a reset after a filter-off state does not add two points that say nothing.
              if (state.filterCutoff != 127) {
                pushBaked(channel, tick, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                          "FilterCutoff", {127});
                state.filterCutoff = 127;
                ++stats.filterCutoffEvents;
              }
              if (state.filterResonance != 0) {
                pushBaked(channel, tick, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                          "FilterResonance", {0});
                state.filterResonance = 0;
                ++stats.filterResonanceEvents;
              }
              ++stats.filterResets;
              break;
          }
        }
        countEffect(stat, Disposition::Carried);
        break;
      }
      default:
        break;
    }
  };

  // Qxy's countdown/transform/retrigger, shared by tick 0 (when the row has no explicit note) and
  // the non-row ticks.  The counter persists across consecutive Q rows and is cleared by a row
  // without Q; explicit note data reinitialises it in applyEffectInit instead of decrementing here.
  const auto retriggerTick = [&](int channel, int tick) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (--state.retriggerCounter > 0) return;
    state.retriggerCounter = state.retriggerInterval;
    if (state.retriggerNumerator != 1 || state.retriggerDenominator != 1) {
      state.noteVolume = clampInt(
          state.noteVolume * state.retriggerNumerator / state.retriggerDenominator, 0, 64);
    } else {
      state.noteVolume = clampInt(state.noteVolume + state.retriggerVolumeDelta, 0, 64);
    }
    const int key = state.writtenNote;
    if (key >= 0) {
      CellResolution resolution;
      resolution.modelKey = state.modelKey;
      resolution.program = state.program;
      endCurrentNote(channel, tick);
      startNote(channel, tick, key, resolution, state.velocity);
      state.emittedSlide = 0;
      ++stats.retriggersBaked;
    }
  };

  // The per-tick effect updates for ticks inside a row (IT's Command* routines, non-row frames).
  const auto updateTick = [&](int channel, int tick) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (state.fineVolume != 0) {
      state.noteVolume = clampInt(state.noteVolume + state.fineVolume, 0, 64);
      state.fineVolume = 0;
    }
    if (state.volumeSlidePerTick != 0) {
      state.noteVolume = clampInt(state.noteVolume + state.volumeSlidePerTick, 0, 64);
    }
    if (state.channelVolumeSlide != 0) {
      state.channelVolume = clampInt(state.channelVolume + state.channelVolumeSlide, 0, 64);
    }
    if (state.panSlide != 0) {
      state.panBase = clampDouble(state.panBase + static_cast<double>(state.panSlide), 0.0, 64.0);
    }
    if (state.pitchSlideUnits != 0) {
      if (state.linearSlides) {
        state.linearPitch += static_cast<double>(state.pitchSlideUnits) / kItSlideUnitsPerSemitone;
      } else {
        // `pitchSlideUnits` is POSITIVE = PITCH UP (the linear-slide convention); an Amiga-mode slide raises
        // the period when the pitch goes down, hence the negation.
        state.amigaPeriod -= static_cast<double>(state.pitchSlideUnits);
      }
    }
    if (state.glideActive) {
      const int targetKey = state.glideTargetKey;
      if (state.linearSlides && targetKey >= 0) {
        const double targetSemitones = static_cast<double>(targetKey - state.modelKey);
        const double step = static_cast<double>(state.glideUnits) / kItSlideUnitsPerSemitone;
        if (state.glideSemitones < targetSemitones) {
          state.glideSemitones = std::min(targetSemitones, state.glideSemitones + step);
        } else if (state.glideSemitones > targetSemitones) {
          state.glideSemitones = std::max(targetSemitones, state.glideSemitones - step);
        } else {
          state.glideActive = false;
        }
      } else if (state.amigaGlide) {
        const double step = static_cast<double>(state.glideUnits);
        if (state.amigaPeriod < state.amigaTargetPeriod) {
          state.amigaPeriod = std::min(state.amigaTargetPeriod, state.amigaPeriod + step);
        } else if (state.amigaPeriod > state.amigaTargetPeriod) {
          state.amigaPeriod = std::max(state.amigaTargetPeriod, state.amigaPeriod - step);
        } else {
          state.glideActive = false;
          state.amigaGlide = false;
        }
      }
    }
    // THE CHANNEL LFOs ARE NOT BAKED ANY MORE. H/U (vibrato), R (tremolo) and Y (panbrello) are emitted as the
    // model's own 0xB4/0xB8/0xBC families by `syncNativeLfos`, so they appear as their own rack tabs and use the
    // Player's AKAO LFO path. THE SAMPLE AUTOVIBRATO IS ADVANCED IN THE TICK LOOP, not here: IT's UpdateVibrato
    // runs every tick for as long as the note sounds, while `updateTick` only runs on ticks of a row WITH a cell,
    // so baking it here made it stop after the first cell row (measured: jp_title's 1,430 autovibrato notes only
    // moved for one row). See `advanceAutovibrato` below.
    if (state.arpeggioActive) {
      const int phase = (tick - state.arpeggioBase) % 3;
      state.arpeggioOffset = phase == 0 ? 0 : (phase == 1 ? state.arpeggioX : state.arpeggioY);
      ++stats.arpeggioTicks;
    } else {
      state.arpeggioOffset = 0;
    }
    if (state.tremorActive) {
      if (--state.tremorCounter <= 0) {
        state.tremorOn = !state.tremorOn;
        state.tremorCounter = state.tremorOn ? state.tremorOnTicks : state.tremorOffTicks;
        if (state.tremorCounter <= 0) state.tremorCounter = 1;
      }
    }
    if (state.retriggerActive && state.noteActive) retriggerTick(channel, tick);
  };

  // Envelope stepping, the fade, and the note-end rules (IT UpdateInstruments).
  const auto stepEnvelopes = [&](int channel, int tick) {
    ChannelState& state = states[static_cast<std::size_t>(channel)];
    if (!state.noteActive) return;
    if (state.scheduledCutTick >= 0 && tick >= state.scheduledCutTick) {
      endCurrentNote(channel, tick);
      return;
    }
    if (state.volumeEnv.enabled) state.volumeEnv.step();
    if (state.panEnv.enabled) state.panEnv.step();
    if (state.pitchEnv.enabled) state.pitchEnv.step();
    if (state.volumeEnv.enabled && !state.volumeEnv.running() && !state.fadeActive) {
      state.fadeActive = true;
      ++stats.fadeOutNotes;
    }
    if (state.fadeActive) state.fadeLevel = std::max(0, state.fadeLevel - state.fadeOut);
    if (state.fadeActive && state.fadeLevel <= 0) {
      endCurrentNote(channel, tick);
      return;
    }
    if (state.releasing && state.lastLevel == 0) endCurrentNote(channel, tick);
  };

  // ---- the tick loop ----
  int globalVolume = clampInt(module.header.globalVolume, 0, 128);
  std::size_t globalVolumeIndex = 0;
  // THE ROW'S TEMPO, for the native LFO rate mapping: IT's speed nibble is per-tick and the driver's rate
  // code is in Hz, so the arm code depends on the tempo in force at that row.
  int currentBpm = clampInt(module.header.initialTempo, 32, 255);
  std::size_t tempoIndex = 0;
  const int songEnd = std::max(walk.songEndTick, 1);

  for (int tick = 0; tick <= songEnd; ++tick) {
    while (tempoIndex < walk.tempoChanges.size() && walk.tempoChanges[tempoIndex].first <= tick) {
      currentBpm = clampInt(walk.tempoChanges[tempoIndex].second, 32, 255);
      ++tempoIndex;
    }
    while (globalVolumeIndex < walk.globalVolumeChanges.size() &&
           walk.globalVolumeChanges[globalVolumeIndex].first <= tick) {
      globalVolume = walk.globalVolumeChanges[globalVolumeIndex].second;
      ++globalVolumeIndex;
    }
    for (int channel = 0; channel < kMaxChannels; ++channel) {
      ChannelState& state = states[static_cast<std::size_t>(channel)];
      const std::vector<RowSlot>& slots = walk.slots[static_cast<std::size_t>(channel)];
      bool rowStarted = false;
      bool noteStartedThisTick = false;
      while (state.nextSlot < slots.size() && slots[state.nextSlot].tick <= tick) {
        const RowSlot& slot = slots[state.nextSlot];
        ++state.nextSlot;
        if (slot.tick < tick) continue;
        rowStarted = true;
        state.started = true;
        state.rowTick = tick;
        state.rowTicks = std::max(1, slot.rowTicks);
        state.channelEndTick = tick + state.rowTicks;
        state.rowEffect = slot.effect;
        state.rowParam = slot.param;
        state.volumeSlidePerTick = 0;
        state.fineVolume = 0;
        state.channelVolumeSlide = 0;
        state.panSlide = 0;
        state.pitchSlideUnits = 0;
        state.retriggerActive = false;
        state.tremorActive = false;
        state.arpeggioActive = false;
        state.arpeggioOffset = 0;
        state.vibrato.active = false;
        state.tremolo.active = false;
        state.panbrello.active = false;
        state.volumeColumnVibrato = false;
        // A ROW WITHOUT THE EFFECT TURNS IT OFF (IT's InitNoCommand clears the update flag), so the wanted
        // state is cleared here and re-armed only by this row's H/U/R/Y, K or volume-column vibrato.
        state.vibratoWanted = false;
        state.tremoloWanted = false;
        state.panLfoWanted = false;
        state.rowSlurred = false;
        state.vibratoSemitones = 0.0;
        state.tremoloVolume = 0;
        state.panbrelloPan = 0;
        state.autovibratoSemitones = 0.0;
        state.rowNoteData = slot.note != kNone;
        if (slot.dataDelay > 0) {
          state.dataPending = true;
          state.dataTick = tick + slot.dataDelay;
          state.pendingNote = slot.note;
          state.pendingInstrument = slot.instrument;
          state.pendingVolume = slot.volume;
          applyEffectInit(channel, tick);
        } else {
          applyNoteData(channel, tick, slot.note, slot.instrument, slot.volume);
          noteStartedThisTick = state.noteActive && state.noteStartTick == tick;
          applyEffectInit(channel, tick);
        }
      }
      if (state.dataPending && state.dataTick <= tick) {
        state.dataPending = false;
        applyNoteData(channel, tick, state.pendingNote, state.pendingInstrument, state.pendingVolume);
        noteStartedThisTick = state.noteActive && state.noteStartTick == tick;
      }
      // A Q row with no explicit note column decrements immediately on tick 0 (IT's retrigger counter
      // rule).  Rows with a note data byte reinitialise the counter in applyEffectInit and start
      // counting on the next tick instead.
      if (rowStarted && state.retriggerActive && state.noteActive && !state.rowNoteData &&
          state.rowTick == tick) {
        retriggerTick(channel, tick);
      }
      // AN EMPTY ROW ENDS THE ROW-SCOPED EFFECTS. IT's InitNoCommand clears the channel's update state, so a
      // row without a cell stops the LFOs and the other per-row effects; the boundary tick is known from the
      // last row that had a cell. This used to leave the modulation state FROZEN at its last non-row-tick value
      // (arpeggio stuck at +x, tremor stuck off = silence) for the rest of the note, because `updateTick` only
      // runs on ticks inside a row that had a cell. (Audit finding Q7.)
      if (!rowStarted && state.started && tick == state.channelEndTick && tick > state.rowTick) {
        state.vibratoWanted = false;
        state.tremoloWanted = false;
        state.panLfoWanted = false;
        state.arpeggioActive = false;
        state.arpeggioOffset = 0;
        state.tremorActive = false;
        state.retriggerActive = false;
        state.retriggerCounter = 0;
        state.volumeSlidePerTick = 0;
        state.fineVolume = 0;
        state.channelVolumeSlide = 0;
        state.panSlide = 0;
        state.pitchSlideUnits = 0;
        state.glideActive = false;
        state.amigaGlide = false;
        syncNativeLfos(channel, tick, currentBpm);
      }
      // THE NATIVE LFO EVENTS GO OUT AT THE ROW BOUNDARY, after this row's effect/volume-column/note data has
      // said what it wants (0xB4/0xB8/0xBC families, see syncNativeLfos).
      if (rowStarted) syncNativeLfos(channel, tick, currentBpm);
      if (!state.started) continue;
      if (!state.noteActive && tick > state.channelEndTick && state.nextSlot >= slots.size()) continue;
      state.globalVolume = globalVolume;
      // SAMPLE AUTOVIBRATO ADVANCES EVERY TICK: IT's UpdateVibrato (IT_MUSIC.ASM 4275-4342) runs on every tick
      // for as long as the note sounds, so it must not be gated on this row having a cell (that gate made it
      // stop after the first cell row - measured on jp_title's 1,430 autovibrato notes). It stays BAKED as
      // 0xD8 pitch because the driver has no per-sample LFO equivalent.
      if (state.autovibratoActive && state.noteActive) {
        state.autovibratoPosition = (state.autovibratoPosition + state.autovibratoSpeed) & 0xFF;
        state.autovibratoAccum += state.autovibratoRate;
        const int sweepDepth = clampInt(state.autovibratoAccum >> 8, 0, state.autovibratoDepth);
        const int wave = itWaveValue(state.autovibratoWaveform, state.autovibratoPosition, channel, tick, 3);
        state.autovibratoSemitones =
            static_cast<double>(itLfoDelta(wave, sweepDepth)) / kItSlideUnitsPerSemitone;
        ++stats.lfos[static_cast<std::size_t>(ItLfoClass::Autovibrato)].baked;
      } else if (!state.noteActive) {
        state.autovibratoSemitones = 0.0;
      }
      if (!noteStartedThisTick) stepEnvelopes(channel, tick);
      if (!rowStarted && tick > state.rowTick && tick < state.rowTick + state.rowTicks) {
        updateTick(channel, tick);
      }
      emitState(channel, tick);
    }
  }
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    if (states[static_cast<std::size_t>(channel)].noteActive) endCurrentNote(channel, songEnd);
  }
  return sim;
}

// ---- assembly: Note/Tie emission, sorting, offsets, velocities, loop pair, End ---------------------------

int appendNoteEvents(const NoteRecord& record, int trackEndTick, std::vector<Event>& events,
                     ItImportStats& stats, Simulation& sim) {
  int span = record.endTick > record.tick ? record.endTick - record.tick : 1;
  if (record.tick + span > trackEndTick) span = std::max(1, trackEndTick - record.tick);
  int index = ladderIndexFor(span);
  if (index < 0) {
    index = shortestLadderIndex();
    ++sim.noteShortfalls;
    ++stats.approximatedEvents;
  }
  const int noteTicks = ladderValue(index);
  const int pitchClass = ((record.modelKey % 12) + 12) % 12;
  Event note;
  note.tick = record.tick;
  note.opcode = static_cast<std::uint8_t>(clampInt(pitchClass * 11 + index, 0, 0x83));
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.key = record.modelKey;
  note.duration = noteTicks;
  note.deltaTime = std::max(noteTicks, 1);
  note.initialFilterCutoff = static_cast<std::int8_t>(record.initialFilterCutoff);
  note.initialFilterResonance = static_cast<std::int8_t>(record.initialFilterResonance);
  events.push_back(note);
  ++stats.notes;
  int residual = span - noteTicks;
  int tieTick = record.tick + noteTicks;
  int ties = 0;
  while (residual >= 3 && ties < kItMaxNoteTies) {
    int tieIndex = ladderIndexFor(residual);
    if (tieIndex < 0) break;
    const int tieTicks = ladderValue(tieIndex);
    Event tie;
    tie.tick = tieTick;
    tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
    tie.category = Category::Tie;
    tie.mnemonic = "Tie";
    tie.key = record.modelKey;
    tie.duration = tieTicks;
    tie.deltaTime = tieTicks;
    events.push_back(tie);
    ++stats.ties;
    tieTick += tieTicks;
    residual -= tieTicks;
    ++ties;
  }
  if (residual != 0) {
    ++sim.noteShortfalls;
    ++stats.approximatedEvents;
  }
  return record.velocity >= 0 ? velocityForVolumeColumn(record.velocity) : 127;
}

int eventRank(const Event& event) {
  switch (event.opcode) {
    case 0xE8: return 0;                 // tempo first at a tick
    case 0xC8: return 1;                 // loop start
    case 0xA1: case 0xAD: case 0xAE: case 0xAF: case 0xB1: case 0xB2: case 0xB7: case 0xBB:
    case 0xBF: case 0xCC: case 0xCD: return 2;  // program / envelope / slur flags before the note they touch
    case 0xCA: return 7;                 // loop again after the body
    case 0xA0: return 9;                 // End last
    default: break;
  }
  if (event.category == Category::Note) return 4;
  if (event.category == Category::Tie) return 5;
  return 3;
}

}  // namespace

// ---- the effect names accessor ---------------------------------------------------------------------------

const char* itEffectName(int letter) noexcept {
  if (letter < 0 || letter >= kItEffectLetters) return "?";
  return kEffectNames[static_cast<std::size_t>(letter)];
}

// ---- the import ------------------------------------------------------------------------------------------

Result<ItImport> importIt(const Module& module, const ItImportOptions& options) {
  Result<ItImport> failed{};
  const auto fail = [&failed](Code code, std::string detail) -> Result<ItImport> {
    failed.error = Error{code, std::move(detail), 0};
    return failed;
  };
  if (module.orders.empty() && module.patterns.empty()) {
    return fail(Code::TooSmall, "the module carries no order list and no patterns; there is nothing to map");
  }
  if (static_cast<int>(module.patterns.size()) > kMaxPatterns) {
    return fail(Code::CorruptHeader, "the module declares " + std::to_string(module.patterns.size()) +
                                         " patterns; IT's ceiling is " + std::to_string(kMaxPatterns));
  }

  ItImport out;
  ItImportStats& stats = out.stats;
  std::vector<std::string>& diagnostics = out.diagnostics;

  // ---- 1. the timeline ---------------------------------------------------------------------------------
  TimelineWalk walk = walkTimeline(module, stats, diagnostics);
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    if (!walk.slots[static_cast<std::size_t>(channel)].empty()) ++stats.sourceChannels;
  }

  // ---- 2. the bank (it_bank.h builds the samples, the InstrumentModel and the resolver) ----------------
  ItBankResult bankBuild;
  const ItBankResult* bank = nullptr;
  if (options.buildBank) {
    bankBuild = buildItBank(module, options.bank);
    if (!bankBuild.ok()) {
      diagnostics.push_back("bank: " + bankBuild.error);
    }
    bank = &bankBuild;
    out.hasBank = !bankBuild.bank.articulations.empty();
    for (const std::string& line : bankBuild.diagnostics) diagnostics.push_back("bank: " + line);
    stats.bankPrograms = bankBuild.stats.programs;
    stats.bankSamples = bankBuild.stats.samplesConverted;
    stats.bankEncodedBytes = static_cast<int>(bankBuild.stats.encodedBytes);
    stats.bankOctaveCopies = bankBuild.stats.octaveCopies;
    // The Instruments tab's tracker envelopes / initial filters come from the bank build (docs/221); the
    // import's own counters mirror them so the report has one sentence with all three facts.
    stats.instrumentEnvelopes = bankBuild.stats.instrumentEnvelopes;
    stats.filterInstrumentDefaults = bankBuild.stats.filterInstrumentDefaults;
    stats.filterEnvelopeInstruments = bankBuild.stats.filterEnvelopeInstruments;
    out.bankLabel = "Impulse Tracker sample bank (" + std::to_string(bankBuild.stats.programs) +
                    " program(s), " + std::to_string(bankBuild.stats.samplesConverted) + " sample(s), " +
                    std::to_string(bankBuild.stats.octaveCopies) + " octave copy(ies), " +
                    std::to_string(bankBuild.stats.encodedBytes) + " encoded bytes)";
  }

  // ---- 3. the channel simulation -----------------------------------------------------------------------
  Simulation sim = simulateChannels(module, walk, bank, options, stats, diagnostics);

  // ---- 4. assemble the tracks --------------------------------------------------------------------------
  Sequence& sequence = out.sequence;
  sequence.ppqn = kItModelPpqn;
  sequence.driver = SourceDriver::Akao;  // the events are canonical AKAO opcodes, exactly as the NDS import
  // THE `^^^` NOTE CUT IS A TRACKER FACT THIS MODEL ENCODES AS A `0xB2` EVENT (akao_seq.h's flag). Set HERE
  // and nowhere else, so the writer can tell its own round-trip marker from a source driver's release-rate
  // command whose operand means something else entirely.
  sequence.itNoteCutMarkers = true;
  sequence.reverbType = 0;               // Impulse Tracker has no reverb unit (user item 8)
  sequence.snesEcho = codec::akao::SnesEchoState{};  // and no S-DSP echo
  sequence.offset = 0;
  sequence.vma = 0;
  sequence.id = 0;
  sequence.size = 0;
  sequence.length = 0;

  // The tempo lane, on the first kept track.
  std::vector<Event> tempoEvents;
  tempoEvents.push_back(makeTempo(0, edit::periodForBpm(static_cast<double>(clampInt(module.header.initialTempo, 1, 255)),
                                                       kItModelPpqn)));
  for (const auto& change : walk.tempoChanges) {
    if (change.first == 0 && change.second == module.header.initialTempo) continue;
    tempoEvents.push_back(makeTempo(change.first, edit::periodForBpm(static_cast<double>(change.second),
                                                                    kItModelPpqn)));
    ++stats.tempoEvents;
  }
  stats.tempoEvents = static_cast<int>(tempoEvents.size());

  // The song's loop: only tracks with music inside the loop body carry the pair (a track whose notes all end
  // before the loop point plays once, exactly as a channel with no notes in the loop body stays silent).
  const bool loop = walk.hasLoop && walk.loopEndTick > walk.loopStartTick;
  if (walk.hasLoop && !loop) {
    diagnostics.push_back("the timeline's loop start and end are the same tick; the song is emitted as a "
                          "one-shot rather than a degenerate loop");
  }
  bool anyLoopPair = false;

  int keptTrackCount = 0;
  std::vector<int> channelToTrack(kMaxChannels, -1);
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    const bool hasNotes = !sim.notes[static_cast<std::size_t>(channel)].empty();
    if (hasNotes) {
      channelToTrack[static_cast<std::size_t>(channel)] = keptTrackCount++;
    }
  }
  stats.keptTracks = keptTrackCount;
  stats.droppedTracks = 0;
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    if (channelToTrack[static_cast<std::size_t>(channel)] >= 0) continue;
    if (sim.used[static_cast<std::size_t>(channel)] ||
        !walk.slots[static_cast<std::size_t>(channel)].empty()) {
      ++stats.droppedTracks;  // a channel with effects but no note: nothing to sound (the NDS rule)
    }
  }


  if (keptTrackCount > 0) {
    sequence.tracks.resize(static_cast<std::size_t>(keptTrackCount));
    for (int channel = 0; channel < kMaxChannels; ++channel) {
      const int trackIndex = channelToTrack[static_cast<std::size_t>(channel)];
      if (trackIndex < 0) continue;
      std::vector<Event>& events = sim.events[static_cast<std::size_t>(channel)];
      const std::vector<NoteRecord>& records = sim.notes[static_cast<std::size_t>(channel)];
      const int songEnd = std::max(walk.songEndTick, 1);
      // The loop pair goes on every track with music inside the body.
      bool hasBody = false;
      if (loop) {
        for (const NoteRecord& record : records) {
          if (record.tick >= walk.loopStartTick) hasBody = true;
        }
        for (const Event& event : events) {
          if (event.tick >= walk.loopStartTick) hasBody = true;
        }
        if (hasBody) {
          events.push_back(makeControl(walk.loopStartTick, 0xC8, Category::Loop, "LoopStart", {}));
          events.push_back(makeControl(walk.loopEndTick, 0xCA, Category::Loop, "LoopAgain", {}));
          anyLoopPair = true;
        }
      }
      // The note events (the span is known only now).
      std::vector<int> velocities;
      for (const NoteRecord& record : records) {
        const int endTick = record.endTick > record.tick ? record.endTick : songEnd;
        NoteRecord bounded = record;
        bounded.endTick = endTick;
        velocities.push_back(appendNoteEvents(bounded, songEnd + 1, events, stats, sim));
      }
      if (keptTrackCount > 0 && trackIndex == 0) {
        events.insert(events.end(), tempoEvents.begin(), tempoEvents.end());
      }
      const int endTick = songEnd + 1;
      events.push_back(makeControl(endTick, 0xA0, Category::End, "End", {}));
      std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return eventRank(a) < eventRank(b);
      });
      for (std::size_t i = 0; i < events.size(); ++i) {
        events[i].offset = static_cast<std::uint32_t>(i);
      }
      // THE HARD PER-TRACK GUARD. The bake path refuses to push past the cap, but the Note/Tie expansion is
      // appended after it; this trims a pathological track to exactly the model ceiling and keeps the End
      // event last, so `kMaxEventsPerTrack` is a real guarantee rather than an intention.
      if (static_cast<int>(events.size()) > kItMaxBakedEventsPerTrack) {
        events.resize(static_cast<std::size_t>(kItMaxBakedEventsPerTrack));
        events.back() = makeControl(endTick, 0xA0, Category::End, "End", {});
        ++sim.cappedTracks;
        stats.tracksTruncated = sim.cappedTracks;
        stats.capsBound = true;
        if (!sim.truncated) {
          sim.truncated = true;
          diagnostics.push_back("baked automation: a track was trimmed to the " +
                                std::to_string(kItMaxBakedEventsPerTrack) +
                                "-event model ceiling (the notes still import)");
        }
      }
      Track& track = sequence.tracks[static_cast<std::size_t>(trackIndex)];
      track.offset = 0;
      track.events = std::move(events);
      track.endTick = endTick;
      track.reachedEnd = true;
      track.voiceKind = sim.drumEvidence[static_cast<std::size_t>(channel)] ? VoiceKind::Percussion
                                                                           : VoiceKind::Melodic;
      // Velocity is keyed by the note event's byte offset; the note events are the Category::Note entries in
      // tick order and `velocities` is parallel to the records (also tick order).
      std::size_t velocityIndex = 0;
      for (const Event& event : track.events) {
        if (event.category != Category::Note) continue;
        if (velocityIndex >= velocities.size()) break;
        out.velocities.set(static_cast<std::uint8_t>(trackIndex), event.offset,
                           clampInt(velocities[velocityIndex], edit::NoteVelocities::kMin,
                                    edit::NoteVelocities::kMax));
        ++velocityIndex;
      }
      if (loop && hasBody) {
        track.loops = true;
        for (const Event& event : track.events) {
          if (event.opcode == 0xC8) track.loopPoint = event.offset;
          if (event.opcode == 0xCA) track.loopEnd = event.offset;
        }
      }
      stats.emittedEvents += static_cast<int>(track.events.size());
      sequence.trackBits |= (1ull << static_cast<unsigned>(trackIndex));
    }
  }
  if (loop && !anyLoopPair) {
    diagnostics.push_back("the module's song loop has no track with music inside its body; the song is "
                          "emitted as a one-shot");
  }

  sequence.noteCount = static_cast<std::size_t>(stats.notes);
  sequence.reverbType = 0;
  out.songName = module.header.songName;
  out.versionText = itVersionText(module);

  // Length in seconds, integrated through the tempo lane (for the report only).
  {
    std::vector<std::pair<int, int>> tempoPoints;
    tempoPoints.emplace_back(0, clampInt(module.header.initialTempo, 1, 255));
    for (const auto& change : walk.tempoChanges) {
      if (change.first <= 0) tempoPoints.back().second = change.second;
      else if (change.second != tempoPoints.back().second) tempoPoints.push_back(change);
    }
    double seconds = 0.0;
    for (std::size_t i = 0; i < tempoPoints.size(); ++i) {
      const int from = tempoPoints[i].first;
      const int to = i + 1 < tempoPoints.size() ? tempoPoints[i + 1].first : walk.songEndTick;
      if (to <= from) continue;
      const double bpm = static_cast<double>(std::max(1, tempoPoints[i].second));
      seconds += static_cast<double>(to - from) * 60.0 / (bpm * static_cast<double>(kItModelPpqn));
    }
    stats.sequenceSeconds = seconds;
  }

  // ---- 5. the report -----------------------------------------------------------------------------------
  diagnostics.insert(diagnostics.begin(),
                     "source: " + out.versionText + " — " + std::to_string(module.orders.size()) + " order(s), " +
                         std::to_string(module.patterns.size()) + " pattern(s), " +
                         std::to_string(module.instruments.size()) + " instrument(s), " +
                         std::to_string(module.samples.size()) + " sample(s)" +
                         (module.header.useInstruments ? "" : " (SAMPLE MODE: the instrument column is a "
                                                              "sample number)"));
  diagnostics.push_back("timeline: " + std::to_string(stats.timelineTicks) + " IT/model ticks (" +
                        std::to_string(stats.sequenceSeconds) + " s), " +
                        std::to_string(stats.rowsWalked) + " row(s) walked, " +
                        std::to_string(stats.patternLoops) + " pattern-loop repeat(s), " +
                        std::to_string(stats.loops) + " song loop(s), " +
                        std::to_string(stats.tempoEvents) + " tempo event(s), " +
                        std::to_string(stats.speedChanges) + " speed change(s)");
  if (loop) {
    diagnostics.push_back("loop: infinite song loop at ticks " + std::to_string(walk.loopStartTick) + ".." +
                          std::to_string(walk.loopEndTick) +
                          " emitted as the canonical 0xC8 LoopStart + 0xCA LoopAgain pair on every track with "
                          "music inside the body (the Player loops it)");
  }
  diagnostics.push_back("tracks: " + std::to_string(stats.keptTracks) + " kept, " +
                        std::to_string(stats.droppedTracks) + " dropped (no notes), " +
                        std::to_string(stats.channelsDroppedByMute) + " disabled by the module; " +
                        std::to_string(walk.maxPatternChannels) + " channel(s) addressed by the patterns, " +
                        std::to_string(stats.sourceChannels) + " with simulatable data");
  if (stats.keptTracks == 0) {
    // A ZERO-TRACK IMPORT MUST SAY WHY (the corpus has a handful, and silence would read as a bug). These are
    // the whole set of legitimate reasons; every one is named, and the corpus test asserts the reason exists.
    std::string reason;
    if (module.samples.empty()) {
      reason = "the module declares no samples, so nothing can sound";
    } else if (walk.rowsWalked == 0) {
      reason = "the timeline walk visited no pattern row (the order list has no usable entry; see the orders "
               "diagnostic)";
    } else if (stats.sourceCells == 0) {
      reason = "no pattern cell carries data (an empty/sample-only module)";
    } else if (stats.channelsDroppedByMute > 0 && stats.sourceChannels == 0) {
      reason = "every channel that carries pattern data is disabled (muted) by the module";
    } else if (stats.droppedEvents > 0) {
      reason = "no note cell resolved to a sample the module maps (the note cells are named above)";
    } else {
      reason = "no pattern cell carries a playable note (an empty/sample-only module)";
    }
    diagnostics.push_back("tracks: NO track was produced — " + reason +
                          "; the bank and the sample/instrument lists are still returned");
  }
  diagnostics.push_back("notes: " + std::to_string(stats.notes) + " note event(s) + " +
                        std::to_string(stats.ties) + " tie(s), " + std::to_string(stats.programSwitches) +
                        " 0xA1 program change(s), " + std::to_string(stats.volumeEvents) +
                        " baked 0xA3 level event(s), " + std::to_string(stats.panEvents) +
                        " baked 0xAA pan event(s), " + std::to_string(stats.tuningEvents) +
                        " 0xD8 tuning + " + std::to_string(stats.pitchSlideEvents) + " 0xA4 slide event(s)");
  if (stats.slurNotes > 0 || stats.slurFallbacks > 0) {
    diagnostics.push_back("slurs: " + std::to_string(stats.slurNotes) +
                          " GFF note(s) emitted as the canonical 0xCC SlurOn / 0xCD SlurOff pair (the GFF = "
                          "full-speed G convention in the FF remixes); " +
                          std::to_string(stats.slurFallbacks) +
                          " GFF cell(s) with no sounding note fell back to a normal note");
  }
  diagnostics.push_back("envelopes: " + std::to_string(stats.volumeEnvelopeNotes) +
                        " note(s) with a baked volume envelope, " + std::to_string(stats.panEnvelopeNotes) +
                        " with panning, " + std::to_string(stats.pitchEnvelopeNotes) + " with pitch; " +
                        std::to_string(stats.fadeOutNotes) + " note fade(s) baked; " +
                        std::to_string(stats.adsrResets) + " transparent-ADSR re-statement(s)");
  {
    int lfoArmedTotal = 0;
    int lfoBakedTotal = 0;
    for (const ItLfoStat& lfo : stats.lfos) {
      lfoArmedTotal += lfo.armed;
      lfoBakedTotal += lfo.baked;
    }
    std::string line = "LFOs: ";
    for (int i = 0; i < static_cast<int>(kLfoNames.size()); ++i) {
      if (i > 0) line += ", ";
      const ItLfoStat& lfo = stats.lfos[static_cast<std::size_t>(i)];
      line += std::string(kLfoNames[static_cast<std::size_t>(i)]) + " " +
              std::to_string(lfo.sites) + " site(s) " +
              std::to_string(lfo.armed) + " armed / " + std::to_string(lfo.baked) + " baked";
    }
    // THE USER'S 2026-10-24 RULING (docs/140 §4): H/U vibrado, R tremolo and Y panbrello are the MODEL'S OWN
    // effects (0xB4/0xB8/0xBC families) so they get their own rack tabs and are editable; only the sample
    // autovibrato (which the corpus does not use) is still baked. The rate and peak depth are matched against
    // the driver's measured laws; the shape/phase are approximations and docs/140 §4 says which.
    line += "; " + std::to_string(lfoArmedTotal) + " site(s) armed as 0xB4/0xB8/0xBC, " +
            std::to_string(lfoBakedTotal) + " baked (docs/140 §4)";
    if (lfoArmedTotal > 0 && lfoBakedTotal > 0) {
      line += "; the baked ones are the sample autovibrato";
    }
    diagnostics.push_back(std::move(line));
  }
  // The effect census: every class that appeared, with its disposition and, for a dropped class, the reason.
  for (int letter = 1; letter <= 26; ++letter) {
    const ItEffectStat& stat = stats.effects[static_cast<std::size_t>(letter - 1)];
    if (stat.seen == 0) continue;
    std::string line = std::string("effect ") + kEffectNames[static_cast<std::size_t>(letter - 1)] + ": " +
                       std::to_string(stat.seen) + " site(s)";
    if (stat.carried > 0) line += ", " + std::to_string(stat.carried) + " carried";
    if (stat.approximated > 0) line += ", " + std::to_string(stat.approximated) + " approximated";
    if (stat.dropped > 0) line += ", " + std::to_string(stat.dropped) + " dropped";
    diagnostics.push_back(std::move(line));
  }
  for (int sub = 0; sub < 16; ++sub) {
    const ItEffectStat& stat = stats.subcommands[static_cast<std::size_t>(sub)];
    if (stat.seen == 0) continue;
    std::string line = std::string("subcommand ") +
                       kSubcommandNames[static_cast<std::size_t>(sub)] + ": " + std::to_string(stat.seen) +
                       " site(s)";
    if (stat.carried > 0) line += ", " + std::to_string(stat.carried) + " carried";
    if (stat.approximated > 0) line += ", " + std::to_string(stat.approximated) + " approximated";
    if (stat.dropped > 0) line += ", " + std::to_string(stat.dropped) + " dropped";
    diagnostics.push_back(std::move(line));
  }
  if (stats.filterZCommands > 0) {
    diagnostics.push_back(
        "filter: " + std::to_string(stats.filterZCommands) + " Z site(s) resolved through " +
        (module.midiMacros.embedded ? "the module's embedded MIDI macro configuration"
                                    : "IT's default macro configuration (SF0 = cutoff, Z80-Z8F = resonance)") +
        "; " + std::to_string(stats.filterCutoffEvents) + " cutoff / " +
        std::to_string(stats.filterResonanceEvents) + " resonance model event(s), " +
        std::to_string(stats.filterResets) + " reset(s), " + std::to_string(stats.filterNonFilterZ) +
        " Z site(s) with no filter message, " + std::to_string(stats.filterMacroUnresolved) +
        " unresolved macro(s); the Cutoff and Resonance racks show them");
  }
  if (stats.instrumentEnvelopes > 0 || stats.filterInstrumentDefaults > 0) {
    diagnostics.push_back(
        "instrument filter: " + std::to_string(stats.filterInstrumentDefaults) +
        " instrument(s) set an initial cutoff/resonance (IFC/IFR), " +
        std::to_string(stats.filterEnvelopeInstruments) +
        " use a filter envelope; " + std::to_string(stats.instrumentEnvelopes) +
        " instrument(s) carry their 25-point volume/pan/pitch envelopes in the Instruments tab");
  }
  for (std::size_t i = 0; i < stats.volumeColumn.size(); ++i) {
    const ItEffectStat& stat = stats.volumeColumn[i];
    if (stat.seen == 0) continue;
    diagnostics.push_back("volume column " + std::string(kVolumeColumnNames[i]) + ": " +
                          std::to_string(stat.seen) + " site(s), " + std::to_string(stat.carried) +
                          " carried, " + std::to_string(stat.approximated) + " approximated, " +
                          std::to_string(stat.dropped) + " dropped");
  }
  if (stats.droppedEvents > 0) {
    diagnostics.push_back("dropped: " + std::to_string(stats.droppedEvents) +
                          " cell/event site(s) produced nothing; the named classes above say which and why "
                          "(docs/140 §5)");
  }
  diagnostics.push_back("reverb: Impulse Tracker has NO reverb unit (the user's item 8); the sequence is dry "
                        "(reverbType 0, no 0xC2 send, no SNES echo)");
  if (module.header.oldEffects) {
    diagnostics.push_back("flags: Old Effects is ON (vibrato depth doubled and phase inverted, per ITTECH.TXT "
                          "flags bit 4 / InitCommandH)");
  }
  if (!module.header.linearSlides) {
    diagnostics.push_back("flags: Amiga (period) slides are in force; pitch slides are converted to semitones "
                          "per tick from the period arithmetic (approximated to the model's 0xA4/0xD8 grid)");
  }
  if (stats.patternDelays > 0) {
    diagnostics.push_back("approximation: " + std::to_string(stats.patternDelays) +
                          " pattern delay site(s) extend the row's tick span; note columns are applied once "
                          "(IT's SEx re-init of the effect columns is not repeated)");
  }
  if (stats.retriggersBaked > 0) {
    diagnostics.push_back("approximation: " + std::to_string(stats.retriggersBaked) +
                          " Qxy retrigger(s) are baked as repeated note events with the volume modifier");
  }
  if (sim.noteShortfalls > 0) {
    diagnostics.push_back("approximation: " + std::to_string(sim.noteShortfalls) +
                          " note span(s) had no exact delta-time ladder value and were rounded");
  }
  if (stats.nnaContinuedNotes > 0) {
    diagnostics.push_back("NNA continue: " + std::to_string(stats.nnaContinuedNotes) +
                          " one-shot note(s) are left to ring instead of being cut by the next note "
                          "(NNA 1); the model is one note per track, so a looped sample under NNA 1 is "
                          "still cut");
  }
  if (stats.invalidNotes > 0) {
    diagnostics.push_back("ignored: " + std::to_string(stats.invalidNotes) +
                          " note byte(s) outside IT's 0..119 range (120..127 occur in converted modules)");
  }
  if (out.hasBank) diagnostics.push_back("bank: " + out.bankLabel);
  if (!out.hasBank && options.buildBank) {
    diagnostics.push_back("bank: no articulation was produced; the sequence plays the Player's default bank");
  }

  // ---- 6. the result -----------------------------------------------------------------------------------
  if (options.buildBank) {
    out.bank = std::move(bankBuild.bank);
    out.instrumentModel = std::move(bankBuild.instrumentModel);
  }
  if (!out.ok()) out.error = "";
  return Result<ItImport>{std::move(out), Error{}};
}

}  // namespace akseq::codec::it
