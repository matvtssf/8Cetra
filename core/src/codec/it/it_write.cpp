// Akao Sequencer — Impulse Tracker (.it) OUTPUT writer: the canonical model back to a module.
//
// This file is the implementation of `it_write.h`. Two halves live here, and the split is the same one the
// header describes:
//
//   * `moduleFromSong` — the semantic half. It walks the expanded timeline (the music the Player actually
//     renders, counted loops unrolled), derives the tempo map from the model's 0xE8 period events, chooses
//     the IT speed that fits the song inside 240 patterns, decodes every bank articulation's PSX ADPCM run
//     to PCM, rebuilds the instrument keyboard maps, and places note/volume/pan/effect cells on rows.
//   * `writeItFile` — the container half. A pure serialiser for a `Module`: file header, offset tables,
//     packed S3M-style pattern cells, 554-byte IMPI instrument headers, 80-byte IMPS sample headers and the
//     sample data. It sanitises everything the format bounds.
//
// SOURCES OF TRUTH
//
//   * ITTECH.TXT (Jeffrey Lim, IT 2.14p5): every offset, the pattern cell packing, the sample/instrument
//     header layouts, the volume column, the effect letters. Quoted where a field's meaning is subtle.
//   * OpenMPT `soundlib/ITTools.h`: the same layouts as C++ structs with explicit widths — used to confirm
//     the field ORDER of fields ITTECH.TXT lays out as a hex diagram (notably that the modern instrument's
//     four trailing bytes are padding, and that the sample header is 80 bytes with `filename[13]`).
//   * `I:\music work\spc\it2amk\pyIT.py`: read for the ORDER the sections are written in and for a second
//     opinion on the header defaults. Nothing is copied.
//   * The project's own readers: `play::buildExpandedTimeline`, `edit::loopRegions`, `edit::bpmForPeriod`,
//     `chip::spu::decodeBlock`, `AkaoBank::pitchFor`'s law. Re-using them is the point — a second expansion
//     or a second tempo conversion is exactly how two halves of this app stop agreeing.
//
// Every judgement call the mapping makes (a rescaled LFO, a dropped ADSR command, a clamped count) is
// counted and named in `ExportReport::diagnostics`; nothing is silent.

#include "akseq/codec/it/it_write.h"

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_adsr.h"
#include "akseq/codec/it/it_bank.h"  // the ONE IT-note <-> model-key law (`itNoteForModelKey`)
#include "akseq/codec/it/it_lfo_map.h"  // the ONE IT <-> AKAO LFO mapping (shared with the importer)
#include "akseq/edit/loop_regions.h"
#include "akseq/edit/song_edit.h"
#include "akseq/hub/articulation_envelope.h"  // envelopeLaneInForce: the hub lane a program sits under
#include "akseq/hub/envelope_matrix.h"        // psxAdsrFromHubEnvelope: a lane -> the eight ADSR fields
#include "akseq/play/lfo_forms.h"
#include "akseq/play/player.h"
#include "akseq/play/resonant_filter.h"  // itCutoffHzForValue: the ONE IT cutoff curve (the writer's inverse)
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::it {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;

// =============================================================================
// SMALL UTILITIES
// =============================================================================

constexpr int kChannelsPerPattern = kMaxChannels;

// play::kPitchRegisterRate: the SPU's own 44100 Hz clock, the rate at which register 0x1000 means one source
// sample per output sample (chip/spu_pitch.h). C5Speed is stated in this reference's samples per second.
constexpr double kC5ReferenceRate = 44100.0;

constexpr int clampInt(int value, int low, int high) noexcept {
  return value < low ? low : (value > high ? high : value);
}

constexpr std::uint32_t clampU32(std::uint32_t value, std::uint32_t low,
                                 std::uint32_t high) noexcept {
  return value < low ? low : (value > high ? high : value);
}

constexpr std::int64_t clamp64(std::int64_t value, std::int64_t low, std::int64_t high) noexcept {
  return value < low ? low : (value > high ? high : value);
}

void tally(std::map<std::string, int>& counts, const std::string& key) { ++counts[key]; }

// ITTECH.TXT's effect byte: 1 = 'A' .. 26 = 'Z'. A cell with no effect column is kNone, never 0.
constexpr std::uint8_t effectByte(char letter) noexcept {
  return static_cast<std::uint8_t>(letter - 'A' + 1);
}

constexpr std::uint8_t kEffectJump = effectByte('B');
constexpr std::uint8_t kEffectBreak = effectByte('C');
constexpr std::uint8_t kEffectVolumeSlide = effectByte('D');
constexpr std::uint8_t kEffectGlide = effectByte('G');
constexpr std::uint8_t kEffectVibrato = effectByte('H');
constexpr std::uint8_t kEffectArpeggio = effectByte('J');
// THE USER'S 2026-11-07 ASK: the vibrato rides Uxy — fine vibrato, whose depth nibble is four times
// finer than H's ("better fine tuning for the vibrato depth ramp"). H stays for deep vibrato U cannot
// carry (see placeLfoCell's fallback); the importer reads both, sharing one depth memory.
constexpr std::uint8_t kEffectFineVibrato = effectByte('U');
// TREMOLO IS 'R', NOT 'I': ITTECH.TXT's effect table gives Ixx to Tremor (an on/off gate retrigger) and
// Rxx to Tremolo. The writer used to arm the AKAO tremolo with Ixy — a gate pattern, not an amplitude
// LFO — so every tremolo the model carried exported as a rhythmic stutter (the user's 2026-11-06 item 5).
// Ixx stays unused: the user (30 years of IT) never found a use for Tremor, and no AKAO driver measured so
// far has a gate-tremolo to map onto it — if one ever appears, Ixy is its deliberate export target.
constexpr std::uint8_t kEffectTremolo = effectByte('R');
constexpr std::uint8_t kEffectSpecial = effectByte('S');  // S3x/S4x/S5x waveforms, SCx cut, SDx delay
constexpr std::uint8_t kEffectRetrigger = effectByte('Q');  // Qxy: retrigger the note every y ticks
constexpr std::uint8_t kEffectTempo = effectByte('T');
constexpr std::uint8_t kEffectChannelVolume = effectByte('M');  // Mxx: set CHANNEL volume (persistent)
constexpr std::uint8_t kEffectPan = effectByte('X');
constexpr std::uint8_t kEffectPanbrello = effectByte('Y');

// The S-command sub-codes the writer emits (ITTECH.TXT "Sxx"); the importer's kSub* constants are the
// same numbers, so a written module re-imports to the events that produced it.
constexpr std::uint8_t kSpecialVibratoWave = 3;    // S3x: vibrato waveform
constexpr std::uint8_t kSpecialTremoloWave = 4;    // S4x: tremolo waveform
constexpr std::uint8_t kSpecialPanbrelloWave = 5;  // S5x: panbrello waveform
constexpr std::uint8_t kSpecialNoteCut = 12;       // SCx: cut the note x ticks after the row
constexpr std::uint8_t kSpecialNoteDelay = 13;     // SDx: delay the note x ticks after the row
// The volume column's tone portamento at IT's fastest slide (byte 202 = table slot 9; ITTECH.TXT's
// "Portamento to" rows 193..202 with SlideTable's 255). This is the user's "volume column G9": the
// second column a slur glide can live in when the effect column is taken.
constexpr std::int16_t kVolumeColumnPortaFast = 202;

std::string hexByte(unsigned value) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string text = "0x";
  text.push_back(kHex[(value >> 4) & 0x0F]);
  text.push_back(kHex[value & 0x0F]);
  return text;
}

// A deterministic label for a class of dropped events, so the report is stable across runs.
std::string eventClassName(const Event& event) {
  const std::string mnemonic = event.mnemonic != nullptr ? event.mnemonic : "?";
  return mnemonic + " (" + hexByte(event.opcode) + ")";
}

// =============================================================================
// THE BANK ADSR AS AN IT VOLUME ENVELOPE
// =============================================================================
//
// An IT note-off (`===`) does nothing by itself: the note keeps sounding until the sample ends, the NNA
// cuts it, or the instrument's volume envelope releases it. This writer used to emit instruments with no
// envelope and a zero fadeout, so every `===` was inert and staccato parts rang until the next note — the
// defect this section fixes. The Player renders every voice through the articulation's SPU ADSR
// (chip/spu_adsr.h), so the honest IT equivalent is an instrument volume envelope whose nodes follow that
// ADSR: attack, decay, a sustain loop the note-off leaves, and the release as the tail.
//
// The segment DURATIONS are measured by simulating the Player's own envelope generator
// (chip::spu::Envelope) rather than by re-deriving the rate equations — re-deriving them here is exactly
// how two halves of this app stop agreeing. The node SHAPES are approximations: the SPU's decay and
// release are exponential and its sustain can ramp, while an IT envelope interpolates linearly between
// nodes, so each segment is one linear ramp over the simulated duration (the duration is the musically
// load-bearing part; the curve differs but starts and ends at the same level at the same time).

struct AdsrShape {
  double attackSeconds = 0.0;
  double decaySeconds = 0.0;
  double settleSeconds = 0.0;  // sustain time from its start until the level settles or dies
  double releaseSeconds = 0.0;
  int decayTargetRaw = 0;  // the level decay heads for, chip::spu::sustainLevelOf()
  int holdLevelRaw = 0;    // the level the sustain settles at while the key is down (0 when it dies)
  bool selfTerminating = false;  // the sustain reaches zero while held (piano-like)
  bool attackOrDecayIncomplete = false;  // a segment hit the simulation cap: a frozen/silent instrument
};

// Walk the real envelope state machine in 44.1 kHz steps until each phase completes. The 30-second cap
// only matters for the all-bits-set rates (U-4 in spu_adsr.h: a segment that never ticks) — a segment the
// Player would freeze is reported rather than written as an infinite envelope.
AdsrShape simulateAdsr(const chip::spu::EnvelopeRegister& reg) {
  using chip::spu::Envelope;
  using chip::spu::Phase;
  AdsrShape shape;
  shape.decayTargetRaw = chip::spu::sustainLevelOf(reg.sustainLevel);
  Envelope env;
  env.configure(reg);
  env.keyOn();
  constexpr std::int64_t kCapSamples = 44100 * 30;
  std::int64_t t = 0;
  const auto runPhase = [&](Phase phase) {
    const std::int64_t start = t;
    while (env.phase == phase && t < kCapSamples) {
      env.tick();
      ++t;
    }
    return static_cast<double>(t - start) / 44100.0;
  };
  shape.attackSeconds = runPhase(Phase::Attack);
  shape.decaySeconds = runPhase(Phase::Decay);
  if (env.phase == Phase::Attack || env.phase == Phase::Decay) {
    shape.attackOrDecayIncomplete = true;
  }
  if (env.phase == Phase::Sustain) {
    // The SPU sustain never holds a fixed level — its step is never zero — so "sustain" means a level
    // that settles (the ramp saturates at the ceiling) or one that runs to the floor. The settled level,
    // not the decay target, is where a note-off's release actually starts.
    const std::int64_t start = t;
    int level = env.currentLevel();
    std::int64_t lastChange = t;
    while (t < kCapSamples) {
      env.tick();
      ++t;
      const int current = env.currentLevel();
      if (current != level) {
        level = current;
        lastChange = t;
      }
      if (level <= 0) {
        shape.selfTerminating = true;
        break;
      }
      if (t - lastChange > 4410) break;  // unchanged for 0.1 s: settled
    }
    // The settle time is the last actual level change, not the detection window that followed it.
    const std::int64_t settled = (level > 0 && t < kCapSamples) ? lastChange : t;
    shape.settleSeconds = static_cast<double>(settled - start) / 44100.0;
    shape.holdLevelRaw = level;
  }
  env.keyOff();
  shape.releaseSeconds = runPhase(Phase::Release);
  return shape;
}

// IT envelope node ticks are the song's own player ticks: one IT tick lasts 2.5/tempo seconds (the same
// law the timing half states at `Timing`), so a segment of `seconds` lands on tick seconds*tempo/2.5.
// Tempo changes mid-song (Txx cells) stretch and squeeze the envelope while it plays — a fixed envelope
// cannot follow them, and the header tempo is the best single answer.
constexpr double kEnvelopeTickSeconds = 2.5;
constexpr int kMaxEnvelopeTick = 9999;  // writeEnvelope's own node-tick clamp

int envelopeTickFor(double seconds, int itTempo) {
  const double tempo = itTempo > 0 ? static_cast<double>(itTempo) : 120.0;
  const int tick = static_cast<int>(std::lround(seconds * tempo / kEnvelopeTickSeconds));
  return clampInt(tick, 0, kMaxEnvelopeTick);
}

// =============================================================================
// THE BYTE WRITER
// =============================================================================

// Little-endian, append-only. The final layout pre-computes every offset, so no patching is needed; a
// caller that builds a header first can still rewrite a field through `patchU32`.
struct ByteWriter {
  std::vector<std::uint8_t> bytes;

  void u8(std::uint32_t value) { bytes.push_back(static_cast<std::uint8_t>(value & 0xFF)); }
  void u16(std::uint32_t value) {
    u8(value & 0xFF);
    u8((value >> 8) & 0xFF);
  }
  void u32(std::uint32_t value) {
    u8(value & 0xFF);
    u8((value >> 8) & 0xFF);
    u8((value >> 16) & 0xFF);
    u8((value >> 24) & 0xFF);
  }
  void zero(std::size_t count) { bytes.insert(bytes.end(), count, std::uint8_t{0}); }
  void append(const std::vector<std::uint8_t>& other) {
    bytes.insert(bytes.end(), other.begin(), other.end());
  }
  void append(const std::uint8_t* data, std::size_t count) {
    bytes.insert(bytes.end(), data, data + count);
  }
  void patchU32(std::size_t at, std::uint32_t value) {
    if (at + 4 > bytes.size()) return;
    bytes[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
    bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    bytes[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    bytes[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  }
  [[nodiscard]] std::size_t size() const noexcept { return bytes.size(); }
};

// A fixed-width IT name field. ITTECH.TXT: "max N characters, includes NULL" — so the field is `width`
// bytes and at most width-1 characters are stored, NUL padded. Bytes above 0x7F are kept (a name is a byte
// string by the format's definition); a caller's UTF-8 label therefore reaches the file as UTF-8, which is
// what every modern tracker writes too.
void writeNameField(ByteWriter& out, const std::string& text, std::size_t width) {
  const std::size_t characters = width > 0 ? width - 1 : 0;
  for (std::size_t i = 0; i < width; ++i) {
    out.u8(i < characters && i < text.size() ? static_cast<std::uint8_t>(text[i]) : 0);
  }
}

// =============================================================================
// DECODING A BANK ARTICULATION'S PSX ADPCM RUN
// =============================================================================
//
// An articulation record names a start and a loop SPU address and NOTHING about its end: the end is the
// first block whose flags carry the end bit (which is also what the hardware plays). Two bounds make that
// total — the next articulation start in the same collection, and the end of the collection's sample
// section — so a malformed or unbounded run can never read past the bank.
//
// This is the same rule `sf2_export.cpp` uses for the SoundFont export; it is stated again here because the
// two produce different containers and the rule is short. The loop is the final block's Loop-Repeat flag:
// bit 0 = end, bit 1 = repeat (`chip/spu_adpcm.h`), so a final block with end set and repeat clear is an
// End+Mute one-shot and gets no IT loop.
struct DecodedRun {
  std::vector<std::int16_t> pcm;
  std::uint32_t loopBegin = 0;
  std::uint32_t loopEnd = 0;
  bool looped = false;
  bool clipped = false;  // hit the writer's per-sample sample-count ceiling
};

constexpr std::size_t kMaxDecodedSamples = 4u * 1024u * 1024u;  // 8 MB of 16-bit PCM per sample

DecodedRun decodeArticulationRun(const play::AkaoBank& bank, std::size_t index) {
  DecodedRun run;
  if (index >= bank.articulations.size()) return run;
  const play::AkaoArticulation& articulation = bank.articulations[index];
  // THE BANK'S OWN FRAMES WIN. `AkaoBank::sourcePcm` is the source-domain PCM a native row carries (docs/227); when a
  // bake publishes it, the IT module gets the wave's real frames instead of a decode of a re-quantisation of them.
  if (index < bank.sourcePcm.size() && !bank.sourcePcm[index].pcm.empty()) {
    const play::AkaoBank::SourcePcm& source = bank.sourcePcm[index];
    run.pcm = source.pcm;
    run.looped = source.looped;
    const std::size_t frames = run.pcm.size();
    if (source.looped) {
      run.loopBegin = static_cast<std::uint32_t>(
          std::min<std::size_t>(source.loopStart, frames > 0 ? frames - 1 : 0));
      const std::size_t end = source.loopEnd == 0 ? frames : std::min<std::size_t>(source.loopEnd, frames);
      run.loopEnd = static_cast<std::uint32_t>(std::max<std::size_t>(end, run.loopBegin + 1));
    }
    return run;
  }

  const play::AkaoSampleCollection* collection = bank.collectionForArticulation(index);
  const std::uint8_t* data = collection != nullptr ? collection->samples.data() : bank.samples.data();
  const std::size_t sectionSize = collection != nullptr ? collection->samples.size() : bank.samples.size();
  const std::uint32_t sectionStart = collection != nullptr ? collection->spuDest : bank.spuDest;
  if (data == nullptr || sectionSize == 0 || articulation.spuStart < sectionStart) return run;
  const std::size_t start = static_cast<std::size_t>(articulation.spuStart - sectionStart);
  if (start >= sectionSize) return run;

  std::size_t end = sectionSize;
  const std::vector<play::AkaoArticulation>& siblings =
      collection != nullptr ? collection->articulations : bank.articulations;
  for (const play::AkaoArticulation& other : siblings) {
    if (other.spuStart <= articulation.spuStart || other.spuStart < sectionStart) continue;
    const std::size_t candidate = static_cast<std::size_t>(other.spuStart - sectionStart);
    if (candidate < end) end = candidate;
  }

  chip::spu::History history;
  std::int32_t loopEndSample = -1;
  bool loopRepeat = false;
  for (std::size_t pos = start; pos + chip::spu::kBlockBytes <= end; pos += chip::spu::kBlockBytes) {
    if (run.pcm.size() >= kMaxDecodedSamples) {
      run.clipped = true;
      break;
    }
    chip::spu::Block block;
    chip::spu::decodeBlock(data + pos, block, history);
    run.pcm.insert(run.pcm.end(), block.samples.begin(), block.samples.end());
    if (block.loopEnd) {
      loopEndSample = static_cast<std::int32_t>(run.pcm.size());
      loopRepeat = block.loopRepeat;
      break;
    }
  }

  if (loopEndSample > 0 && loopRepeat) {
    // A PSX repeat address is a 16-byte block address and each block is 28 samples (chip/spu_adpcm.h).
    const std::uint32_t loopBytes =
        articulation.spuLoop >= articulation.spuStart ? articulation.spuLoop - articulation.spuStart : 0;
    const std::uint32_t loopFrame =
        static_cast<std::uint32_t>(loopBytes / chip::spu::kBlockBytes * chip::spu::kSamplesPerBlock);
    if (loopFrame < static_cast<std::uint32_t>(loopEndSample)) {
      run.loopBegin = loopFrame;
      run.loopEnd = static_cast<std::uint32_t>(loopEndSample);
      run.looped = true;
    }
  }
  return run;
}

// =============================================================================
// THE TIMING MAP
// =============================================================================
//
// One IT tick lasts 2.5/IT_tempo seconds; the model's tick at ppqn P and tempo B lasts 60/(P*B). Making one
// IT tick `tickScale` model ticks therefore fixes IT_tempo = P*B/(24*tickScale) — see it_write.h's header
// comment for the derivation and the round-trip consequences.
struct Timing {
  int ppqn = 48;
  int tickScale = 1;
  int speed = 1;
  int rowTicks = 1;
  int rowsPerPattern = kDefaultRows;
  int totalRows = 1;
  std::int32_t lastTick = 0;

  [[nodiscard]] int rowFor(std::int32_t tick) const noexcept {
    if (tick <= 0) return 0;
    const std::int64_t ticks = rowTicks;
    return static_cast<int>((static_cast<std::int64_t>(tick) + ticks / 2) / ticks);
  }
  // The FLOOR row and the in-row remainder, for the note delay / note cut commands: a note at tick t
  // lives on row t/rowTicks and reaches its exact tick with SDx where x = (t mod rowTicks) * tickScale
  // (IT ticks — SDx's operand is IT ticks, and one model tick is tickScale of them).
  [[nodiscard]] int rowFloorFor(std::int32_t tick) const noexcept {
    return tick <= 0 ? 0 : static_cast<int>(static_cast<std::int64_t>(tick) / rowTicks);
  }
  [[nodiscard]] int remFor(std::int32_t tick) const noexcept {
    return tick <= 0 ? 0 : static_cast<int>(static_cast<std::int64_t>(tick) % rowTicks);
  }
  // The sub-row distance in IT ticks (the SDx/SCx operand), 0 when the tick is on the row.
  // One IT tick lasts `tickScale` model ticks, so a model-tick remainder converts to IT ticks by dividing
  // (`0 <= delay < speed`).
  [[nodiscard]] int subRowDelayFor(std::int32_t tick) const noexcept {
    const int scale = tickScale > 0 ? tickScale : 1;
    return remFor(tick) / scale;
  }
  [[nodiscard]] int errorFor(std::int32_t tick) const noexcept {
    if (tick < 0) return 0;
    const std::int64_t quantised = static_cast<std::int64_t>(rowFor(tick)) * rowTicks;
    return static_cast<int>(std::llabs(static_cast<std::int64_t>(tick) - quantised));
  }
  [[nodiscard]] static int rowsFor(std::int32_t tick, int rowTicksIn) noexcept {
    if (tick <= 0) return 1;
    const std::int64_t ticks = rowTicksIn > 0 ? rowTicksIn : 1;
    return static_cast<int>((static_cast<std::int64_t>(tick) + ticks / 2) / ticks) + 1;
  }
};

// =============================================================================
// THE TEMPO MAP (model 0xE8 period -> BPM -> IT tempo)
// =============================================================================

struct TempoPoint {
  std::int32_t tick = 0;
  double bpm = 120.0;
};

// The model's 0xE8 carries a 16-bit SPU PERIOD, not a BPM, and `edit::bpmForPeriod` is the tree's one
// conversion (the Player's tempo map uses the same law). Events are gathered from every track, in the
// Player's own order, so a song with several tracks setting the tempo lands on the same map the app plays.
std::vector<TempoPoint> collectTempoMap(const Sequence& sequence, int ppqn, double defaultBpm) {
  std::vector<TempoPoint> points;
  for (const codec::akao::Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode != 0xE8) continue;
      const std::uint16_t period = static_cast<std::uint16_t>(
          static_cast<std::uint16_t>(event.raw[0]) | (static_cast<std::uint16_t>(event.raw[1]) << 8));
      if (period == 0) continue;
      const double bpm = edit::bpmForPeriod(period, ppqn);
      // The Player's plausibility window (player.cpp): outside 20..400 the byte is not a tempo.
      if (!(bpm >= 20.0) || bpm > 400.0) continue;
      if (event.tick < 0) continue;
      points.push_back(TempoPoint{event.tick, bpm});
    }
  }
  std::stable_sort(points.begin(), points.end(),
                   [](const TempoPoint& a, const TempoPoint& b) { return a.tick < b.tick; });

  std::vector<TempoPoint> deduped;
  for (const TempoPoint& point : points) {
    if (!deduped.empty() && deduped.back().tick == point.tick) {
      deduped.back() = point;  // several tracks can set it on one tick; the last read wins, as in the Player
    } else {
      deduped.push_back(point);
    }
  }
  double opening = defaultBpm;
  for (const TempoPoint& point : deduped) {
    if (point.tick <= 0) opening = point.bpm;
  }
  std::vector<TempoPoint> map;
  map.push_back(TempoPoint{0, opening});
  for (const TempoPoint& point : deduped) {
    if (point.tick > 0) map.push_back(point);
  }
  return map;
}

// =============================================================================
// THE SONG -> MODULE BUILDER
// =============================================================================

// The report is built from plain counters and then rendered into deterministic sentences at the end, so the
// same song always produces the same diagnostic list.
struct BuildTally {
  std::int64_t notes = 0;
  std::int64_t noteOffs = 0;
  std::int64_t volumeCells = 0;
  std::int64_t panCells = 0;
  std::int64_t velocitiesFolded = 0;
  std::int64_t keysClamped = 0;
  std::int64_t rowCollisions = 0;
  std::int64_t droppedAfterEnd = 0;
  std::int64_t droppedByBudget = 0;
  std::int64_t notesWithoutInstrument = 0;
  std::int64_t cuts = 0;
  int effectColumnConflicts = 0;
  int tempoChanges = 0;
  int tempoClamped = 0;
  int tempoRounded = 0;
  int tempoPlacementFailures = 0;
  int samplesWithoutData = 0;
  int samplesClipped = 0;
  int samplesDroppedByCeiling = 0;
  int samplesUnused = 0;        // bank samples the song never plays (not written; user item 3)
  int noteDelays = 0;           // SDx cells: sub-row note onsets held at their exact tick
  int noteDelayConflicts = 0;   // SDx lost its column: the note quantises to the row start
  int delayedCuts = 0;          // SCx cells: sub-row note ends cut at their exact tick
  int volumeCellsSkippedOnNoteRows = 0;  // level cells that would have been read as velocity
  int retriggerRuns = 0;        // Qxy drum-roll runs written (the user's 2026-11-07 item)
  int retriggerCells = 0;       // Q0y cells written across those runs
  int retriggerColumnConflicts = 0;  // run heads whose effect column was taken
  int retriggerOverriddenEffects = 0;  // Q cells that displaced a command (the members were exempted)
  int panCellsFoldedToHeader = 0;      // constant-pan Xxx cells replaced by the channel's default pan
  int instrumentsDeduplicated = 0;     // byte-identical written instruments merged into their first copy
  int pitchBendRuns = 0;               // 0xA4 bends written as Exx/Fxx portamento runs
  int shortInstruments = 0;            // "short" instrument copies created (the user's envelope cut)
  int noAttackVariants = 0;            // pre-loop trimmed instrument/sample copies for 0xF2 NoAttack
  int heldFadeInstruments = 0;         // envelopes whose source fades to silence while the key is held
  int groupedEnvelopesDisagreed = 0;   // bank-grouped instruments whose regions carry different envelopes
  int hubEnvelopes = 0;                // instruments whose envelope came from the hub lane (transparent bank)
  int transparentBankEnvelopes = 0;    // instruments whose bank envelope is the bake's transparent pair
  int envelopeVariants = 0;           // instrument copies made for a track's own ADSR register
  int notesWithTrackEnvelope = 0;     // notes written through such a copy
  int envelopeVariantCapped = 0;      // register states that could not get a copy (the cap or the ceiling)
  int channelVolumeCells = 0;         // Mxx cells: a track's own level lane, the persistent spelling
  int channelVolumeSkipped = 0;       // level points whose row had no free effect column for Mxx
  int hubEnvelopeChanged = 0;         // programs a song plays through a different hub lane after its first use
  int shortVariantCapped = 0;         // fade-while-held notes that kept `===` because no length copy could be made
  int lfoBendEvents = 0;              // pitch-wheel points written for baked LFOs (density x cycles)
  int drumInstruments = 0;             // per-drum-key instruments created from kit records
  int bankKitInstruments = 0;          // ... and from the BANK's own `percussionIndex` rows (no 0xEC overlay)
  int bankKitNotes = 0;                // notes placed through a bank kit row (its own `percussionIndex`)
  int groupedKitNotes = 0;             // notes placed through a GROUPED kit's key map (the key is the piece)
  int drumNotes = 0;                   // notes placed through a kit record
  int shortInstrumentNotes = 0;        // notes ended by a short copy's envelope instead of a cut cell
  int glideOverriddenEffects = 0;      // G FF cells that displaced a command on a slur-target row
  int bendsOverriddenEffects = 0;      // Exx/Fxx cells that displaced a command on a bend row
  int cutsOverriddenEffects = 0;     // SCx cells that displaced a command (a lost cut rings forever)
  int instrumentsDroppedByCeiling = 0;
  int modelSampleUnresolved = 0;
  int keyboardRemaps = 0;       // a source instrument map's blank key filled to the program's sample
  int fallbackInstruments = 0;  // 1:1 instruments appended for maps that could not carry a program
  int slurRuns = 0;             // 0xCC..0xCD pairs seen
  int glideCells = 0;           // `G FF` target-note cells written for a slur run
  int glideApproximations = 0;  // a glide target that had to re-attack (program changed) or lost its column
  int glideVolumeDisplaced = 0; // glides that took the volume column from the row's level byte
  // THE TRACKER FILTER (docs/221): Zxx cells written for the model's 0xE1/0xE2 commands, and cells that
  // had to move to a later row because the effect column was already taken.
  int filterCells = 0;
  int filterCellsMoved = 0;
  int filterColumnConflicts = 0;
  // The key-tracked conversion (Conker): how many corners were RESOLVED from the source's semitone offset
  // (rather than copied as a byte), how many of those fell outside IT's 130.8 Hz..5.12 kHz band, and how
  // many residuals the layer dropped because the effect column was taken.
  int filterKeyTrackedCells = 0;
  int filterKeyTrackedClamped = 0;
  std::map<std::string, int> droppedControl;
};

// One LFO's sounding span on one note (the user's 2026-11-07 correction). The AKAO vibrato/tremolo delay
// is PER-NOTE — the Player restarts it at every key-on (measured: Tifa's Theme, delay 96, dead flat from
// each onset) — and an IT LFO command sounds only while the pattern (re)sets it. So the writer records
// one segment per note the LFO is armed for, starting at the note's onset PLUS the delay, and fills only
// those rows; the waveform rides an S3x/S4x/S5x command planted before the segment's first row.
struct LfoSegment {
  std::int32_t startTick = 0;  // the note's onset plus the arm's delay (per-note law)
  std::int32_t endTick = 0;    // the note's audible end, truncated by an off event inside the note
  int rate = 0;
  int shape = 0;
  int depth = 0;
};

// Per-track register state the model's AKAO commands mutate, exactly the registers the Player keeps.
struct TrackState {
  int volume = 127;      // 0xA3 Volume, 0..127 (channel volume -> Mxx)
  int expression = 127;  // 0xA8 Expression, 0..127 (note/mid-note level -> volume column vXX / Dxy)
  int activeNoteVelocity = 127;  // velocity of the currently sounding note (0..127)
  int lastWrittenVolume = 64;    // last IT volume-column level in force for the active note (0..64)
  int pan = 64;          // 0xAA Pan, 0..127 (64 = centre)
  // The Player's expression timeline (0xA8 sets + 0xA9 step cues, keyed by tick): what a note AT a tick
  // sounds. `expression` is only the walk's running end value; `expressionAt` answers the musical one.
  std::map<std::int32_t, int> expressionPoints;
  int program = 0;       // 0xA1 / 0xF2 / 0xF4 primary
  bool noAttack = false; // 0xF2 ProgramChangeNoAttack: start playback at sample loop point
  // THE TRACK'S OWN ENVELOPE REGISTER (0xAD..0xB2/0xB7/0xBB/0xBF patch it field by field). `adsrKnown` means the
  // sequence has stated at least one field, so `adsr` — not the bank row's envelope — is what a note sounds
  // through. `0xB3 AdsrDefault` clears it (the row's envelope is back in force).
  std::array<std::uint8_t, 8> adsr{};
  bool adsrKnown = false;
  bool vibratoArmed = false;
  int vibratoRate = 0;
  int vibratoShape = 0;
  int vibratoDepth = 0;
  int vibratoDelay = 0;  // 0xB4 raw[0]: the PER-NOTE delay (from each key-on)
  bool tremoloArmed = false;
  int tremoloRate = 0;
  int tremoloShape = 0;
  int tremoloDepth = 0;
  int tremoloDelay = 0;  // 0xB8 raw[0], same per-note law as the vibrato
  bool panLfoArmed = false;
  int panRate = 0;
  int panShape = 0;
  int panDepth = 0;
  std::vector<LfoSegment> vibratoSegments;
  std::vector<LfoSegment> tremoloSegments;
  std::vector<LfoSegment> panSegments;  // 0xBC has no delay operand: segments start at the onset
  struct ArpeggioSegment {
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
    std::uint8_t param = 0;
  };
  std::uint8_t arpeggioParam = 0;
  std::int32_t arpeggioStartTick = -1;
  std::vector<ArpeggioSegment> arpeggioSegments;
  int vibratoWrittenWave = -1;  // the IT waveform byte planted for the vibrato in force; -1 = none
  int tremoloWrittenWave = -1;
  int panWrittenWave = -1;
  // 0xCC SlurOn / 0xCD SlurOff: while slurred, a note is a GLIDE TARGET, not a re-attack. IT's `Gxx` on a
  // note row is exactly that (tone portamento to the target), so the writer emits `G FF` for the second and
  // later notes of a slur run and omits the instrument column (a glide keeps the sounding sample).
  bool slur = false;
  int slurNotes = 0;
  // THE PLAYER'S SLUR LAW (player.cpp: `slurred = slurOfTrack && prevNoteEndOfTrack >= tick`, with
  // prevNoteEndOfTrack = noteTick + max(duration, 1)): a note is a glide target whenever the slur is
  // on AND the previous note on the track is still sounding — no "the run's first note attacks" rule.
  // THE TRACK'S CONTINUOUS PITCH BEND LANE (0xC0 Transpose + 0xD8 Tuning from N64/source-byte imports):
  // whole + fractional semitones at each tick, converted into note-onset transpose and IT Exx/Fxx slides.
  struct PitchPoint {
    std::int32_t tick = 0;
    double semitones = 0.0;
  };
  double transposeSemitones = 0.0;
  double tuningSemitones = 0.0;
  std::vector<PitchPoint> pitchPoints;
  // THE NOTE'S SOUNDING END TICK on the track, for guarding `0xA4 PitchSlide` resets between notes.
  std::int32_t activeNoteEndTick = -1;
  int activeNoteKey = -1;             // current sounding model key (updated by note-on and 0xA4 bends)
  int activeNoteRow = -1;             // pattern row of the active note onset
  std::int32_t activeNoteTick = -1;   // model tick of the active note onset
  int pendingOnsetBendSemitones = 0;  // instant 0xA4 pre-bend emitted before a same-tick Note
  std::int32_t pendingOnsetBendTick = -1;
  std::int32_t prevNoteEnd = -1;
  std::size_t lastPendingIndex = static_cast<std::size_t>(-1);
  int lastNoteProgram = -1;
  int drumKit = -1;  // the Sequence::drumKits index this track is on (0xEC/0xED); -1 = melodic
  std::vector<std::int32_t> instantReleaseTicks;  // the it-import 254 class lives here
  // THE SOURCE'S KEY-TRACKED FILTER STATE, when `WriteOptions::filterCutoffKeyTracked` is set (Conker BFD).
  // `filterCc34` is the driver's channel field (CC34, 64 = the sample's base key) and `filterResonance` is
  // CC33, which is BOTH the enable and the amount: 0 means the source has no filter at all, and IT only
  // bypasses at cutoff 127 with resonance 0, so a disable has to write that open corner.
  // `writtenFilterValue` is the last cutoff byte this track actually has in force in the module, so a note
  // that lands on the same corner as the previous one costs no cell.
  int filterCc34 = 64;
  int filterResonance = 0;
  int writtenFilterValue = -1;
};

// A note on one track of the expanded timeline, kept until the note-off pass (which needs to know what the
// following row contains).
struct PendingNote {
  std::size_t track = 0;
  int row = 0;
  int key = -1;              // the written IT note, for the retrigger-run pass
  int instrument = 0;        // the written instrument number; 0 = none (the end policy reads its ADSR)
  std::int32_t tick = 0;
  std::int32_t endTick = 0;
  bool slurred = false;      // part of a 0xCC..0xCD run: a glide target, so no note-off at its end
  bool retriggerMember = false;  // a Qxy run member: its cell is removed, its off belongs to the run
  bool heldIntoGlide = false;    // the NEXT note glides from this one: no end-cut, it must keep sounding
  double onsetPitchSemitones = 0.0;   // `0xC0 + 0xD8` semitone offset active at this note's onset
  double initialPitchResidual = 0.0;  // sub-semitone part (-0.5..+0.5) not absorbed by onset key shift
};

// A RETRIGGER RUN (the user's 2026-11-07 report: drum rolls — the same note repeating quickly): at least
// three hits of one key at a constant interval the Qxy operand can carry (interval * tickScale <= 15),
// each hit still sounding when the next fires. Detected once in buildTiming (the speed law exempts the
// later members from the one-note-per-row density check) and written in buildPatterns (Q0y cells).
struct NoteHit {
  std::int32_t tick;
  std::int32_t endTick;
  int key;
  bool slurred;  // inside a 0xCC..0xCD run: never a retrigger member
};
struct RetriggerRun {
  std::size_t track;
  std::int32_t firstTick;
  std::int32_t interval;
  int members;
};

class SongBuilder {
 public:
  SongBuilder(const Sequence& sequence, const play::AkaoBank& bank, const config::InstrumentModel* model,
              const edit::NoteVelocities* velocities, const WriteOptions& options, ExportReport& report,
              const hub::HubScore* hub)
      : sequence_(sequence),
        bank_(bank),
        model_(model),
        velocities_(velocities),
        options_(options),
        report_(report),
        hub_(hub) {}

  Result<Module> build() {
    if (sequence_.tracks.empty()) {
      return Result<Module>{{}, Error{Code::UnsupportedValue, "the sequence has no tracks", 0}};
    }
    buildTiming();
    buildSamples();
    buildInstruments();
    buildPatterns();
    finaliseHeader();
    renderDiagnostics();
    report_.ok = true;
    return Result<Module>{std::move(module_), Error{}};
  }

 private:
  // ---- timing: ppqn, tick scale, speed, row budget ---------------------------------------------
  void buildTiming() {
    const int ppqn = sequence_.ppqn > 0 ? sequence_.ppqn : codec::akao::kPpqn;
    timing_.ppqn = ppqn;
    timing_.rowsPerPattern = clampInt(options_.rowsPerPattern, 1, 200);

    timeline_ = play::buildExpandedTimeline(sequence_);
    std::int32_t endTick = timeline_.musicLastTick > 0 ? timeline_.musicLastTick : timeline_.lastTick;

    // THE SONG LOOP. The canonical model states a song loop as the `0xC8 LoopStart` / `0xCA LoopAgain` pair
    // the NDS importer established (it-import emits the same pair for an IT Bxx). The jump row is the row
    // containing the LoopAgain tick and the destination is the order/row containing the LoopStart. Counted
    // `0xC9 LoopUntil` regions need no jump: `buildExpandedTimeline` has already unrolled them into the
    // timeline this writer walks, so they are reported as expanded rather than re-encoded (an IT row cannot
    // state a repeat count anyway).
    const std::vector<edit::LoopRegion> regions = edit::loopRegions(sequence_);
    int countedRegions = 0;
    trackLoopEnd_.assign(timeline_.tracks.size(), -1);
    trackCountedLoops_.assign(timeline_.tracks.size(), 0);
    for (const edit::LoopRegion& region : regions) {
      if (!region.uncounted) {
        ++countedRegions;
        if (region.track < trackCountedLoops_.size()) ++trackCountedLoops_[region.track];
        continue;
      }
      // THE PER-TRACK ONE-PASS BOUND. `buildExpandedTimeline` fills a track's infinite loop up to the
      // song's longest track by repeating its body (that is what the Player needs to align the tracks). A
      // written module must contain ONE pass: the song's `Bxx` performs the repeat. Without this bound the
      // repeated padding notes are written too, and a re-import counts them as new notes — measured +6 on
      // ff6_troian and smw_airship, one extra note per looping track at the last music tick.
      if (region.track < trackLoopEnd_.size()) {
        trackLoopEnd_[region.track] = std::max(trackLoopEnd_[region.track], region.endTick);
      }
      // The outermost (earliest) uncounted region is the song loop; a later one is reported instead.
      if (!hasLoop_ || region.startTick < loopRegion_.startTick) {
        loopRegion_ = region;
        hasLoop_ = true;
      }
    }
    if (hasLoop_ && loopRegion_.endTick > endTick) endTick = loopRegion_.endTick;
    if (countedRegions > 0) {
      report_.diagnostics.push_back(
          std::to_string(countedRegions) +
          " counted 0xC9 loop(s) expanded into the written timeline; an IT module cannot state a repeat "
          "count, so the song is written as one expanded pass (playback-identical, not byte-identical)");
    }

    // THE TEMPO MAP and the tick scale. `itTempoForBpm` is clamped to IT's 32..255; when the exact tempo
    // would exceed 255, one IT tick is made longer than one model tick (tickScale > 1), which lowers the
    // tempo by the same factor without changing the musical speed.
    tempoMap_ = collectTempoMap(sequence_, ppqn, options_.defaultBpm);
    double maxBpm = 0.0;
    for (const TempoPoint& point : tempoMap_) maxBpm = std::max(maxBpm, point.bpm);
    int tickScale = 1;
    for (int guard = 0; guard < 4096; ++guard) {
      const double exact = static_cast<double>(ppqn) * maxBpm / (24.0 * static_cast<double>(tickScale));
      if (exact <= static_cast<double>(kMaxItTempo) + 0.5) break;
      ++tickScale;
    }
    timing_.tickScale = tickScale;
    report_.tickScale = tickScale;
    report_.tickScaleReason = tickScale > 1 ? 1 : 0;

    // THE SPEED (the user's 2026-11-06 item 2: "the impulse tracker speeds are insanely fast"). Axx is
    // ticks per ROW and does not change the musical tempo (Txx is per IT tick), so the writer used to pick
    // speed 1 — one model tick per row, a hundred rows a second on the screen — purely to minimise
    // quantisation. THE NEW LAW, the user's own: prefer a coarse, readable row grid and put the sub-row
    // events back on their exact ticks with the note delay (SDx) and note cut (SCx) commands, which reach
    // 15 IT ticks into the row. Candidates are tried coarsest-first and only kept when EVERY event tick
    // lands inside that 15-tick reach; even speeds are tried before the odd 3 (the user: "if triplets are
    // used, they would use a pattern speed multiple of 2"); and the grid must keep at least 4 rows per
    // beat (16th notes on rows) — relaxed to 2, then to any fitting speed, before the law falls back to
    // the old smallest-speed export, which is the case that genuinely needs per-tick rows for accuracy.
    const int patternBudget = clampInt(static_cast<int>(options_.maxPatterns), 1, kMaxPatterns);
    const int orderBudget = clampInt(static_cast<int>(options_.maxOrders) - 1, 1, kMaxOrders - 1);
    const int patterns = std::min(patternBudget, orderBudget);
    int maxRows = patterns * timing_.rowsPerPattern;
    timing_.lastTick = endTick > 0 ? endTick : 0;

    // The ticks the grid has to place. The timeline is what the pattern walk reads, so its ticks are the
    // contract; one-pass loop tracks re-walk the model events, whose ticks are a subset of these.
    std::vector<std::int32_t> placementTicks;
    for (const auto& track : timeline_.tracks) {
      for (const Event& event : track.events) {
        if (event.tick >= 0 && event.tick <= timing_.lastTick) placementTicks.push_back(event.tick);
      }
    }
    std::sort(placementTicks.begin(), placementTicks.end());
    placementTicks.erase(std::unique(placementTicks.begin(), placementTicks.end()),
                         placementTicks.end());
    // Per-track note onsets: a coarse grid that puts two of them on one row would LOSE a note (IT has one
    // note cell per row/channel), so a candidate speed must separate them too — the user's "some songs
    // need the speed to be accurate" case, which is what the per-tick fallback stays for. RETRIGGER RUNS
    // (drum rolls: same key, constant interval, each hit still sounding when the next fires) are the
    // exception — Qxy encodes them from one onset, so their later members do not constrain the grid.
    std::vector<std::vector<NoteHit>> hitsByTrack;
    hitsByTrack.reserve(timeline_.tracks.size());
    std::vector<RetriggerRun> detectedRuns;
    for (std::size_t t = 0; t < timeline_.tracks.size(); ++t) {
      // THE SAME EVENT SOURCE THE PATTERN WALK USES for this track: a one-pass loop track walks its MODEL
      // events cut at its own loop end, everything else walks the expanded timeline (counted-loop tracks
      // stop one tick before their loop end). Detecting runs on a different source than the walk reads
      // assembled runs the Q pass could not find — and the density exemption then hid collisions that
      // really happened (measured: four notes lost on 16bitsongtest).
      const bool onePass =
          trackLoopEnd_[t] >= 0 && trackCountedLoops_[t] == 0 && t < sequence_.tracks.size();
      const std::vector<Event>& events =
          onePass ? sequence_.tracks[t].events : timeline_.tracks[t].events;
      std::int32_t trackLimit = timing_.lastTick;
      if (trackLoopEnd_[t] >= 0) {
        trackLimit = onePass ? trackLoopEnd_[t]
                             : std::min(timing_.lastTick, trackLoopEnd_[t] - 1);
      }
      std::vector<NoteHit> hits;
      bool slurred = false;  // the 0xCC..0xCD state in force, so a slur run never reads as a roll
      for (std::size_t i = 0; i < events.size(); ++i) {
        const Event& event = events[i];
        if (event.tick > trackLimit) break;  // the walk drops these too (both sources are tick-ordered)
        if (event.category == Category::Control && event.opcode == 0xCC) slurred = true;
        if (event.category == Category::Control && event.opcode == 0xCD) slurred = false;
        if (event.category != Category::Note || event.key < 0) continue;
        const std::int32_t audible = codec::akao::audibleTicksOfNote(events, i);
        // A SLURRED NOTE IS THE OPPOSITE OF A RETRIGGER (no re-attack; the sounding voice retunes), and
        // a legato line — constant interval, each note ending where the next begins — matches the roll
        // signature exactly. The user's 2026-11-07 report: slur runs came back as Qxy and "the slur'd
        // notes are missing completely". Slurred hits never join a run.
        hits.push_back({event.tick, event.tick + std::max<std::int32_t>(audible, 1), event.key, slurred});
      }
      std::sort(hits.begin(), hits.end(),
                [](const NoteHit& a, const NoteHit& b) { return a.tick < b.tick; });
      // THE ROLL DETECTOR, shared with the pattern pass through `retriggerRuns`: at least 3 hits of one
      // key at a constant interval the Qxy operand can carry, each hit still sounding when the next fires.
      std::size_t i = 0;
      while (i < hits.size()) {
        std::size_t j = i + 1;
        if (j < hits.size() && hits[j].key == hits[i].key && !hits[i].slurred && !hits[j].slurred) {
          const std::int32_t interval = hits[j].tick - hits[i].tick;
          const int scale = tickScale > 0 ? tickScale : 1;
          if (interval >= scale && (interval % scale) == 0 && (interval / scale) <= 15) {
            while (j < hits.size() && hits[j].key == hits[i].key && !hits[j].slurred &&
                   hits[j].tick - hits[j - 1].tick == interval &&
                   hits[j - 1].endTick >= hits[j].tick) {
              ++j;
            }
            if (j - i >= 3) {
              detectedRuns.push_back({t, hits[i].tick, interval, static_cast<int>(j - i)});
              i = j;
              continue;
            }
          }
        }
        ++i;
      }
      hitsByTrack.push_back(std::move(hits));
    }
    retriggerRuns_ = std::move(detectedRuns);
    std::vector<std::vector<std::int32_t>> noteTicksByTrack(hitsByTrack.size());
    for (std::size_t t = 0; t < hitsByTrack.size(); ++t) {
      for (const NoteHit& hit : hitsByTrack[t]) noteTicksByTrack[t].push_back(hit.tick);
      std::sort(noteTicksByTrack[t].begin(), noteTicksByTrack[t].end());
    }
    // Per candidate: the ticks Qxy will actually remove (the members of runs whose HEAD sits on that
    // grid — the re-key phase counts from the row, so a delayed head would drift every re-imported hit,
    // measured: four notes lost per clipped run on 16bitsongtest). Off-grid heads keep all their hits as
    // ordinary notes and constrain the density like everything else.
    std::vector<std::vector<std::int32_t>> gridTicksByTrack = noteTicksByTrack;
    const auto applyRunExemptions = [&](std::int64_t rowTicks) {
      gridTicksByTrack = noteTicksByTrack;
      for (const RetriggerRun& run : retriggerRuns_) {
        if (run.firstTick % rowTicks != 0) continue;
        // EXACTLY one row span: the per-row re-arm locks the re-keys to the row grid, so an
        // interval that only fits inside the span still re-keys every rowTicks, not every interval
        // (measured: Q03 at A6 re-keyed every 6 ticks). Only an exact match reproduces the roll.
        if (static_cast<std::int64_t>(run.interval) != rowTicks) continue;
        const std::int64_t headRow = run.firstTick / rowTicks;
        std::vector<std::int32_t>& ticks = gridTicksByTrack[run.track];
        for (int k = 1; k < run.members; ++k) {
          const std::int32_t member = run.firstTick + static_cast<std::int32_t>(k) * run.interval;
          if (member / rowTicks == headRow) continue;  // shares the head's row: it stays and constrains
          const auto it = std::find(ticks.begin(), ticks.end(), member);
          if (it != ticks.end()) ticks.erase(it);
        }
      }
    };
    const auto placesExactly = [&](int choice) {
      const std::int64_t rowTicks = static_cast<std::int64_t>(choice) * tickScale;
      const int scale = tickScale > 0 ? tickScale : 1;
      for (const std::int32_t tick : placementTicks) {
        const int delay = static_cast<int>(static_cast<std::int64_t>(tick) % rowTicks) / scale;
        if (delay > 15 || delay >= choice) return false;
      }
      applyRunExemptions(rowTicks);
      for (const auto& ticks : gridTicksByTrack) {
        for (std::size_t i = 1; i < ticks.size(); ++i) {
          if (ticks[i] / rowTicks == ticks[i - 1] / rowTicks) return false;
        }
      }
      return true;
    };
    // Even choices first, each run coarsest-first: {12, 8, 6, 4, 2} then the odd 3.
    static constexpr int kCoarseFirst[] = {12, 8, 6, 4, 2, 3};
    int chosenSpeed = 0;
    for (const int minRowsPerBeat : {4, 2}) {
      for (const int choice : kCoarseFirst) {
        const int rowTicks = choice * tickScale;
        if (rowTicks > 0 && ppqn / rowTicks < minRowsPerBeat) continue;
        if (Timing::rowsFor(timing_.lastTick, rowTicks) > maxRows) continue;
        if (!placesExactly(choice)) continue;
        chosenSpeed = choice;
        break;
      }
      if (chosenSpeed != 0) break;
    }
    if (chosenSpeed == 0) {
      // THE ACCURACY FALLBACK: no coarse grid places every event, so the old law stands — the smallest
      // speed whose row count fits gives per-tick rows with no delay commands at all.
      for (int choice : kSpeedChoices) {
        const int rowTicks = choice * tickScale;
        if (Timing::rowsFor(timing_.lastTick, rowTicks) <= maxRows) {
          chosenSpeed = choice;
          break;
        }
      }
    }
    if (chosenSpeed == 0) {
      chosenSpeed = kSpeedChoices[kSpeedChoiceCount - 1];
      report_.truncated = true;
    }
    timing_.speed = chosenSpeed;
    timing_.rowTicks = chosenSpeed * tickScale;
    // THE PATTERN-LENGTH GRID (the user's 2026-11-07 item): A03/A06/every speed divisible by 3 wants
    // pattern lengths in multiples of 8; A02/A04/even speeds want multiples of 12 — the easy way to keep
    // every pattern boundary on a clean beat subdivision. The speed choice above used the unadjusted
    // (larger) budget, so rounding DOWN here can only shrink the row usage.
    if (chosenSpeed % 3 == 0) {
      timing_.rowsPerPattern -= timing_.rowsPerPattern % 8;
    } else if (chosenSpeed % 2 == 0) {
      timing_.rowsPerPattern -= timing_.rowsPerPattern % 12;
    }
    if (timing_.rowsPerPattern < 1) timing_.rowsPerPattern = clampInt(options_.rowsPerPattern, 1, 200);
    if (timing_.rowsPerPattern != clampInt(options_.rowsPerPattern, 1, 200)) {
      report_.diagnostics.push_back(
          "pattern length set to " + std::to_string(timing_.rowsPerPattern) +
          " rows: a multiple of " + (chosenSpeed % 3 == 0 ? "8" : "12") + " at speed A" +
          std::to_string(chosenSpeed) + ", so every pattern boundary lands on a clean beat subdivision");
    }
    maxRows = patterns * timing_.rowsPerPattern;
    const int neededRows = Timing::rowsFor(timing_.lastTick, timing_.rowTicks);
    timing_.totalRows = std::min(neededRows, maxRows);
    if (report_.truncated) {
      report_.diagnostics.push_back(
          "song needs " + std::to_string(neededRows) + " rows but the format budget is " +
          std::to_string(maxRows) + " (" + std::to_string(patterns) + " patterns x " +
          std::to_string(timing_.rowsPerPattern) + " rows); truncated at tick " +
          std::to_string(static_cast<long long>(timing_.totalRows - 1) * timing_.rowTicks));
    }
    if (timing_.rowTicks > 1) {
      report_.diagnostics.push_back(
          "row speed A" + std::to_string(timing_.speed) + " (" +
          std::to_string(ppqn / timing_.rowTicks) + " rows per beat): sub-row events hold their exact "
          "ticks through note delays (SDx) and note cuts (SCx), each of which reaches 15 IT ticks into "
          "the row; the musical tempo is unchanged (Txx is per IT tick, not per row)");
    }

    report_.ppqn = ppqn;
    report_.speed = timing_.speed;
    report_.rowsPerPattern = timing_.rowsPerPattern;
    report_.songEndTick = timing_.lastTick;
    report_.totalRows = timing_.totalRows;
    report_.initialBpm = tempoMap_.front().bpm;
    report_.initialTempo = itTempoForBpm(tempoMap_.front().bpm, ppqn, tickScale);
  }

  // ---- the bank's own instrument grouping ---------------------------------------------------------
  //
  // A BANK THAT DECLARES ITS GROUPING KNOWS WHICH REGIONS ARE ONE INSTRUMENT, and that description is
  // `AkaoBank::instrumentLayout` (config/instrument_layout.h; docs/150). Its own comment states what it is
  // for: "`modelFromBank` is what the Instruments tab and the shell's model are built from when a bank
  // declares its own grouping; when the list is empty `modelFromBank` makes one instrument per PROGRAM".
  //
  // THE IT WRITER USED TO IGNORE IT, and that is the "none of the samples are right" report: a key-split
  // instrument (a GameCube/Wii bank's per-key wave map, a SNES kit piece, FFX's stereo chains) was written
  // as ONE 1:1 instrument naming ONE sample for all 120 keys, so every key of a multi-region instrument
  // played the same sample transposed. Measured 2026-12-01 on Twilight Princess `shop04.bms` (GC song 139):
  // 19 written instruments, every one of them `keys=120 runs=[[0,120,60]]`, for a hub that carries 684
  // samples and 238 region-mapped instruments; and on Super Mario RPG 101 the 12 kit rows were not in the
  // module at all. IT expresses the grouping exactly — its instrument is a 120-key table of (note, sample)
  // pairs — so the fix is to build the table from the bank's regions instead of from one articulation.
  //
  // WHICH ENTRIES ARE WRITTEN: only those a PROGRAM event selects (plus, for a kit entry, a kit row a
  // percussion note actually hits). An AKAO bank carries every program the game ships; writing 128 instruments
  // of which 4 sound is the bloat docs/141 §"one instrument per used articulation" already rejected.
  [[nodiscard]] std::vector<std::size_t> layoutEntriesToWrite() {
    std::vector<std::size_t> entries;
    if (bank_.instrumentLayout.empty()) return entries;
    if (model_ != nullptr && !model_->instruments.empty()) return entries;  // the model IS the grouping
    std::set<int> usedPrograms;
    for (const codec::akao::Track& track : sequence_.tracks) {
      for (const Event& event : track.events) {
        if (event.category == Category::Control &&
            (event.opcode == 0xA1 || event.opcode == 0xF2 || event.opcode == 0xF4)) {
          const int program = event.opcode == 0xF4 ? event.raw[0] : (event.operand & 0xFF);
          if (program >= 0) usedPrograms.insert(program);
        }
      }
    }
    usedPrograms_ = usedPrograms;  // the report names them when no grouping entry is selected
    // A KIT ENTRY IS ALSO REACHED BY A PERCUSSION NOTE'S KEY (the bank's `percussionIndex` rows), which no
    // 0xA1 names on every family. Mark the entry whose single-key region is that key.
    std::set<int> percussionKeys;
    for (const codec::akao::Track& track : sequence_.tracks) {
      if (track.voiceKind != codec::akao::VoiceKind::Percussion) continue;
      for (const Event& event : track.events) {
        if (event.category == Category::Note && event.key >= 0) percussionKeys.insert(event.key);
      }
    }
    // THE PROGRAM A DOCUMENT EMITS AND THE BANK'S PROGRAM MAP ARE NOT ALWAYS THE SAME NUMBERING. A GameCube
    // document addresses its bank by SLOT (`instrumentSlots`, and its 0xA1 operands are those slot numbers);
    // the bake's `programMap` is what resolves a slot to an articulation, and the writer may be handed a
    // sequence whose operands are either spelling. So a used program is matched BOTH ways: directly as an
    // entry index, and through the bank's own map to the articulation the program selects, whose owning entry
    // is the instrument the program meant. Only a program the bank actually maps is resolved this way; the
    // `program % articulationCount()` fallback is not a mapping and must never select an instrument.
    std::map<std::size_t, std::size_t> articulationToEntry;
    for (std::size_t entry = 0; entry < bank_.instrumentLayout.size(); ++entry) {
      for (const config::BankRegionLayout& region : bank_.instrumentLayout[entry].regions) {
        if (region.articulation < 0) continue;
        articulationToEntry.emplace(static_cast<std::size_t>(region.articulation), entry);
      }
    }
    std::set<std::size_t> wantedEntries;
    for (const int program : usedPrograms) {
      if (program < 0) continue;
      if (static_cast<std::size_t>(program) < bank_.instrumentLayout.size() &&
          !bank_.instrumentLayout[static_cast<std::size_t>(program)].regions.empty()) {
        wantedEntries.insert(static_cast<std::size_t>(program));
      }
      const bool mapped = static_cast<std::size_t>(program) < bank_.programMap.size() &&
                          bank_.programMap[static_cast<std::size_t>(program)] >= 0;
      if (!mapped) continue;
      const std::size_t resolved = resolveArticulation(program);
      if (const auto owner = articulationToEntry.find(resolved); owner != articulationToEntry.end()) {
        wantedEntries.insert(owner->second);
      }
    }
    for (std::size_t entry = 0; entry < bank_.instrumentLayout.size(); ++entry) {
      const config::BankInstrumentLayout& layout = bank_.instrumentLayout[entry];
      if (layout.regions.empty()) continue;  // a hole in the layout (the GC bake resizes by program)
      bool wanted = wantedEntries.count(entry) != 0;
      if (!wanted) {
        for (const config::BankRegionLayout& region : layout.regions) {
          if (region.articulation < 0) continue;
          if (layout.drum && region.keyLow == region.keyHigh &&
              percussionKeys.count(region.keyLow) != 0) {
            wanted = true;
            break;
          }
        }
      }
      if (wanted) entries.push_back(entry);
    }
    return entries;
  }

  // ---- samples: the articulations the song plays, decoded and tuned ------------------------------
  //
  // THE USER'S 2026-11-06 ITEM 3: "Not every sample needs to be exported. We're going far beyond impulse
  // tracker's ability to load some instruments. So it should only be the samples used in the song that's
  // playing back." An AKAO bank carries every program the game ships — often far past IT's 255-sample
  // ceiling — while the song plays a handful. One pre-pass over the expanded timeline records which
  // articulation each note's program resolves to (the same `articulationForProgram` law the pattern walk
  // and every Player path use), and only those are decoded.
  void collectUsedArticulations() {
    const std::size_t available = bank_.articulationCount();
    usedArticulations_.assign(available, false);
    groupedKitLayoutEntries_.clear();
    if (available == 0) return;
    layoutEntries_ = layoutEntriesToWrite();
    for (const auto& track : timeline_.tracks) {
      const bool percussionTrack =
          track.sourceTrack < sequence_.tracks.size() &&
          sequence_.tracks[track.sourceTrack].voiceKind == codec::akao::VoiceKind::Percussion;
      int program = 0;
      for (const Event& event : track.events) {
        if (event.category == Category::Control &&
            (event.opcode == 0xA1 || event.opcode == 0xF2 || event.opcode == 0xF4)) {
          program = event.opcode == 0xF4 ? event.raw[0] : (event.operand & 0xFF);
          continue;
        }
        if (event.category == Category::Note && event.key >= 0) {
          const std::size_t articulation = resolveArticulation(program);
          if (articulation < available) usedArticulations_[articulation] = true;
          if (percussionTrack) {
            // A layout is a "grouped kit" only where a PERCUSSION track really uses it as one. The
            // N64/Conker builder groups its single-key kit rows into one layout too, but its tracks are
            // melodic in the canonical model and the note key is the pitch relative to `unityKey`.
            // We only pin such a layout's keyboard entries when this check marks it as an exercised kit.
            for (const std::size_t entry : layoutEntries_) {
              if (entry >= bank_.instrumentLayout.size()) continue;
              const config::BankInstrumentLayout& layout = bank_.instrumentLayout[entry];
              if (!layout.drum || layout.regions.size() <= 1) continue;
              bool ownsArticulation = false;
              for (const config::BankRegionLayout& region : layout.regions) {
                if (region.articulation == static_cast<int>(articulation)) {
                  ownsArticulation = true;
                  break;
                }
              }
              if (ownsArticulation) {
                groupedKitLayoutEntries_.insert(entry);
                break;
              }
            }
          }
        }
      }
    }
    // A WRITTEN KEY MAP'S REGIONS ARE USERS (see `layoutEntriesToWrite`): the sample a key selects is named
    // by the region, never by an 0xA1, so without this a multi-region instrument's other halves would not be
    // written and every key would read as "no sample".
    std::size_t layoutSamplesAdded = 0;
    for (const std::size_t entry : layoutEntries_) {
      for (const config::BankRegionLayout& region : bank_.instrumentLayout[entry].regions) {
        if (region.articulation < 0) continue;
        const auto index = static_cast<std::size_t>(region.articulation);
        if (index >= available || usedArticulations_[index]) continue;
        usedArticulations_[index] = true;
        ++layoutSamplesAdded;
      }
    }
    if (layoutSamplesAdded > 0) {
      report_.diagnostics.push_back(
          std::to_string(layoutSamplesAdded) +
          " bank articulation(s) were added to the written samples because the bank's own instrument "
          "grouping names them: a key-split or kit instrument selects its sample by KEY, not by any program "
          "the sequence emits");
    }
    // THE KIT RECORDS ARE USERS TOO (the user's Fighting/Motorcycle report): a drum track carries no
    // 0xA1 of its own — it goes straight onto a kit with 0xEC — so without this the kit's articulations
    // were never written, and every drum note on the song exported with NO instrument column (measured
    // on Crazy Motorcycle Chase: 936 notes). Mark every record every kit names.
    for (const auto& kit : sequence_.drumKits) {
      for (const auto& record : kit.records) {
        if (record.used && record.articulation < available) {
          usedArticulations_[record.articulation] = true;
        }
      }
    }
    // THE ZONE ROWS ARE USERS TOO (docs/172 section 6): the noise instrument's note-sample keyboard
    // table selects them by KEY, not by any program the sequence names — without this the mid/low zone
    // samples are never written and the keyboard falls back to the base sample for every key.
    for (const play::AkaoBank::NoiseKeySplit& split : bank_.noiseKeySplits) {
      if (split.midArticulation >= 0 && static_cast<std::size_t>(split.midArticulation) < available) {
        usedArticulations_[static_cast<std::size_t>(split.midArticulation)] = true;
      }
      if (split.lowArticulation >= 0 && static_cast<std::size_t>(split.lowArticulation) < available) {
        usedArticulations_[static_cast<std::size_t>(split.lowArticulation)] = true;
      }
    }
    // AN EXPORTED INSTRUMENT'S KEY MAP IS A USER TOO (2026-11-21, "samples are still wrong when converted to
    // IT"). `instrumentFromModel` builds each written instrument's keyboard table from the model instrument's
    // REGIONS (a key-split multisample), its KIT RECORDS, or its assigned samples, and each of those names a
    // bank articulation through `config::Sample::id`. None of them come from a program event, so none were
    // collected here, so those articulations were never written, so `sampleNumberForModelSample` answered 0 and
    // the header's own guard wrote NO SAMPLE for that key.
    //
    // MEASURED on Twilight Princess `shop04.bms` (GC song 139): the module carried 4 samples while its
    // instruments' key maps named other articulations, and instrument 2 (the lead, program 190) mapped 120 of
    // 120 keys to sample 0 - every one of its notes silent - with instrument 1 at 109 of 120 silent.
    //
    // IT IS ALSO A DEFECT DETECTOR, not only a fix. `config::Sample::id` is documented as "the bank's
    // articulation index", and a model built from a DIFFERENT numbering (the GameCube/Wii one indexes the
    // source's own hub sample list, 684 entries against a 115-articulation bank) cannot be joined to this bank
    // at all: marking those ids would light up the wrong articulations. An id outside the bank is counted and
    // named here instead of being mapped by accident, and the shell no longer hands this writer a hub-keyed
    // model (see `exportItModule`'s report line).
    std::size_t modelSamplesAdded = 0;
    std::size_t modelSamplesOutsideBank = 0;
    if (model_ != nullptr) {
      const auto mark = [&](int sampleId) {
        if (sampleId < 0) return;
        if (static_cast<std::size_t>(sampleId) >= available) {
          ++modelSamplesOutsideBank;
          return;
        }
        if (usedArticulations_[static_cast<std::size_t>(sampleId)]) return;
        usedArticulations_[static_cast<std::size_t>(sampleId)] = true;
        ++modelSamplesAdded;
      };
      for (const config::Instrument& instrument : model_->instruments) {
        for (const config::InstrumentRegion& region : instrument.regions) mark(region.sample);
        for (const config::InstrumentDrumRecord& record : instrument.drumRecords) mark(record.sample);
        for (const int sample : instrument.samples) mark(sample);
      }
    }
    if (modelSamplesAdded > 0) {
      report_.diagnostics.push_back(
          std::to_string(modelSamplesAdded) +
          " bank articulation(s) were added to the written samples because an exported instrument's key map "
          "names them: a key-region or kit instrument selects its sample by KEY, not by any program the "
          "sequence emits, so an entry whose sample is not written reads as no sample and the note is silent");
    }
    if (modelSamplesOutsideBank > 0) {
      report_.diagnostics.push_back(
          std::to_string(modelSamplesOutsideBank) +
          " instrument key-map reference(s) name a sample id outside this bank's " +
          std::to_string(available) +
          " articulation(s): the model does not index this bank (its ids come from the source's own sample "
          "list), so those keys were written WITHOUT a sample rather than joined to the wrong one");
    }
    // THE BANK'S KIT ROWS ARE USERS TOO (2026-11-21). A percussion track's keys select the articulation whose
    // `percussionIndex` is that key — no program event names it, so without this the drum samples were dropped
    // from the module exactly as the model-keyed maps were. Counted separately from the model's own references
    // so a report can say which of the two caused a sample to be written.
    std::size_t bankKitRowsUsed = 0;
    std::set<int> missedPercussionKeys;
    for (const play::ExpandedTrack& track : timeline_.tracks) {
      // The timeline's tracks are the EXPANDED ones (one per source track plus the loop unrolling), and the
      // voice kind lives on the source track it came from.
      const bool percussion =
          track.sourceTrack < sequence_.tracks.size() &&
          sequence_.tracks[track.sourceTrack].voiceKind == codec::akao::VoiceKind::Percussion;
      if (!percussion) continue;
      for (const Event& event : track.events) {
        if (event.category != Category::Note || event.key < 0) continue;
        const int row = bankKitRowFor(event.key);
        if (row < 0) {
          missedPercussionKeys.insert(event.key);
          continue;
        }
        const auto index = static_cast<std::size_t>(row);
        if (index >= available) continue;
        if (usedArticulations_[index]) continue;
        usedArticulations_[index] = true;
        ++bankKitRowsUsed;
      }
    }
    if (bankKitRowsUsed > 0) {
      report_.diagnostics.push_back(
          std::to_string(bankKitRowsUsed) +
          " bank kit row(s) were added because a percussion track's keys name them: the bake publishes each "
          "kit piece as its own articulation carrying a `percussionIndex`, which no program event in the "
          "sequence selects (the 64+key program region only covers keys 0..63)");
    }
    if (!missedPercussionKeys.empty()) {
      std::string keys;
      std::size_t shown = 0;
      for (const int key : missedPercussionKeys) {
        if (shown++ == 16) {
          keys += " ...";
          break;
        }
        if (!keys.empty()) keys += ", ";
        keys += std::to_string(key);
      }
      report_.diagnostics.push_back(
          std::to_string(missedPercussionKeys.size()) +
          " percussion key(s) name no bank kit row and stay on their track's melodic program: " + keys +
          " (the bank publishes a kit row only for the keys its own Perc table lists; a key with no row "
          "cannot be sounded as a drum)");
    }
  }

  void buildSamples() {
    std::size_t nativePcmRows = 0;
    collectUsedArticulations();
    const std::size_t available = bank_.articulationCount();
    const std::size_t used = static_cast<std::size_t>(std::count(usedArticulations_.begin(),
                                                                 usedArticulations_.end(), true));
    const std::size_t ceiling = std::min<std::size_t>(options_.maxSamples, 255);
    const std::size_t count = std::min(used, ceiling);
    if (used > ceiling) {
      tally_.samplesDroppedByCeiling = static_cast<int>(used - ceiling);
    }
    if (used < available) {
      tally_.samplesUnused = static_cast<int>(available - used);
    }
    articulationToSample_.assign(available, 0);
    samples_.reserve(count);
    sampleUngatedOneShot_.clear();
    sampleUngatedOneShot_.reserve(count);
    for (std::size_t i = 0; i < available && samples_.size() < ceiling; ++i) {
      if (i < usedArticulations_.size() && !usedArticulations_[i]) continue;
      Sample sample;
      sample.present = true;  // corrected below when the run is empty
      sample.name = sampleNameFor(i);
      sample.globalVolume = 64;
      sample.volume = 64;
      sample.sixteenBit = true;
      sample.stereo = false;
      sample.compressed = false;
      sample.convert = 1;  // signed samples (IT 2.02+)
      sample.hasDefaultPan = false;
      sample.defaultPan = 32;
      sample.channels = 1;

      const DecodedRun run = decodeArticulationRun(bank_, i);
      if (i < bank_.sourcePcm.size() && !bank_.sourcePcm[i].pcm.empty()) ++nativePcmRows;
      sample.pcm = run.pcm;
      if (run.clipped) ++tally_.samplesClipped;
      if (sample.pcm.empty()) {
        sample.present = false;
        sample.lengthFrames = 0;
        ++tally_.samplesWithoutData;
      } else {
        sample.lengthFrames = static_cast<std::uint32_t>(sample.pcm.size());
        sample.looped = run.looped;
        sample.loopBegin = run.loopBegin;
        sample.loopEnd = run.loopEnd;
      }
      const play::AkaoArticulation* articulation =
          i < bank_.articulations.size() ? &bank_.articulations[i] : nullptr;
      const bool usedNativePcm = i < bank_.sourcePcm.size() && !bank_.sourcePcm[i].pcm.empty();
      if (usedNativePcm && bank_.sourcePcm[i].sampleRate > 0 && bank_.sourcePcm[i].rootKey >= 0) {
        const auto& srcPcm = bank_.sourcePcm[i];
        const double semitones = (72.0 - static_cast<double>(srcPcm.rootKey)) +
                                 static_cast<double>(srcPcm.tuneCents) / 100.0;
        const double rate = static_cast<double>(srcPcm.sampleRate) * std::pow(2.0, semitones / 12.0);
        if (!(rate >= 1.0)) {
          sample.c5Speed = 1u;
        } else if (rate > 9999999.0) {
          sample.c5Speed = 9999999u;
        } else {
          sample.c5Speed = static_cast<std::uint32_t>(std::llround(rate));
        }
      } else {
        sample.c5Speed = articulation != nullptr
                             ? c5SpeedForUnity(articulation->unityKey, articulation->fineTuneCents)
                             : 8363u;
      }
      if (articulation != nullptr && articulation->percussionPan >= 0) {
        sample.hasDefaultPan = true;
        sample.defaultPan = clampInt(
            static_cast<int>(std::lround(static_cast<double>(articulation->percussionPan) * 64.0 / 127.0)),
            0, 64);
      }
      articulationToSample_[i] = static_cast<int>(samples_.size()) + 1;
      sampleUngatedOneShot_.push_back(articulation != nullptr && articulation->ungatedOneShot);
      samples_.push_back(std::move(sample));
    }
    if (nativePcmRows != 0) {
      report_.diagnostics.push_back(std::to_string(nativePcmRows) +
                                    " sample(s) took the BANK's own PCM frames (the source-domain row), not a decode "
                                    "of a re-quantisation of them");
    }
    if (!bank_.streamedSamples.empty()) {
      report_.diagnostics.push_back(
          std::to_string(bank_.streamedSamples.size()) +
          " streamed/animated bank sample(s) play in this app's player only; the export writes the sample "
          "bytes' own static frame");
    }
  }

  // ---- instruments: model regions/kits, or one per bank program --------------------------------
  void buildInstruments() {
    const std::size_t sampleCount = samples_.size();
    if (sampleCount == 0) {
      report_.diagnostics.push_back(
          "no bank samples were decodable: the module is written with no samples and notes carry no "
          "instrument column");
      return;
    }

    const std::size_t instrumentCeiling = std::min<std::size_t>(options_.maxInstruments, 255);
    if (model_ != nullptr && !model_->instruments.empty()) {
      const std::size_t count = std::min(model_->instruments.size(), instrumentCeiling);
      if (model_->instruments.size() > count) {
        tally_.instrumentsDroppedByCeiling = static_cast<int>(model_->instruments.size() - count);
      }
      // THE MODEL PATH DEDUPES TOO (the user's 2026-11-07 report): a model that arrived with one
      // instrument per AKAO program — an earlier per-program export's shape — carries byte-identical
      // instruments that bloat the tracker's list. Two written instruments are THE SAME when their
      // keyboard maps, envelopes and levels agree; the later copy maps to the earlier one's number and
      // the pattern columns follow `modelIndexToWritten`. Names are not compared (a per-program
      // export's names are its own labels, not sound data).
      const auto sameInstrument = [](const Instrument& a, const Instrument& b) {
        const auto sameEnvelope = [](const Envelope& x, const Envelope& y, bool isPitch) {
          if (x.enabled != y.enabled || x.loopEnabled != y.loopEnabled ||
              x.sustainEnabled != y.sustainEnabled || x.pointCount != y.pointCount ||
              x.loopBegin != y.loopBegin || x.loopEnd != y.loopEnd ||
              x.sustainBegin != y.sustainBegin || x.sustainEnd != y.sustainEnd) {
            return false;
          }
          if (isPitch && x.filter != y.filter) return false;
          for (int k = 0; k < x.pointCount; ++k) {
            const auto& px = x.points[static_cast<std::size_t>(k)];
            const auto& py = y.points[static_cast<std::size_t>(k)];
            if (px.tick != py.tick || px.value != py.value) return false;
          }
          return true;
        };
        return a.keyboardNote == b.keyboardNote && a.keyboardSample == b.keyboardSample &&
               a.nna == b.nna && a.dct == b.dct && a.dca == b.dca && a.fadeOut == b.fadeOut &&
               a.globalVolume == b.globalVolume && a.defaultPan == b.defaultPan &&
               a.filterCutoff == b.filterCutoff && a.filterResonance == b.filterResonance &&
               a.filterCutoffSet == b.filterCutoffSet && a.filterResonanceSet == b.filterResonanceSet &&
               sameEnvelope(a.volumeEnvelope, b.volumeEnvelope, false) &&
               sameEnvelope(a.panEnvelope, b.panEnvelope, false) &&
               sameEnvelope(a.pitchEnvelope, b.pitchEnvelope, true);
      };
      std::vector<int> modelIndexToWritten(count, 0);
      instruments_.reserve(count);
      for (std::size_t i = 0; i < count; ++i) {
        std::array<std::uint8_t, 8> effectiveAdsr{};
        std::uint8_t fromModelEnvelopes = 0;
        Instrument built =
            instrumentFromModel(model_->instruments[i], effectiveAdsr, fromModelEnvelopes);
        int number = 0;
        for (std::size_t j = 0; j < instruments_.size(); ++j) {
          if (sameInstrument(instruments_[j], built)) {
            number = static_cast<int>(j) + 1;
            break;
          }
        }
        if (number == 0) {
          number = static_cast<int>(instruments_.size()) + 1;
          instruments_.push_back(std::move(built));
          instrumentEffectiveAdsr_.push_back(effectiveAdsr);
          instrumentFromModelEnvelopes_.push_back(fromModelEnvelopes);
        } else {
          ++tally_.instrumentsDeduplicated;
        }
        modelIndexToWritten[i] = number;
      }
      // THE PROGRAM MAP FOLLOWS THE DEDUPE: model instrument i's program names written instrument
      // modelIndexToWritten[i], never "index + 1" (which the merge made false).
      for (std::size_t i = 0; i < count; ++i) {
        const int program = model_->instruments[i].program;
        if (program >= 0 && program <= 255 && programToInstrument_.count(program) == 0) {
          programToInstrument_.emplace(program, modelIndexToWritten[i]);
        }
      }
    } else if (!layoutEntries_.empty()) {
      // THE BANK'S OWN GROUPING (see `layoutEntriesToWrite`): one IT instrument per layout entry, its
      // keyboard table built from the entry's REGIONS. `keyboardNote` stays 1:1 because the pitch law needs
      // no per-key transpose: a sample's C-5 speed is `c5SpeedForUnity` at ITS unity key, and the written
      // note is already `modelKey - 12`, so the pair cancels to the source's own pitch (see the header's
      // note mapping). A region that names no sample leaves its keys empty, which is a fact of the source
      // map rather than a hole filled with a neighbour's sound.
      //
      // THE ONE EXCEPTION is a grouped KIT that a percussion track actually plays: its keys select the
      // piece and the piece sounds at its drum unity pitch whatever key triggered it. The N64/Conker bank
      // also groups its kit rows, but those notes live on melodic tracks and are key-tracked against their
      // `unityKey` (measured on DK Rap: source key 36 with unity 53 is a -17-semitone drum, not a unity
      // hit). Pinning all `layout.drum` entries erased that transposition and made 101 samples jump to
      // their natural rate; only the entries in `groupedKitLayoutEntries_` may pin.
      std::map<std::size_t, int> articulationToInstrument;     // articulation -> WRITTEN INSTRUMENT number
      std::map<std::size_t, int> articulationToSampleNumber;   // articulation -> WRITTEN SAMPLE number
      const auto sampleNumberFor = [&](std::size_t articulation) -> int {
        if (const auto known = articulationToSampleNumber.find(articulation);
            known != articulationToSampleNumber.end()) {
          return known->second;
        }
        const int mapped = articulation < articulationToSample_.size()
                               ? articulationToSample_[articulation]
                               : 0;
        if (mapped > 0) articulationToSampleNumber.emplace(articulation, mapped);
        return mapped > 0 ? mapped : 0;
      };
      for (const std::size_t entry : layoutEntries_) {
        if (instruments_.size() >= instrumentCeiling) {
          ++tally_.instrumentsDroppedByCeiling;
          continue;
        }
        const config::BankInstrumentLayout& layout = bank_.instrumentLayout[entry];
        Instrument instrument;
        instrument.present = true;
        instrument.name = layout.name.empty() ? ("Bank instrument " + std::to_string(entry))
                                              : layout.name;
        for (int key = 0; key < kKeyboardKeys; ++key) {
          const int modelKey = key + 12;
          int sampleNumber = 0;
          int mappedNote = key;
          for (const config::BankRegionLayout& candidate : layout.regions) {
            if (modelKey < candidate.keyLow || modelKey > candidate.keyHigh) continue;
            // the driver's own rule: the FIRST region whose range contains the note wins
            if (candidate.articulation >= 0) {
              const auto artIndex = static_cast<std::size_t>(candidate.articulation);
              sampleNumber = sampleNumberFor(artIndex);
              if (layout.drum && groupedKitLayoutEntries_.count(entry) != 0 &&
                  artIndex < bank_.articulations.size()) {
                const play::AkaoArticulation& art = bank_.articulations[artIndex];
                const int u = art.drumUnityKey >= 0 ? art.drumUnityKey : art.unityKey;
                mappedNote = clampInt(itNoteForModelKey(u), kNoteMin, kNoteMax);
              }
            }
            break;
          }
          instrument.keyboardNote[static_cast<std::size_t>(key)] = mappedNote;
          instrument.keyboardSample[static_cast<std::size_t>(key)] = sampleNumber;
        }
        // THE ENVELOPE: the entry's own articulation. A grouped instrument states ONE envelope per
        // instrument in the bank's contract, and the region rows carry their own ADSR only where the format
        // has per-region envelopes; the first playable region is the representative. A layout whose regions
        // disagree is counted so the report can say the module carries one of them.
        const play::AkaoArticulation* articulation = nullptr;
        std::int32_t firstSustainNibble = -1;
        for (const config::BankRegionLayout& candidate : layout.regions) {
          if (candidate.articulation < 0) continue;
          const auto artIndex = static_cast<std::size_t>(candidate.articulation);
          if (artIndex >= bank_.articulations.size()) continue;
          if (articulation == nullptr) {
            articulation = &bank_.articulations[artIndex];
            firstSustainNibble = articulation->adsrFields[2];
            continue;
          }
          if (bank_.articulations[artIndex].adsrFields[2] != firstSustainNibble) {
            ++tally_.groupedEnvelopesDisagreed;
            break;
          }
        }
        const std::array<std::uint8_t, 8> effectiveAdsr =
            applyEnvelopeFor(instrument, articulation, static_cast<int>(entry));
        instrument.defaultPan = 128;
        instrument.globalVolume = 128;
        const int number = static_cast<int>(instruments_.size()) + 1;
        for (const config::BankRegionLayout& candidate : layout.regions) {
          if (candidate.articulation < 0) continue;
          articulationToInstrument.emplace(static_cast<std::size_t>(candidate.articulation), number);
        }
        instrumentLayoutToWritten_.emplace(entry, number);
        groupedLayoutInstruments_.insert(number);
        // WHAT THE ENTRY ACTUALLY CARRIED, per written instrument: a key map built from regions that all name
        // ONE articulation is indistinguishable from the 1:1 fallback in the module, so the report states both
        // counts rather than claiming a key split it did not write. (`instrument` is moved from below, so the
        // name is copied first.)
        const std::string writtenName = instrument.name;
        std::set<int> distinctSamples;
        for (const config::BankRegionLayout& candidate : layout.regions) {
          if (candidate.articulation >= 0) {
            distinctSamples.insert(sampleNumberFor(static_cast<std::size_t>(candidate.articulation)));
          }
        }
        instruments_.push_back(std::move(instrument));
        instrumentEffectiveAdsr_.push_back(effectiveAdsr);
        instrumentFromModelEnvelopes_.push_back(0);
        std::string regionText;
        for (const config::BankRegionLayout& candidate : layout.regions) {
          if (!regionText.empty()) regionText += ", ";
          regionText += std::to_string(candidate.keyLow) + "-" + std::to_string(candidate.keyHigh) +
                        "->art" + std::to_string(candidate.articulation) + "/smp" +
                        std::to_string(candidate.articulation >= 0
                                           ? sampleNumberFor(static_cast<std::size_t>(candidate.articulation))
                                           : 0);
        }
        report_.diagnostics.push_back(
            "instrument " + std::to_string(number) + " (\"" + writtenName + "\"): " +
            std::to_string(layout.regions.size()) + " key region(s) naming " +
            std::to_string(distinctSamples.size()) + " distinct sample(s): " + regionText);
      }
      articulationToWritten_ = articulationToInstrument;
      // A program selects a layout instrument only when the articulation it resolves to is one of
      // that layout's regions. Conker's layout indexes are the SOURCE instrument number while its
      // per-note programs are the builder's baked programs; treating an entry index as a program
      // routed programs 0..14 to the wrong groups (and wrote a fallback instrument per sample).
      for (const auto& [entry, number] : instrumentLayoutToWritten_) {
        if (entry > 255 || entry >= bank_.instrumentLayout.size()) continue;
        const std::size_t articulation = resolveArticulation(static_cast<int>(entry));
        if (articulation >= bank_.articulations.size()) continue;
        for (const config::BankRegionLayout& region : bank_.instrumentLayout[entry].regions) {
          if (region.articulation == static_cast<int>(articulation)) {
            programToInstrument_.emplace(static_cast<int>(entry), number);
            break;
          }
        }
      }
      // ... and a program the layout does NOT group keeps the articulation route below.
      // The AKAO program operand is a byte (0..255): Conker's builder uses 128..255 for melodic rows
      // once the 64..127 percussion band is taken, so mapping only 0..127 sent those notes to the
      // position-based fallback and wrote a duplicate instrument per sample.
      for (int program = 0; program < 256; ++program) {
        if (programToInstrument_.count(program) != 0) continue;
        const std::size_t articulation = resolveArticulation(program);
        const int number = articulation < bank_.articulations.size() &&
                                   articulationToInstrument.count(articulation) != 0
                               ? articulationToInstrument[articulation]
                               : 0;
        programToInstrument_.emplace(program, number);
      }
    } else {
      // ONE IT INSTRUMENT PER USED ARTICULATION, not per program (the user's 2026-11-07 report: "I don't
      // know why some of the instruments are duplicated" — a 3-sample song wrote 128 instruments, one per
      // AKAO program, most of them byte-identical). Programs that resolve to the same articulation share
      // the instrument; the 1:1 keyboard map is per articulation, so sharing it is exact. The written
      // count is the used articulations' — typically a handful.
      std::map<std::size_t, int> articulationToInstrument;
      for (std::size_t articulation = 0; articulation < bank_.articulations.size(); ++articulation) {
        if (articulation >= usedArticulations_.size() || !usedArticulations_[articulation]) continue;
        if (instruments_.size() >= instrumentCeiling) break;
        const int splitIndex = bank_.noiseSplitIndexForArticulation(articulation);
        const play::AkaoBank::NoiseKeySplit* split =
            splitIndex >= 0 ? &bank_.noiseKeySplits[static_cast<std::size_t>(splitIndex)] : nullptr;
        if (split != nullptr &&
            split->baseArticulation != static_cast<std::int32_t>(articulation)) {
          // A ZONE ROW FOLDS INTO ITS BASE ROW'S INSTRUMENT: the base's keyboard table already spans
          // the three samples by key, so a separate instrument would be a duplicate the tracker's list
          // shows for nothing. The base is built first (the zone rows are appended base-first), so its
          // number exists here; the zone programs the PSX bake writes resolve to it through the map
          // below, exactly as the base program does.
          const auto base =
              articulationToInstrument.find(static_cast<std::size_t>(split->baseArticulation));
          if (base != articulationToInstrument.end()) {
            articulationToInstrument.emplace(articulation, base->second);
            continue;
          }
        }
        Instrument instrument;
        instrument.present = true;
        const int sampleNumber =
            articulation < articulationToSample_.size() ? articulationToSample_[articulation] : 0;
        for (int key = 0; key < kKeyboardKeys; ++key) {
          int sample = sampleNumber;
          if (split != nullptr && split->baseArticulation == static_cast<std::int32_t>(articulation)) {
            // THE PLAN'S NOTE-SAMPLE KEYBOARD TABLE: keys 0..44 the low sample, 45..64 the mid, 65 and
            // up the base -- ONE instrument number plays all three zones across the keyboard. Each zone
            // sample's C5 speed comes from its own row's unity key (buildSamples above), so the entries
            // stay 1:1 with no per-entry transpose.
            const std::size_t zoneArt = bank_.noiseZoneArticulation(
                *split, play::AkaoBank::noiseZoneForNote(*split, key));
            if (zoneArt < articulationToSample_.size() && articulationToSample_[zoneArt] > 0) {
              sample = articulationToSample_[zoneArt];
            }
          }
          instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
          instrument.keyboardSample[static_cast<std::size_t>(key)] = sample;
        }
        const std::string bankName = bank_.nameForArticulation(articulation);
        instrument.name = bankName.empty() ? "Articulation " + std::to_string(articulation + 1)
                                           : bankName;
        const play::AkaoArticulation* artPtr =
            articulation < bank_.articulations.size() ? &bank_.articulations[articulation] : nullptr;
        const std::array<std::uint8_t, 8> effectiveAdsr =
            applyEnvelopeFor(instrument, artPtr, -1);
        instrument.defaultPan = 128;
        instrument.globalVolume = 128;
        articulationToInstrument.emplace(articulation, static_cast<int>(instruments_.size()) + 1);
        instruments_.push_back(std::move(instrument));
        instrumentEffectiveAdsr_.push_back(effectiveAdsr);
        instrumentFromModelEnvelopes_.push_back(0);
      }
      // THE KIT PATH REUSES THESE (see `kitInstrumentForBankRow`): the no-model route has ALREADY written one
      // instrument per used articulation, kit rows included, so a percussion note must name that instrument
      // rather than appending a byte-identical copy of it.
      articulationToWritten_ = articulationToInstrument;
      // EVERY AKAO PROGRAM maps to its articulation's instrument (0 for an unused one), so
      // instrumentForProgram never falls into the position-based guess below — that guess assumed
      // instrument i IS program i, which the dedupe broke by design.
      for (int program = 0; program < 256; ++program) {
        const std::size_t articulation = resolveArticulation(program);
        const int number = articulation < bank_.articulations.size() &&
                                   articulationToInstrument.count(articulation) != 0
                               ? articulationToInstrument[articulation]
                               : 0;
        programToInstrument_.emplace(program, number);
      }
    }
    for (std::size_t i = 0; i < instruments_.size(); ++i) {
      const int program = programOfInstrument(static_cast<int>(i));
      if (program >= 0 && program <= 255 && programToInstrument_.count(program) == 0) {
        programToInstrument_.emplace(program, static_cast<int>(i) + 1);
      }
    }
    // WHICH DESCRIPTION OF THE SONG'S INSTRUMENTS THIS MODULE CARRIES, said plainly: the three routes produce
    // different modules from the same song, and a reader (or the next round) must not have to guess which one
    // ran. A key-mapped instrument is the only route that can carry a multi-region/key-split source.
    const auto keyMappedCount = [this]() {
      std::size_t mapped = 0;
      for (const Instrument& instrument : instruments_) {
        bool varied = false;
        for (int key = 1; key < kKeyboardKeys; ++key) {
          if (instrument.keyboardSample[static_cast<std::size_t>(key)] !=
              instrument.keyboardSample[0]) {
            varied = true;
            break;
          }
        }
        if (varied) ++mapped;
      }
      return mapped;
    };
    const std::size_t keyMapped = keyMappedCount();
    std::string route;
    if (model_ != nullptr && !model_->instruments.empty()) {
      route = "from the session's instrument model (" + std::to_string(model_->instruments.size()) +
              " row(s))";
    } else if (!layoutEntries_.empty()) {
      route = "from the BANK's own instrument grouping (" + std::to_string(layoutEntries_.size()) +
              " of " + std::to_string(bank_.instrumentLayout.size()) + " declared entr(ies))";
    } else {
      std::string programs;
      int shown = 0;
      for (const int program : usedPrograms_) {
        if (shown++ >= 12) {
          programs += " ...";
          break;
        }
        programs += " " + std::to_string(program);
        if (static_cast<std::size_t>(program) < bank_.programMap.size() &&
            bank_.programMap[static_cast<std::size_t>(program)] >= 0) {
          programs += "->art" + std::to_string(bank_.programMap[static_cast<std::size_t>(program)]);
        } else {
          programs += "(unmapped)";
        }
      }
      route = "one per used articulation: " +
              std::string(bank_.instrumentLayout.empty()
                              ? "the bank declares no instrument grouping"
                              : "the bank declares " + std::to_string(bank_.instrumentLayout.size()) +
                                    " grouping entr(ies) but none is selected by the used program(s):" + programs);
    }
    report_.diagnostics.push_back(std::to_string(instruments_.size()) +
                                  " instrument(s) written " + route + "; " +
                                  std::to_string(keyMapped) +
                                  " of them carry a KEY MAP (more than one sample across the keyboard)");
  }

  Instrument instrumentFromModel(const config::Instrument& source,
                                 std::array<std::uint8_t, 8>& effectiveAdsr,
                                 std::uint8_t& fromModelEnvelopes) {
    Instrument instrument;
    instrument.present = true;
    instrument.name = source.name.empty() ? modelLabelForProgram(source.program) : source.name;
    // THE MODEL'S NNA / DCT / DCA (docs/221): an IT import carries the source values, so an Instruments-tab
    // edit is written back; a non-IT model leaves the defaults, which are IT's own.
    instrument.nna = clampInt(source.nna, 0, 3);
    instrument.dct = clampInt(source.dct, 0, 3);
    instrument.dca = clampInt(source.dca, 0, 2);
    instrument.fadeOut = static_cast<std::uint16_t>(clampInt(source.fadeOut, 0, 65535));
    instrument.globalVolume = 128;
    instrument.defaultPan = 128;
    // THE TRACKER INSTRUMENT'S OWN FILTER AND ENVELOPES (docs/221). When the model carries them (an IT
    // import does; every other family leaves `envelopes.present` false), they ARE the instrument's data and
    // are written back verbatim, so an Instruments-tab edit reaches the module. Otherwise the bank
    // articulation's ADSR is synthesised as before.
    instrument.filterCutoff = source.filterCutoff >= 0 ? clampInt(source.filterCutoff, 0, 127) : 0;
    instrument.filterResonance =
        source.filterResonance >= 0 ? clampInt(source.filterResonance, 0, 127) : 0;
    instrument.filterCutoffSet = source.filterCutoffSet;
    instrument.filterResonanceSet = source.filterResonanceSet;
    instrument.midiChannel = clampInt(source.program / 16, 0, 15);
    instrument.midiProgram = clampInt(source.program, 0, 127);
    instrument.midiBank = source.generalMidiBank >= 0 ? source.generalMidiBank : 0;
    const auto copyModelEnvelope = [](const config::TrackerEnvelope& sourceEnvelope,
                                      Envelope& target, EnvelopeKind kind) {
      target = Envelope{};
      target.kind = kind;
      target.enabled = sourceEnvelope.enabled;
      target.loopEnabled = sourceEnvelope.loop;
      target.sustainEnabled = sourceEnvelope.sustain;
      target.carry = false;  // the model's values are absolute; the parser normalises carry on read
      target.filter = kind == EnvelopeKind::Pitch && sourceEnvelope.cutoffMode;
      target.loopBegin = clampInt(sourceEnvelope.loopBegin, 0, kEnvelopePoints - 1);
      target.loopEnd = clampInt(sourceEnvelope.loopEnd, 0, kEnvelopePoints - 1);
      target.sustainBegin = clampInt(sourceEnvelope.sustainBegin, 0, kEnvelopePoints - 1);
      target.sustainEnd = clampInt(sourceEnvelope.sustainEnd, 0, kEnvelopePoints - 1);
      const int count = std::min<int>(static_cast<int>(sourceEnvelope.points.size()), kEnvelopePoints);
      target.pointCount = count;
      for (int p = 0; p < count; ++p) {
        target.points[static_cast<std::size_t>(p)].tick =
            clampInt(sourceEnvelope.points[static_cast<std::size_t>(p)].tick, 0, 9999);
        target.points[static_cast<std::size_t>(p)].value =
            sourceEnvelope.points[static_cast<std::size_t>(p)].value;
      }
    };
    if (source.envelopes.present) {
      copyModelEnvelope(source.envelopes.get(config::TrackerEnvelopeKind::Volume),
                        instrument.volumeEnvelope, EnvelopeKind::Volume);
      copyModelEnvelope(source.envelopes.get(config::TrackerEnvelopeKind::Panning),
                        instrument.panEnvelope, EnvelopeKind::Panning);
      copyModelEnvelope(source.envelopes.get(config::TrackerEnvelopeKind::Pitch),
                        instrument.pitchEnvelope, EnvelopeKind::Pitch);
      effectiveAdsr = {};
      fromModelEnvelopes = 1;
    } else {
      // The volume envelope is the bank articulation's ADSR: the Player sounds this program through it, so
      // the written module's note-offs must release through it too.
      instrument.panEnvelope.enabled = false;
      instrument.pitchEnvelope.enabled = false;
      const std::size_t articulation = resolveArticulation(source.program);
      effectiveAdsr = applyEnvelopeFor(instrument,
                                       articulation < bank_.articulations.size()
                                           ? &bank_.articulations[articulation]
                                           : nullptr,
                                       source.program);
      fromModelEnvelopes = 0;
    }

    const bool hasKit = !source.drumRecords.empty();
    const bool hasRegions = !source.regions.empty();
    for (int key = 0; key < kKeyboardKeys; ++key) {
      const int modelKey = key + 12;  // the inverse of the note mapping (IT note n == model key n+12)
      int sampleNumber = 0;
      if (hasKit) {
        // A written key's KIT RECORD is found by the model key this map entry names. The played pitch is NOT
        // put here: the note column already carries the absolute model key, and an IT keyboard transpose on
        // top of it would double-apply the record's pitch. So every entry is a 1:1 (note == key) map and the
        // program column selects the sample; the pitch/transposition lives entirely in the note.
        const config::InstrumentDrumRecord* record = source.drumRecordForKey(modelKey);
        if (record != nullptr && record->sample >= 0) {
          sampleNumber = sampleNumberForModelSample(record->sample);
        }
      } else if (hasRegions) {
        const config::InstrumentRegion* region = source.regionForKey(modelKey);
        if (region != nullptr && region->sample >= 0) {
          sampleNumber = sampleNumberForModelSample(region->sample);
        }
      } else if (!source.samples.empty()) {
        sampleNumber = sampleNumberForModelSample(source.samples.front());
      }
      instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
      instrument.keyboardSample[static_cast<std::size_t>(key)] = sampleNumber;
    }
    return instrument;
  }

  // THE NOTE-OFF RELEASE. Fills the instrument's volume envelope from the articulation's SPU ADSR so a
  // written `===` (note off) leaves the sustain loop and runs the release, instead of sounding forever —
  // which is what an envelope-less instrument with a zero fadeout does in every IT player. Every
  // instrument gets a 128 fadeout as the backstop that kills whatever the envelope leaves (IT applies the
  // fadeout once the volume envelope has finished; 128 of 1024 per tick is this app's own importer law).
  //
  // `instrumentReleaseSeconds_` is no longer an END POLICY input: a note-off is always a release now, so
  // the writer does not decide the end's class from a threshold on this number (that threshold is what cut
  // 7,744 notes of an SMRPG song). It is kept because the report states how many written instruments carry
  // a measured release at all, which is the one thing a reader needs to tell "the module releases through
  // the source's envelope" from "the module falls back to the fadeout". The sentinel marks the latter.
  static constexpr double kNoAdsrInformation = 1.0e9;

  // ---- THE "SHORT" INSTRUMENT (the user's tracking technique) --------------------------------------
  //
  // When a note must end at a tick no cut command can reach without displacing another command, the
  // user's own remakes copy the instrument and give the copy a volume envelope that ends at the note's
  // length ("I will also use copied instruments and call them 'short' if I need other effects to take
  // precedence but still need the note cut at a specific tick"). One copy per (instrument, length),
  // capped so a song with many lengths cannot flood the instrument list.
  static constexpr std::size_t kMaxShortVariants = 96;

  // The envelope's value at `tick` while the key is still held: linear between nodes, holding at the
  // sustain node (the release nodes after it are never reached before a key-off). An envelope that is
  // off is a constant full level.
  [[nodiscard]] static int heldEnvelopeValue(const Envelope& env, int tick) {
    if (!env.enabled || env.pointCount <= 0) return 64;
    const int count = std::min(env.pointCount, kEnvelopePoints);
    const int last = env.sustainEnabled ? clampInt(env.sustainBegin, 0, count - 1) : count - 1;
    const auto& points = env.points;
    if (tick >= points[static_cast<std::size_t>(last)].tick) {
      return points[static_cast<std::size_t>(last)].value;
    }
    for (int k = 1; k <= last; ++k) {
      const EnvelopePoint& a = points[static_cast<std::size_t>(k - 1)];
      const EnvelopePoint& b = points[static_cast<std::size_t>(k)];
      if (tick <= b.tick) {
        if (b.tick <= a.tick) return b.value;
        return a.value + (b.value - a.value) * (tick - a.tick) / (b.tick - a.tick);
      }
    }
    return points[static_cast<std::size_t>(last)].value;
  }

  // THE PER-DRUM-KEY INSTRUMENT: one IT instrument per used kit record, named the Player's way
  // ("Drum <articulation+1>"), carrying the record's sample at the record's own pitch (the keyboard
  // map is pinned 1:1 AND the note's written key is forced to the record's unity — a kick is a kick
  // whatever note triggered it) and the record's attenuation folded into the sample volume.
  int drumInstrumentFor(const Sequence::DrumRecord& record) {
    const std::size_t articulation = record.articulation;
    if (const auto found = drumInstruments_.find(articulation); found != drumInstruments_.end()) {
      return found->second;
    }
    if (articulation >= articulationToSample_.size() || articulationToSample_[articulation] <= 0) {
      return 0;  // the record names an articulation with no decodable run
    }
    if (instruments_.size() >= std::min<std::size_t>(options_.maxInstruments, 255)) return 0;
    Instrument instrument;
    instrument.present = true;
    instrument.name = "Drum " + std::to_string(articulation + 1);
    instrument.globalVolume = 128;
    instrument.defaultPan = 128;
    const int sampleNumber = articulationToSample_[articulation];
    for (int key = 0; key < kKeyboardKeys; ++key) {
      instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
      instrument.keyboardSample[static_cast<std::size_t>(key)] = sampleNumber;
    }
    // THE RECORD'S ATTENUATION, folded the only place IT carries per-note level for an instrument:
    // the sample's own volume (0..64). attenuation 0 = none; 127*128 = full attenuation. THE SAMPLE IS
    // SHARED with the melodic articulation when both are used, so the attenuation folds into the DRUM
    // INSTRUMENT's global volume instead (IT scales instrument x sample, and the melodic user of the
    // sample keeps its own level).
    const double attenuationFraction =
        static_cast<double>(record.attenuation) / (127.0 * 128.0);
    instrument.globalVolume = clampInt(
        static_cast<int>(std::lround(128.0 * (1.0 - attenuationFraction))), 0, 128);
    const play::AkaoArticulation* artPtr =
        articulation < bank_.articulations.size() ? &bank_.articulations[articulation] : nullptr;
    applyAdsrEnvelope(instrument, artPtr);
    const std::array<std::uint8_t, 8> effectiveAdsr = effectiveAdsrFieldsForArticulation(artPtr);
    const int number = static_cast<int>(instruments_.size()) + 1;
    instruments_.push_back(std::move(instrument));
    instrumentEffectiveAdsr_.push_back(effectiveAdsr);
    instrumentFromModelEnvelopes_.push_back(0);
    drumInstruments_.emplace(articulation, number);
    ++tally_.drumInstruments;
    return number;
  }

  // THE BANK KIT ROW FOR A PERCUSSION KEY (2026-11-21). A target bake with no 0xEC overlay publishes each
  // kit piece as an articulation carrying `percussionIndex` - the key it answers - so this is the bank's own
  // statement of "which sample is this drum", not a name or a guess. Two banks can publish the same key, and
  // only one of them may have been baked with a decodable run, so the choice is DATA-FIRST: the first row with
  // a run wins, and a run-less row is only the fallback. IT MUST NOT CONSULT `articulationToSample_`: it is
  // called from `collectUsedArticulations`, which runs BEFORE that table is laid out, and a lookup that read it
  // there answered "no row" for every key (the first version of this fix did exactly that, and the own test
  // caught it).
  [[nodiscard]] bool articulationHasRun(std::size_t articulation) {
    if (const auto found = runHasData_.find(articulation); found != runHasData_.end()) return found->second;
    const bool has = !decodeArticulationRun(bank_, articulation).pcm.empty();
    runHasData_.emplace(articulation, has);
    return has;
  }

  [[nodiscard]] int bankKitRowFor(int key) {
    int runlessMatch = -1;
    for (std::size_t i = 0; i < bank_.articulations.size(); ++i) {
      if (bank_.articulations[i].percussionIndex != key) continue;
      if (articulationHasRun(i)) return static_cast<int>(i);
      if (runlessMatch < 0) runlessMatch = static_cast<int>(i);
    }
    return runlessMatch;
  }

  // ONE IT INSTRUMENT PER BANK KIT ROW THE SONG HITS, named from the row it plays. The keyboard map is 1:1 and
  // the note cell is forced to the row's unity pitch (see `placeNote`), which is the same shape the overlay
  // kit path uses: the written key is the drum's identity, never its transposition.
  int kitInstrumentForBankRow(int articulation) {
    if (articulation < 0) return 0;
    const std::size_t row = static_cast<std::size_t>(articulation);
    if (const auto found = drumInstruments_.find(row); found != drumInstruments_.end()) {
      return found->second;
    }
    // THE BANK'S OWN INSTRUMENT FOR THIS ROW, when the no-model route already wrote one (it writes an
    // instrument per used articulation, kit rows included). Appending a second byte-identical one made every
    // percussion instrument appear twice in the module's list (measured on TP `shop04`: 30 instruments for 17
    // sounds).
    if (const auto already = articulationToWritten_.find(row); already != articulationToWritten_.end()) {
      drumInstruments_.emplace(row, already->second);
      return already->second;
    }
    if (row >= articulationToSample_.size() || articulationToSample_[row] <= 0) {
      return 0;  // the row has no decodable run
    }
    if (instruments_.size() >= std::min<std::size_t>(options_.maxInstruments, 255)) return 0;
    Instrument instrument;
    instrument.present = true;
    const std::string bankName = bank_.nameForArticulation(row);
    instrument.name = bankName.empty() ? ("Drum " + std::to_string(row + 1)) : bankName;
    instrument.globalVolume = 128;
    instrument.defaultPan = 128;
    const int sampleNumber = articulationToSample_[row];
    for (int key = 0; key < kKeyboardKeys; ++key) {
      instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
      instrument.keyboardSample[static_cast<std::size_t>(key)] = sampleNumber;
    }
    applyAdsrEnvelope(instrument, &bank_.articulations[row]);
    const std::array<std::uint8_t, 8> effectiveAdsr =
        effectiveAdsrFieldsForArticulation(&bank_.articulations[row]);
    const int number = static_cast<int>(instruments_.size()) + 1;
    instruments_.push_back(std::move(instrument));
    instrumentEffectiveAdsr_.push_back(effectiveAdsr);
    instrumentFromModelEnvelopes_.push_back(0);
    drumInstruments_.emplace(row, number);
    ++tally_.drumInstruments;
    ++tally_.bankKitInstruments;
    return number;
  }

  int shortInstrumentFor(int baseNumber, int lengthItTicks) {
    if (baseNumber < 1 || static_cast<std::size_t>(baseNumber) > instruments_.size()) return 0;
    const int length = std::max(lengthItTicks, 1);
    const auto key = std::make_pair(baseNumber, length);
    if (const auto found = shortVariants_.find(key); found != shortVariants_.end()) return found->second;
    // A COPY THAT CANNOT BE MADE IS NAMED, NOT A CUT: the caller falls back to a `===` release, which is a longer
    // tail than the source's own end but never the instant silence a `^^^` would be (docs/229 §229.5 item 8).
    if (shortVariants_.size() >= kMaxShortVariants ||
        instruments_.size() >= std::min<std::size_t>(options_.maxInstruments, 255)) {
      ++tally_.shortVariantCapped;
      return 0;
    }

    Instrument variant = instruments_[static_cast<std::size_t>(baseNumber - 1)];  // a copy: push may move
    const Envelope base = variant.volumeEnvelope;
    Envelope env;
    env.kind = EnvelopeKind::Volume;
    env.enabled = true;
    int node = 0;
    const auto push = [&](int tick, int value) {
      if (node >= kEnvelopePoints) return;
      if (node > 0 && tick <= env.points[static_cast<std::size_t>(node - 1)].tick) return;
      env.points[static_cast<std::size_t>(node)] = EnvelopePoint{tick, clampInt(value, 0, 64)};
      ++node;
    };
    push(0, heldEnvelopeValue(base, 0));
    // The base's held shape up to the cut (its attack/decay nodes), never past the sustain node.
    if (base.enabled) {
      const int count = std::min(base.pointCount, kEnvelopePoints);
      const int last = base.sustainEnabled ? clampInt(base.sustainBegin, 0, count - 1) : count - 1;
      for (int k = 1; k <= last; ++k) {
        const EnvelopePoint& point = base.points[static_cast<std::size_t>(k)];
        if (point.tick >= length - 1) break;
        push(point.tick, point.value);
      }
    }
    const std::size_t baseIndex = static_cast<std::size_t>(baseNumber - 1);
    const double baseReleaseSeconds =
        baseIndex < instrumentReleaseSeconds_.size() ? instrumentReleaseSeconds_[baseIndex] : 0.0;
    const int releaseTicks =
        (baseReleaseSeconds > 0.0 && baseReleaseSeconds < 30.0)
            ? envelopeTickFor(baseReleaseSeconds, report_.initialTempo)
            : 0;
    const int heldAtEnd =
        length > 1 ? heldEnvelopeValue(base, length - 1) : heldEnvelopeValue(base, 0);
    if (length > 1) push(length - 1, heldAtEnd);
    if (releaseTicks > 0 && heldAtEnd > 0) {
      // CAPCOM V3's KEY-OFF IS A GAIN RELEASE, NOT A CUT. A self-terminating source row
      // (sustain rate > 0) only fades to silence while the key stays down; when the note
      // ends first, the driver switches to GAIN and the sound releases over its own
      // `$1D`/default rate. The short copy therefore follows the held shape to the note
      // end and then runs the source release tail instead of dropping to zero at the end.
      push(length, heldAtEnd);
      push(length + releaseTicks, 0);
    } else {
      push(length, 0);  // the cut: silent from the note's own end tick
    }
    env.pointCount = node;
    variant.volumeEnvelope = env;
    std::string name = variant.name;
    if (name.size() > 19) name.resize(19);  // the 26-byte field keeps room for " short"
    variant.name = name + " short";

    instruments_.push_back(std::move(variant));
    instrumentEffectiveAdsr_.push_back(
        baseIndex < instrumentEffectiveAdsr_.size() ? instrumentEffectiveAdsr_[baseIndex]
                                                    : std::array<std::uint8_t, 8>{});
    instrumentFromModelEnvelopes_.push_back(
        baseIndex < instrumentFromModelEnvelopes_.size() ? instrumentFromModelEnvelopes_[baseIndex]
                                                         : static_cast<std::uint8_t>(0));
    instrumentReleaseSeconds_.push_back(0.0);  // a short copy ends itself; it never asks for a release
    instrumentSelfEnds_.push_back(0);
    const int number = static_cast<int>(instruments_.size());
    shortVariants_.emplace(key, number);
    ++tally_.shortInstruments;
    return number;
  }

  [[nodiscard]] std::size_t resolveArticulation(std::int32_t program) const noexcept {
    return bank_.articulationForProgram(program, sequence_.id);
  }

  [[nodiscard]] std::array<std::uint8_t, 8> baseAdsrFieldsForProgram(int program) const noexcept {
    const std::size_t artIdx = resolveArticulation(program);
    if (artIdx >= bank_.articulations.size()) return {};
    const play::AkaoArticulation& art = bank_.articulations[artIdx];
    bool anyField = false;
    for (std::uint8_t b : art.adsrFields) {
      if (b != 0) {
        anyField = true;
        break;
      }
    }
    return anyField ? art.adsrFields : play::fieldsFromRegister(art.adsr);
  }

  int noAttackInstrumentFor(int baseNumber, std::size_t articulation) {
    if (baseNumber < 1 || static_cast<std::size_t>(baseNumber) > instruments_.size()) return baseNumber;
    if (articulation >= bank_.articulations.size()) return baseNumber;
    const auto key = std::make_pair(baseNumber, articulation);
    if (const auto found = noAttackInstruments_.find(key); found != noAttackInstruments_.end()) {
      return found->second;
    }

    int baseSampleNumber = 0;
    if (articulation < articulationToSample_.size() && articulationToSample_[articulation] > 0) {
      baseSampleNumber = articulationToSample_[articulation];
    } else {
      const Instrument& baseInst = instruments_[static_cast<std::size_t>(baseNumber - 1)];
      for (int s : baseInst.keyboardSample) {
        if (s > 0) {
          baseSampleNumber = s;
          break;
        }
      }
    }
    if (baseSampleNumber < 1 || static_cast<std::size_t>(baseSampleNumber) > samples_.size()) {
      return baseNumber;
    }

    std::uint32_t trimFrames = 0;
    {
      const Sample& baseSample = samples_[static_cast<std::size_t>(baseSampleNumber - 1)];
      if (baseSample.looped && baseSample.loopBegin > 0 &&
          baseSample.loopBegin < baseSample.pcm.size()) {
        trimFrames = baseSample.loopBegin;
      } else if (bank_.articulations[articulation].spuLoop >
                 bank_.articulations[articulation].spuStart) {
        const std::uint32_t loopBytes =
            bank_.articulations[articulation].spuLoop - bank_.articulations[articulation].spuStart;
        trimFrames = (loopBytes / chip::spu::kBlockBytes) * chip::spu::kSamplesPerBlock;
      }
      if (trimFrames == 0 || trimFrames >= baseSample.pcm.size()) return baseNumber;
    }

    int trimmedSampleNumber = 0;
    const auto sampleKey = std::make_pair(baseSampleNumber, trimFrames);
    if (const auto foundSample = noAttackSamples_.find(sampleKey);
        foundSample != noAttackSamples_.end()) {
      trimmedSampleNumber = foundSample->second;
    } else {
      if (samples_.size() >= std::min<std::size_t>(options_.maxSamples, 255)) return baseNumber;
      Sample trimmed = samples_[static_cast<std::size_t>(baseSampleNumber - 1)];
      trimmed.pcm.assign(trimmed.pcm.begin() + static_cast<std::ptrdiff_t>(trimFrames),
                         trimmed.pcm.end());
      trimmed.lengthFrames = static_cast<std::uint32_t>(trimmed.pcm.size());
      if (trimmed.looped) {
        trimmed.loopBegin = trimmed.loopBegin > trimFrames ? trimmed.loopBegin - trimFrames : 0;
        trimmed.loopEnd =
            trimmed.loopEnd > trimFrames ? trimmed.loopEnd - trimFrames : trimmed.lengthFrames;
        if (trimmed.loopEnd <= trimmed.loopBegin) {
          trimmed.looped = false;
          trimmed.loopBegin = 0;
          trimmed.loopEnd = 0;
        }
      }
      if (trimmed.sustainLooped) {
        trimmed.sustainBegin =
            trimmed.sustainBegin > trimFrames ? trimmed.sustainBegin - trimFrames : 0;
        trimmed.sustainEnd = trimmed.sustainEnd > trimFrames
                                 ? trimmed.sustainEnd - trimFrames
                                 : trimmed.lengthFrames;
        if (trimmed.sustainEnd <= trimmed.sustainBegin) {
          trimmed.sustainLooped = false;
          trimmed.sustainBegin = 0;
          trimmed.sustainEnd = 0;
        }
      }
      std::string sname = trimmed.name;
      if (sname.size() > 16) sname.resize(16);
      trimmed.name = sname + " (no atk)";
      const bool baseUngated =
          static_cast<std::size_t>(baseSampleNumber - 1) < sampleUngatedOneShot_.size() &&
          sampleUngatedOneShot_[static_cast<std::size_t>(baseSampleNumber - 1)];
      sampleUngatedOneShot_.push_back(baseUngated);
      samples_.push_back(std::move(trimmed));
      trimmedSampleNumber = static_cast<int>(samples_.size());
      noAttackSamples_.emplace(sampleKey, trimmedSampleNumber);
    }

    if (instruments_.size() >= std::min<std::size_t>(options_.maxInstruments, 255)) return baseNumber;
    Instrument variant = instruments_[static_cast<std::size_t>(baseNumber - 1)];
    for (int& s : variant.keyboardSample) {
      if (s == baseSampleNumber) s = trimmedSampleNumber;
    }
    std::string iname = variant.name;
    if (iname.size() > 16) iname.resize(16);
    variant.name = iname + " (no atk)";
    const double releaseSec =
        static_cast<std::size_t>(baseNumber - 1) < instrumentReleaseSeconds_.size()
            ? instrumentReleaseSeconds_[static_cast<std::size_t>(baseNumber - 1)]
            : kNoAdsrInformation;
    const char selfEnds =
        static_cast<std::size_t>(baseNumber - 1) < instrumentSelfEnds_.size()
            ? instrumentSelfEnds_[static_cast<std::size_t>(baseNumber - 1)]
            : static_cast<char>(0);
    instruments_.push_back(std::move(variant));
    const std::size_t baseIndex = static_cast<std::size_t>(baseNumber - 1);
    instrumentEffectiveAdsr_.push_back(
        baseIndex < instrumentEffectiveAdsr_.size() ? instrumentEffectiveAdsr_[baseIndex]
                                                    : std::array<std::uint8_t, 8>{});
    instrumentFromModelEnvelopes_.push_back(
        baseIndex < instrumentFromModelEnvelopes_.size() ? instrumentFromModelEnvelopes_[baseIndex]
                                                         : static_cast<std::uint8_t>(0));
    instrumentReleaseSeconds_.push_back(releaseSec);
    instrumentSelfEnds_.push_back(selfEnds);
    const int number = static_cast<int>(instruments_.size());
    noAttackInstruments_.emplace(key, number);
    ++tally_.noAttackVariants;
    return number;
  }

  // ---- the hub's envelope, for a target bank that cannot state one --------------------------------
  //
  // A GAMECUBE / WII PS1 FALLBACK BAKE APPLIES A TRANSPARENT ENVELOPE TO EVERY SAMPLE, on purpose, and says so:
  // "the PS1 fallback bake cannot carry the JAS envelope ... the GC DSP engine reads the import's hub ADSR lane
  // instead" (docs/194 §194.11). The hub HAS that lane — the GC import fits the bank's volume oscillator to
  // attack/decay/sustain/release — so a foreign writer that reads only the bank gets attack-instant,
  // hold-at-full, shortest-release instruments, which is not what the song sounds like.
  //
  // THE LANE IS TAKEN AT THE TICK THE PROGRAM TAKES EFFECT, which is where the projection puts it
  // (`akao_projection` seeds a lane per ProgramChange from the articulation, and the GC/Wii import projects the
  // JAS oscillator there). The FIRST program use wins: one IT instrument carries one envelope, and a program
  // whose lane changes mid-song is a real limitation of the format, named in the report rather than silently
  // taking the later value.
  [[nodiscard]] const std::array<std::uint8_t, 8>* hubEnvelopeForProgram(int program) {
    if (hub_ == nullptr || program < 0) return nullptr;
    if (!hubEnvelopesReady_) {
      hubEnvelopesReady_ = true;
      // THE HUB'S PROGRAM NUMBER AND THIS BANK'S ENTRY NUMBER ARE NOT THE SAME KEY. A GC document's hub names
      // its instruments by the SOURCE bank program (`gc:11:program190`), while the bank's grouping is indexed
      // by the document's SLOT; the bake publishes the same articulation under both spellings, so a hub program
      // is resolved through the bank's program map to the articulation it selects and then to the grouping
      // entry that owns that articulation. The result is stored under BOTH keys, so a caller may ask by either.
      std::map<std::size_t, std::size_t> articulationToEntry;
      for (std::size_t entry = 0; entry < bank_.instrumentLayout.size(); ++entry) {
        for (const config::BankRegionLayout& region : bank_.instrumentLayout[entry].regions) {
          if (region.articulation >= 0) {
            articulationToEntry.emplace(static_cast<std::size_t>(region.articulation), entry);
          }
        }
      }
      for (const hub::HubTrack& track : hub_->tracks) {
        for (const hub::HubProgramChange& change : track.programs) {
          if (change.program < 0) continue;
          if (hubEnvelopes_.count(change.program) == 0) {
            const hub::HubAdsrLane lane = hub::envelopeLaneInForce(track.envelopes, change.tick);
            hubEnvelopes_.emplace(change.program, hub::psxAdsrFromHubEnvelope(lane));
            hubLanes_.emplace(change.program, lane);
          } else {
            // ONE TRACKER INSTRUMENT CARRIES ONE ENVELOPE. A program played through a DIFFERENT lane later keeps the
            // lane it had at first use; the count says how often a song asks for the impossible, so the limitation is
            // a measured fact rather than a silent assumption. MEASURED 2026-12-01 over this corpus (Twilight
            // Princess `shop04.bms`: 4 programs; Ocarina of Time `Hyrule Field`: 10 programs): 0 programs change
            // their lane, because a JAS volume oscillator and an AKAO articulation are per INSTRUMENT. The count is
            // here for the source that does change it.
            const std::array<std::uint8_t, 8> lane =
                hub::psxAdsrFromHubEnvelope(hub::envelopeLaneInForce(track.envelopes, change.tick));
            if (lane != hubEnvelopes_[change.program]) ++tally_.hubEnvelopeChanged;
          }
          // ... and the same lane under the grouping entry that owns the articulation the program selects.
          const bool mapped = static_cast<std::size_t>(change.program) < bank_.programMap.size() &&
                              bank_.programMap[static_cast<std::size_t>(change.program)] >= 0;
          if (!mapped) continue;
          const std::size_t resolved = resolveArticulation(change.program);
          const auto owner = articulationToEntry.find(resolved);
          if (owner == articulationToEntry.end()) continue;
          const int entry = static_cast<int>(owner->second);
          if (hubEnvelopes_.count(entry) != 0) continue;
          const hub::HubAdsrLane lane = hub::envelopeLaneInForce(track.envelopes, change.tick);
          hubEnvelopes_.emplace(entry, hub::psxAdsrFromHubEnvelope(lane));
          hubLanes_.emplace(entry, lane);
        }
      }
    }
    const auto found = hubEnvelopes_.find(program);
    if (!hubReported_) {
      hubReported_ = true;
      std::size_t changes = 0;
      std::size_t lanes = 0;
      if (hub_ != nullptr) {
        for (const hub::HubTrack& track : hub_->tracks) {
          changes += track.programs.size();
          lanes += track.envelopes.size();
        }
      }
      report_.diagnostics.push_back(
          std::string("envelopes: the session hub ") +
          (hub_ == nullptr ? "was NOT supplied" : "supplied") + " (" +
          std::to_string(hub_ != nullptr ? hub_->tracks.size() : 0) + " track(s), " + std::to_string(changes) +
          " program change(s), " + std::to_string(lanes) + " ADSR lane(s)); " +
          std::to_string(hubEnvelopes_.size()) + " program/entry key(s) resolved to a lane");
    }
    return found != hubEnvelopes_.end() ? &found->second : nullptr;
  }

  // The ADSR fields an articulation actually contributes: its own stated register when it has one, else the
  // register decoded from the SPU envelope. `applyEnvelopeFor` returns this so the writer can compare a note's
  // track register against the instrument it is really playing.
  [[nodiscard]] static std::array<std::uint8_t, 8> effectiveAdsrFieldsForArticulation(
      const play::AkaoArticulation* articulation) noexcept {
    if (articulation == nullptr) return {};
    bool anyField = false;
    for (std::uint8_t b : articulation->adsrFields) {
      if (b != 0) {
        anyField = true;
        break;
      }
    }
    return anyField ? articulation->adsrFields : play::fieldsFromRegister(articulation->adsr);
  }

  // THE ONE PLACE THAT DECIDES WHICH ENVELOPE AN INSTRUMENT GETS. The bank's articulation is the source of
  // truth whenever it states anything; the hub's lane answers only for the transparent pair a bake writes, and
  // the count is reported so a module cannot take a converted envelope without saying so.
  [[nodiscard]] std::array<std::uint8_t, 8> applyEnvelopeFor(Instrument& instrument,
                                                            const play::AkaoArticulation* articulation,
                                                            int program) {
    const std::array<std::uint8_t, 8> applied = effectiveAdsrFieldsForArticulation(articulation);
    // Baked YM2612 / phase-mimic tracker volume envelope carried on SourcePcm takes priority
    // so IT exports reproduce exact exponential DR/SR decay curves instead of quantized SPU ADSR.
    std::size_t artIndex = bank_.articulations.size();
    if (articulation != nullptr && !bank_.articulations.empty()) {
      const play::AkaoArticulation* base = bank_.articulations.data();
      if (articulation >= base && articulation < base + bank_.articulations.size()) {
        artIndex = static_cast<std::size_t>(articulation - base);
      }
    }
    if (artIndex >= bank_.articulations.size() && program >= 0) {
      artIndex = bank_.articulationForProgram(program);
    }
    if (artIndex < bank_.sourcePcm.size()) {
      const auto& srcEnv = bank_.sourcePcm[artIndex].volumeEnvelope;
      if (srcEnv.enabled && srcEnv.points.size() >= 2u) {
        const double tempoScale =
            (report_.initialTempo > 0 ? static_cast<double>(report_.initialTempo) : 125.0) / 125.0;
        Envelope& env = instrument.volumeEnvelope;
        env.kind = EnvelopeKind::Volume;
        env.enabled = true;
        env.loopEnabled = srcEnv.loop;
        env.sustainEnabled = srcEnv.sustain;
        env.carry = false;
        env.filter = false;
        const std::size_t count = std::min<std::size_t>(srcEnv.points.size(), env.points.size());
        int prevTick = -1;
        for (std::size_t p = 0; p < count; ++p) {
          int tick = clampInt(static_cast<int>(std::lround(srcEnv.points[p].tick * tempoScale)),
                              0, kMaxEnvelopeTick);
          if (p > 0 && tick <= prevTick) tick = std::min(kMaxEnvelopeTick, prevTick + 1);
          prevTick = tick;
          env.points[p] = EnvelopePoint{tick, clampInt(srcEnv.points[p].value, 0, 64)};
        }
        env.pointCount = static_cast<int>(count);
        const int maxIdx = std::max(0, env.pointCount - 1);
        env.loopBegin = env.loopEnabled ? clampInt(srcEnv.loopBegin, 0, maxIdx) : 0;
        env.loopEnd = env.loopEnabled ? clampInt(srcEnv.loopEnd, env.loopBegin, maxIdx) : 0;
        env.sustainBegin = env.sustainEnabled ? clampInt(srcEnv.sustainBegin, 0, maxIdx) : 0;
        env.sustainEnd = env.sustainEnabled ? clampInt(srcEnv.sustainEnd, env.sustainBegin, maxIdx) : 0;
        const bool selfEnding = !env.sustainEnabled && !env.loopEnabled &&
                                env.points[static_cast<std::size_t>(maxIdx)].value == 0;
        instrument.fadeOut = 128;
        if (env.sustainEnabled && articulation != nullptr) {
          const AdsrShape shape = simulateAdsr(articulation->adsr);
          instrumentReleaseSeconds_.push_back(shape.releaseSeconds);
        } else {
          instrumentReleaseSeconds_.push_back(kNoAdsrInformation);
        }
        instrumentSelfEnds_.push_back(selfEnding ? 1 : 0);
        if (selfEnding) ++tally_.heldFadeInstruments;
        return applied;
      }
    }
    // CAPCOM V3 (MEGA MAN X/X2/X3): THE BANK ROW IS ONLY HALF THE ENVELOPE. The row's
    // ADSR1/ADSR2 bytes drive attack/decay/sustain, but the DRIVER switches the voice to GAIN
    // when the key lifts (`$1D` release rate, else boot GAIN $B8 = rate 24, ~553 ms), and its
    // `$1D` commands change that rate mid-song. The hub's envelope lanes already combine the
    // S-DSP ADSR simulation with that GAIN key-off release (source_byte_projection's
    // `upsertCapcomEnvelope`/`upsertReleaseLane`). Reading only `adsrFields` here gave every
    // Capcom instrument the PS1 round-trip's 7.94 ms release: snare/drum hits were cut to a
    // click and sustained notes lost their tails in the exported module.
    const bool capcomSdspEnvelope =
        hub_ != nullptr && articulation != nullptr &&
        (articulation->driverAdsr1 != 0 || articulation->driverGain != 0) &&
        (hub_->provenance.sourceDriver == "mmx1" || hub_->provenance.sourceDriver == "mmx2" ||
         hub_->provenance.sourceDriver == "konamisnes" ||
         hub_->provenance.sourceDriver == "konaminspc");
    if (capcomSdspEnvelope) {
      if (const std::array<std::uint8_t, 8>* hubFields = hubEnvelopeForProgram(program);
          hubFields != nullptr) {
        double hubReleaseSeconds = -1.0;
        if (const auto lane = hubLanes_.find(program); lane != hubLanes_.end()) {
          hubReleaseSeconds = lane->second.releaseSeconds;
        }
        play::AkaoArticulation overridden = *articulation;
        overridden.adsrFields = *hubFields;
        overridden.adsr = play::adsrFromFields(overridden.adsrFields.data());
        applyAdsrEnvelope(instrument, &overridden, hubReleaseSeconds);
        ++tally_.hubEnvelopes;
        hubEnvelopePrograms_.insert(program);
        return *hubFields;
      }
    }
    if (articulation != nullptr) {
      const std::array<std::uint8_t, 8>& fields = articulation->adsrFields;
      // The bake's own transparent pair (gc_bake_to_psx.cpp's `kTransparentAdsr`): instant attack, decay that
      // cannot run (sustain level 1.0), a frozen sustain and the fastest release. A register that says "no
      // shaping" is exactly the one the hub can improve on.
      const bool transparent = fields[0] == 1 && fields[1] == 15 && fields[2] == 15 && fields[3] == 127 &&
                               fields[4] == 0 && fields[6] == 0;
      if (transparent) {
        ++tally_.transparentBankEnvelopes;
        if (const std::array<std::uint8_t, 8>* hubFields = hubEnvelopeForProgram(program);
            hubFields != nullptr) {
          double hubReleaseSeconds = -1.0;
          if (const auto lane = hubLanes_.find(program); lane != hubLanes_.end()) {
            hubReleaseSeconds = lane->second.releaseSeconds;
          }
          play::AkaoArticulation overridden = *articulation;
          overridden.adsrFields = *hubFields;
          overridden.adsr = play::adsrFromFields(overridden.adsrFields.data());
          applyAdsrEnvelope(instrument, &overridden, hubReleaseSeconds);
          ++tally_.hubEnvelopes;
          hubEnvelopePrograms_.insert(program);
          return *hubFields;
        }
      }
    }
    applyAdsrEnvelope(instrument, articulation);
    return applied;
  }

  // ---- THE SEQUENCE'S OWN ENVELOPE: one instrument variant per distinct track register ------------
  //
  // AKAO patches ONE field of the track's envelope register per command (0xAD attack rate, 0xAE decay, 0xAF
  // sustain level, 0xB1 sustain rate, 0xB2 release, and the three mode bytes), so the shape a note sounds through
  // is the bank row's envelope with the track's overrides on top. A tracker instrument carries one envelope, so
  // the faithful spelling is a COPY of the instrument whose envelope is the overridden register — the same
  // technique `shortInstrumentFor` uses, cached per (base instrument, register) pair so a song with two or three
  // override states does not flood the instrument list.
  static constexpr std::size_t kMaxEnvelopeVariants = 64;

  int envelopeVariantFor(int baseNumber, const std::array<std::uint8_t, 8>& fields) {
    if (baseNumber < 1 || static_cast<std::size_t>(baseNumber) > instruments_.size()) return baseNumber;
    const auto key = std::make_pair(baseNumber, fields);
    if (const auto found = envelopeVariants_.find(key); found != envelopeVariants_.end()) return found->second;
    if (envelopeVariants_.size() >= kMaxEnvelopeVariants) {
      ++tally_.envelopeVariantCapped;
      return baseNumber;
    }
    if (instruments_.size() >= std::min<std::size_t>(options_.maxInstruments, 255)) {
      ++tally_.envelopeVariantCapped;
      return baseNumber;
    }
    Instrument variant = instruments_[static_cast<std::size_t>(baseNumber - 1)];  // a copy: push may move
    play::AkaoArticulation articulation;
    articulation.adsrFields = fields;
    articulation.adsr = play::adsrFromFields(fields.data());
    applyAdsrEnvelope(variant, &articulation);
    std::string name = variant.name;
    if (name.size() > 19) name.resize(19);
    variant.name = name + " env";
    instruments_.push_back(std::move(variant));
    instrumentEffectiveAdsr_.push_back(fields);
    instrumentFromModelEnvelopes_.push_back(0);
    const int number = static_cast<int>(instruments_.size());
    envelopeVariants_.emplace(key, number);
    ++tally_.envelopeVariants;
    return number;
  }

  void applyAdsrEnvelope(Instrument& instrument, const play::AkaoArticulation* articulation,
                         double releaseSecondsOverride = -1.0) {
    instrument.fadeOut = 128;
    if (articulation == nullptr) {
      // Keep the release vector aligned with the written instrument numbers; no ADSR known means the
      // end policy releases (the no-information rule below).
      instrumentReleaseSeconds_.push_back(kNoAdsrInformation);
      instrumentSelfEnds_.push_back(0);
      return;
    }
    const AdsrShape shape = simulateAdsr(articulation->adsr);
    // THE NO-INFORMATION REGISTER (the user's 2026-11-07 report: "longer notes are being intentionally
    // cut when notes are not ending"). An all-zero ADSR register — IT and N-SPC imports whose banks
    // carry no SPU envelope data — says NOTHING about the release: reading it as "fast release, cut"
    // chopped every sustained note of such songs. No information means the end policy releases, which
    // is also the faithful round-trip (the source's own `===` ends are what the model's lengths encode;
    // genuine hard cuts arrive as the instant-release class and stay cuts). A real driver register is
    // never all-zero, so FF4-7's fast releases still cut.
    const chip::spu::EnvelopeRegister& reg = articulation->adsr;
    const bool noInformation =
        reg.attackShift == 0 && reg.attackStep == 0 && !reg.attackExponential &&
        reg.decayShift == 0 && reg.sustainLevel == 0 && !reg.sustainExponential &&
        !reg.sustainDecreasing && reg.sustainShift == 0 && reg.sustainStep == 0 &&
        !reg.releaseExponential && reg.releaseShift == 0;
    instrumentReleaseSeconds_.push_back(
        noInformation || shape.attackOrDecayIncomplete
            ? kNoAdsrInformation
            : (releaseSecondsOverride >= 0.0 ? releaseSecondsOverride : shape.releaseSeconds));
    if (shape.attackOrDecayIncomplete) {
      instrumentSelfEnds_.push_back(0);
      return;  // a frozen register: the fadeout backstop is the answer
    }
    instrumentSelfEnds_.push_back(shape.selfTerminating ? 1 : 0);
    const int itTempo = report_.initialTempo;

    Envelope& env = instrument.volumeEnvelope;
    env.kind = EnvelopeKind::Volume;
    env.enabled = true;
    env.loopEnabled = false;
    env.sustainEnabled = false;
    env.carry = false;
    env.filter = false;
    env.loopBegin = 0;
    env.loopEnd = 0;
    env.sustainBegin = 0;
    env.sustainEnd = 0;
    int node = 0;
    // Node ticks must increase for a tracker to honour the shape; a zero-duration segment lands one tick
    // after its neighbour (1/50th of a second at the default tempo — inaudible next to the segment).
    const auto push = [&](int tick, int value) {
      if (node > 0 && tick <= env.points[static_cast<std::size_t>(node - 1)].tick) {
        tick = env.points[static_cast<std::size_t>(node - 1)].tick + 1;
      }
      env.points[static_cast<std::size_t>(node)] = EnvelopePoint{tick, clampInt(value, 0, 64)};
      ++node;
    };

    const int attackTick = envelopeTickFor(shape.attackSeconds, itTempo);
    const auto valueOf = [](int raw) {
      return clampInt(static_cast<int>(std::lround(raw / 32768.0 * 64.0)), 0, 64);
    };
    if (attackTick > 0) {
      push(0, 0);
      push(attackTick, 64);  // the SPU attack always climbs to the 0x7FFF ceiling
    } else {
      push(0, 64);  // an instantaneous attack starts at full level
    }
    const int attackEndIndex = node - 1;
    const int attackEndTick = env.points[static_cast<std::size_t>(attackEndIndex)].tick;
    const int decayTick = attackEndTick + envelopeTickFor(shape.decaySeconds, itTempo);

    // THE ENVELOPE'S SHAPE, AND THE ONE THING A TRACKER ENVELOPE CANNOT SAY.
    //
    // TWO SHAPES, decided by the SOURCE's own envelope (`simulateAdsr`):
    //
    //  * IT HOLDS: the sustain settles at a level and stays there until key-off. Written as attack → decay →
    //    a settle node → a sustain point there → the release tail. A `===` then releases exactly as the
    //    source's register does, so EVERY note end is a `===` (see the note-off pass).
    //
    //  * IT FADES WHILE HELD (a "self-terminating" sustain — piano/pluck rows, and Ocarina of Time's three
    //    plucked articulations): the source has already reached silence before the key lifts, so there is
    //    no level for a key-off to release FROM. Written as attack → decay → the fade to zero with NO
    //    sustain point. A tracker envelope has ONE sustain point, so it cannot express "release from
    //    wherever you are"; such a note is therefore ended by the writer's own per-length "short" copy
    //    (`shortInstrumentFor`), whose envelope follows the source's held curve and then reaches silence at
    //    the note's own end. That is the user's own tracking technique and it is the only spelling that
    //    keeps both the source's decay AND the note's length.
    {
      int sustainIndex = attackEndIndex;
      const int decayTargetValue = valueOf(shape.decayTargetRaw);
      if (decayTargetValue != 64) {
        push(decayTick, decayTargetValue);
        sustainIndex = node - 1;
      }
      if (shape.selfTerminating) {
        // The source's own fade to silence, in the same places, with no sustain point. The note-end pass
        // gives these instruments a per-length copy; the fade is what a note held to the end of the piece
        // sounds like.
        push(env.points[static_cast<std::size_t>(sustainIndex)].tick +
                 envelopeTickFor(shape.settleSeconds, itTempo),
             0);
        ++tally_.heldFadeInstruments;
      } else {
        const int holdValue = valueOf(shape.holdLevelRaw);
        if (holdValue != decayTargetValue) {
          push(env.points[static_cast<std::size_t>(sustainIndex)].tick +
                   envelopeTickFor(shape.settleSeconds, itTempo),
               holdValue);
          sustainIndex = node - 1;
        }
        env.sustainEnabled = true;
        env.sustainBegin = sustainIndex;
        env.sustainEnd = sustainIndex;
        // The tail: from the sustained level to silence, over the source's own release time.
        push(env.points[static_cast<std::size_t>(sustainIndex)].tick +
                 envelopeTickFor(shape.releaseSeconds, itTempo),
             0);
      }
    }
    env.pointCount = node;
  }

  // ---- patterns: one placement pass over the expanded timeline ---------------------------------
  void buildPatterns() {
    trackCount_ = std::min<std::size_t>(timeline_.tracks.size(), static_cast<std::size_t>(kMaxChannels));
    if (timeline_.tracks.size() > static_cast<std::size_t>(kMaxChannels)) {
      report_.diagnostics.push_back(
          std::to_string(timeline_.tracks.size() - static_cast<std::size_t>(kMaxChannels)) +
          " track(s) dropped: IT has 64 pattern channels");
    }
    if (trackCount_ == 0) {
      Pattern empty;
      empty.present = false;
      empty.rows = kDefaultRows;
      empty.channels = 0;
      module_.patterns.push_back(std::move(empty));
      return;
    }

    grid_.assign(static_cast<std::size_t>(timing_.totalRows) * trackCount_, Cell{});

    // vXX + Dxy VS Mxx. A single-lane SPC driver holds the track level per channel, and when the song states
    // no per-note velocity and no DYNAMIC 0xA3, that level belongs in the note's own volume column, where an
    // 0xA9 fade can be a Dxy slide rather than a persistent channel volume. A tick-0 0xA3 that never changes
    // is a static master volume: it still scales the note's own volume column, so it does not force Mxx.
    // Every other source keeps Mxx (FF7 One-Winged Angel, SMRPG/SD3, Lufia with velocities, N-SPC, N64,
    // GC/Wii, FFX, IT round-trips).
    bool hasPerNoteVelocity = false;
    bool hasDynamicChannelVolume = false;
    for (std::size_t t = 0; t < trackCount_; ++t) {
      const std::int32_t loopEnd = t < trackLoopEnd_.size() ? trackLoopEnd_[t] : -1;
      const bool hasCountedLoop = t < trackCountedLoops_.size() && trackCountedLoops_[t] > 0;
      const bool onePassFromModel = loopEnd >= 0 && !hasCountedLoop && t < sequence_.tracks.size();
      const std::vector<Event>& events =
          onePassFromModel ? sequence_.tracks[t].events : timeline_.tracks[t].events;
      int firstVol = -1;
      for (const Event& event : events) {
        if (event.category == Category::Note) {
          if (event.velocity > 0 && event.velocity < 127) hasPerNoteVelocity = true;
          if (!hasPerNoteVelocity && velocities_ != nullptr &&
              velocities_->get(static_cast<std::uint8_t>(t), event.offset) !=
                  edit::NoteVelocities::kDefault) {
            hasPerNoteVelocity = true;
          }
        }
        if (event.opcode == 0xA3) {
          const int val = event.operand & 0x7F;
          if (firstVol < 0) {
            firstVol = val;
          } else if (val != firstVol) {
            hasDynamicChannelVolume = true;
          }
        }
      }
    }
    bool isSingleLaneSnes = false;
    if (hub_ != nullptr) {
      const std::string& src = hub_->provenance.sourceDriver;
      isSingleLaneSnes = src == "ff4" || src == "ff5" || src == "ff6" || src == "ct" ||
                         src == "rd" || src == "sd2" || src == "bsgame";
    }
    useChannelVolumeMode_ =
        !(isSingleLaneSnes && !hasPerNoteVelocity && !hasDynamicChannelVolume &&
          !sequence_.itNoteCutMarkers);

    std::vector<PendingNote> pendingNotes;
    std::vector<TrackState> states(trackCount_);

    // Pass A: the note-off class hints. An instantaneous 0xB2 release at a tick is how `it_import` bakes a
    // `^^^` cut, so the writer emits 254 there rather than 255. It never invents 253: a fade is a baked
    // volume ramp in the model, and the terminal event is a normal note off.
    //
    // THIS READ IS GATED ON THE MODEL'S OWN PROVENANCE (akao_seq.h's `itNoteCutMarkers`). A `0xB2` from any
    // other source is the SOURCE DRIVER'S release-rate command, and its operand is that driver's register
    // value: on the N64 the same byte is `adsrDecayIndex`, where 0 is "hold for ever" and 1 is a 22-second
    // release. Treating it as a cut truncated 72 notes of an Ocarina of Time song, 7,744 of a Super Mario RPG
    // one and 760 of a Twilight Princess one (measured 2026-12-01) — the instrument's own envelope said what
    // the end should sound like, and this pass overrode it.
    if (sequence_.itNoteCutMarkers) {
      for (std::size_t t = 0; t < trackCount_; ++t) {
        for (const Event& event : timeline_.tracks[t].events) {
          if (event.opcode == 0xB2 && event.raw[0] <= 1) states[t].instantReleaseTicks.push_back(event.tick);
        }
      }
    }
    const auto hasInstantReleaseNear = [&states](std::size_t t, std::int32_t tick) {
      for (const std::int32_t candidate : states[t].instantReleaseTicks) {
        if (candidate >= tick - 2 && candidate <= tick + 2) return true;
      }
      return false;
    };

    for (std::size_t t = 0; t < trackCount_; ++t) {
      TrackState& track = states[t];
      const std::int32_t loopEnd = t < trackLoopEnd_.size() ? trackLoopEnd_[t] : -1;
      const bool hasCountedLoop = t < trackCountedLoops_.size() && trackCountedLoops_[t] > 0;
      // ONE PASS FOR A LOOPING TRACK. `buildExpandedTimeline` pads an infinite track to the song's longest
      // track by repeating its body — including one repeat starting AT the LoopAgain tick, which lands a
      // duplicate of the body's first event exactly on the loop end (measured: one extra note at tick 3744 on
      // six tracks of ff6_troian, and the same +6 on smw_airship). A written module must carry the body once;
      // `Bxx` performs the repeat. So a looping track with no counted loop inside it is walked from the MODEL
      // events, which are already one pass, and stops at its own LoopAgain tick (inclusive — a note written on
      // that row still sounds before the jump). A track that also carries a counted `0xC9` loop needs the
      // expansion, and is cut one tick before its loop end instead (reported).
      const bool onePassFromModel = loopEnd >= 0 && !hasCountedLoop && t < sequence_.tracks.size();
      const std::vector<Event>& events =
          onePassFromModel ? sequence_.tracks[t].events : timeline_.tracks[t].events;
      std::int32_t trackLimit = timing_.lastTick;
      if (loopEnd >= 0) {
        trackLimit = onePassFromModel ? loopEnd : std::min(timing_.lastTick, loopEnd - 1);
        if (trackLimit < 0) trackLimit = 0;
      }
      for (std::size_t i = 0; i < events.size(); ++i) {
        const Event& event = events[i];
        if (event.tick > trackLimit) {
          ++tally_.droppedAfterEnd;
          break;  // both event sources are tick-ordered per track
        }
        switch (event.opcode) {
          case 0xA1:  // ProgramChange
            track.program = event.operand & 0xFF;
            track.noAttack = false;
            track.adsrKnown = false;
            break;
          case 0xF2:  // ProgramChangeNoAttack
            track.program = event.operand & 0xFF;
            track.noAttack = true;
            track.adsrKnown = false;
            break;
          case 0xEC: {  // DrumOn: the track's notes become the kit's drum-key articulations
            const auto rel = static_cast<std::int16_t>(event.raw[0] | (event.raw[1] << 8));
            const std::uint32_t target =
                static_cast<std::uint32_t>(static_cast<std::int64_t>(event.offset) + 3 + rel);
            track.drumKit = -1;
            for (std::size_t k = 0; k < sequence_.drumKits.size(); ++k) {
              if (sequence_.drumKits[k].target == target) {
                track.drumKit = static_cast<int>(k);
                break;
              }
            }
            break;
          }
          case 0xED:  // DrumOff: back to the melodic program
            track.drumKit = -1;
            break;
          case 0xF4:  // OverlayVoiceOn: the primary program is what this writer can carry
            track.program = event.raw[0];
            track.noAttack = false;
            track.adsrKnown = false;
            tally(tally_.droppedControl, "overlay voice (0xF4-F7: second voice / balance)");
            break;
          case 0xA3:  // Volume
            track.volume = event.operand & 0x7F;
            if (useChannelVolumeMode_) {
              queueChannelVolume(t, track.volume, event.tick);
            }
            break;
          case 0xA8:  // Expression
            track.expression = event.operand & 0x7F;
            track.expressionPoints[event.tick] = track.expression;
            {
              // Expression rides IT's volume column (`vXX`, combined with the note's velocity; `Mxx` is reserved
              // for 0xA3 channel volume changes). On a row that starts a note, `placeNote` writes the onset
              // level; mid-note changes write `vXX` on the row they happen while the note is still sounding.
              const int row = rowForPlacement(event.tick);
              bool noteOnRow = false;
              for (const Event& other : events) {
                if (other.tick < event.tick) continue;
                if (other.tick > event.tick) break;
                if (other.category == Category::Note && other.key >= 0) {
                  noteOnRow = true;
                  break;
                }
              }
              if (!noteOnRow && event.tick < track.activeNoteEndTick && row >= 0 &&
                  row < timing_.totalRows) {
                const int level127 =
                    useChannelVolumeMode_
                        ? combinedLevel(track.activeNoteVelocity, track.expression)
                        : combinedLevel(track.volume, track.expression);
                const int itVol = levelToItVolume(level127);
                Cell& cell = grid_[cellIndex(t, row)];
                const bool hasNote = cell.note >= 0 && cell.note < kNoteCut;
                const bool canWriteVol =
                    !hasNote &&
                    (cell.volume == kNone || (cell.volume >= 0 && cell.volume <= 64));
                if (canWriteVol && itVol != track.lastWrittenVolume) {
                  cell.volume = static_cast<std::int16_t>(itVol);
                  track.lastWrittenVolume = itVol;
                }
              }
            }
            break;
          case 0xA9: {  // ExpressionFade: the Player's own step cues (player.cpp `case 0xA9`)
            // THE PLAYER'S LAW, as points: `steps = clamp(length, 1, 64)` cues at
            // tick + length*s/steps carrying start + (target-start)*s/steps, s = 1..steps. A note
            // inside the fade sounds at the latest cue at or before its own tick — NOT at the target.
            // The writer used to set `expression = target` here and write every later note at the
            // fade's END level (measured on Mako Reactor's KBass: a fade-in from 0 wrote volume 0 on
            // every note under it, so the bass went silent — the user's "weird volume on the KBass").
            const int length = event.raw[0] == 0 ? 256 : static_cast<int>(event.raw[0]);
            const int target = static_cast<int>(event.raw[1] & 0x7F);
            const int start = track.expression;
            const int steps = clampInt(length, 1, 64);
            for (int s = 1; s <= steps; ++s) {
              track.expressionPoints[event.tick + (length * s) / steps] =
                  start + (target - start) * s / steps;
            }
            placeVolumeFade(t, track, event.tick, length);
            track.expression = target;
            break;
          }
          case 0xA4: {  // PitchSlide: the model's bend — a signed semitone ramp over `length` ticks.
            const int length = event.raw[0] == 0 ? 256 : static_cast<int>(event.raw[0]);
            const int semitones = static_cast<int>(static_cast<std::int8_t>(event.raw[1]));
            if (semitones == 0 || length <= 0) break;

            // IT resets channel pitch on every new note-on, so a between-notes pitch-wheel reset
            // must not emit an orphan Exx/Fxx/GFF cell, and an active bend must stay inside the note.
            std::int32_t activeEnd = track.activeNoteEndTick;
            bool hasSameTickNoteAhead = false;
            if (activeEnd <= event.tick) {
              for (std::size_t j = i + 1; j < events.size() && events[j].tick == event.tick; ++j) {
                if (events[j].category == Category::Note && events[j].key >= 0) {
                  const std::int32_t audible = codec::akao::audibleTicksOfNote(events, j);
                  activeEnd = events[j].tick + std::max<std::int32_t>(audible, 1);
                  hasSameTickNoteAhead = true;
                  break;
                }
              }
            }
            if (activeEnd <= event.tick) break;

            const double scale = static_cast<double>(std::max(timing_.tickScale, 1));
            const double slideItTicks = static_cast<double>(std::max(length, 1)) / scale;
            const double targetUnitsPerItTick =
                std::fabs(static_cast<double>(semitones) * 64.0) / std::max(slideItTicks, 1e-6);

            // Instant onset pre-bend (e.g. grace-note pitch-wheel snap emitted at a note's own tick):
            // shift the onset key cleanly rather than burning Exx/Fxx or GFF at row 0 of the note.
            if (slideItTicks <= 1.0 && (hasSameTickNoteAhead || track.activeNoteTick == event.tick)) {
              if (hasSameTickNoteAhead) {
                if (track.pendingOnsetBendTick != event.tick) track.pendingOnsetBendSemitones = 0;
                track.pendingOnsetBendSemitones += semitones;
                track.pendingOnsetBendTick = event.tick;
                ++tally_.pitchBendRuns;
                break;
              }
              if (track.activeNoteKey >= 0 && track.activeNoteRow >= 0 &&
                  track.activeNoteRow < timing_.totalRows) {
                track.activeNoteKey = clampInt(track.activeNoteKey + semitones, 0, 127);
                const int shiftedIt = clampInt(itNoteForModelKey(track.activeNoteKey), kNoteMin, kNoteMax);
                grid_[cellIndex(t, track.activeNoteRow)].note = static_cast<std::int16_t>(shiftedIt);
                if (track.lastPendingIndex < pendingNotes.size() &&
                    pendingNotes[track.lastPendingIndex].row == track.activeNoteRow) {
                  pendingNotes[track.lastPendingIndex].key = shiftedIt;
                }
                ++tally_.pitchBendRuns;
                break;
              }
            }

            // Super-fast mid-note bend: an Exx/Fxx slide would either saturate or overshoot on the
            // remaining ticks of the row, so write a target note with NO instrument + `G FF` (or
            // volume-column `g9` when effect is taken) to snap smoothly and stop exact on target pitch.
            if (timing_.speed > 1 && track.activeNoteKey >= 0 &&
                (slideItTicks <= 1.5 || targetUnitsPerItTick > 4.0 * 0xDF)) {
              const int bendRow = timing_.rowFloorFor(event.tick);
              if (bendRow >= 0 && bendRow < timing_.totalRows &&
                  static_cast<std::int64_t>(bendRow) * timing_.rowTicks < activeEnd) {
                Cell& bendCell = grid_[cellIndex(t, bendRow)];
                if (bendCell.note == kNone) {
                  const int targetKey = clampInt(track.activeNoteKey + semitones, 0, 127);
                  const int targetItNote = clampInt(itNoteForModelKey(targetKey), kNoteMin, kNoteMax);
                  if (bendCell.effect == static_cast<std::int16_t>(kEffectPan) &&
                      bendCell.volume == kNone) {
                    const int volPan = clampInt((static_cast<int>(bendCell.param) * 64 + 127) / 255, 0, 64);
                    bendCell.volume = static_cast<std::int16_t>(128 + volPan);
                    bendCell.effect = kNone;
                    bendCell.param = 0;
                  }
                  bendCell.note = static_cast<std::int16_t>(targetItNote);
                  bendCell.instrument = kNone;
                  if (bendCell.effect == kNone ||
                      bendCell.effect == static_cast<std::int16_t>(kEffectGlide)) {
                    bendCell.effect = static_cast<std::int16_t>(kEffectGlide);
                    bendCell.param = 0xFF;
                  } else if (bendCell.volume == kNone) {
                    bendCell.volume = kVolumeColumnPortaFast;
                  } else {
                    ++tally_.bendsOverriddenEffects;
                    bendCell.effect = static_cast<std::int16_t>(kEffectGlide);
                    bendCell.param = 0xFF;
                  }
                  track.activeNoteKey = targetKey;
                  ++tally_.glideCells;
                  ++tally_.pitchBendRuns;
                  break;
                }
              }
            }

            // Normal multi-tick/multi-row bend: clamp Exx/Fxx parameter to 1..0xDF (0xE0..0xFF are
            // extra-fine/fine single-tick slides) and step by actual slide ticks per row.
            const bool up = semitones > 0;
            const std::uint8_t letter = up ? effectByte('F') : effectByte('E');
            const int param =
                clampInt(static_cast<int>(std::ceil(targetUnitsPerItTick / 4.0)), 1, 0xDF);
            const double actualUnitsPerItTick = 4.0 * param;
            const double spanItTicks = std::fabs(static_cast<double>(semitones) * 64.0) /
                                       actualUnitsPerItTick;
            const double slideTicksPerRow =
                static_cast<double>(std::max(timing_.speed - 1, 1));
            int placed = 0;
            double covered = 0.0;
            for (int row = timing_.rowFloorFor(event.tick); row < timing_.totalRows; ++row) {
              if (covered >= spanItTicks) break;
              if (static_cast<std::int64_t>(row) * timing_.rowTicks >= activeEnd) break;
              Cell& bendCell = grid_[cellIndex(t, row)];
              if (bendCell.effect != kNone && bendCell.effect != static_cast<std::int16_t>(letter)) {
                ++tally_.bendsOverriddenEffects;
              }
              bendCell.effect = static_cast<std::int16_t>(letter);
              bendCell.param = static_cast<std::uint8_t>(param);
              ++placed;
              covered += slideTicksPerRow;
            }
            if (placed > 0) {
              if (track.activeNoteKey >= 0) {
                track.activeNoteKey = clampInt(track.activeNoteKey + semitones, 0, 127);
              }
              ++tally_.pitchBendRuns;
            }
            break;
          }
          case 0xAA:  // Pan
            track.pan = event.operand & 0x7F;
            placePanCell(t, track.pan, event.tick);
            break;
          // THE TRACKER FILTER (docs/221). The import resolved the module's Zxx/SFx through the module's
          // MIDI macro configuration into these two model commands; the writer puts them back as Zxx under
          // the configuration it writes itself (SF0 = cutoff, Z80-ZFF = 1:1 resonance), so the numbers
          // round-trip without a unit conversion. The effect column is shared with every other command, so
          // a taken row moves the filter cell forward and says so in the tally.
          case akseq::codec::akao::kFilterCutoffOpcode:
            if (options_.filterCutoffKeyTracked) {
              // THE SOURCE'S CHANNEL VALUE, NOT A TRACKER VALUE (docs/220 §6d). Record it, then state the corner
              // for the note it applies to: a sweep while a note sounds belongs to that note; a value that
              // arrives between notes is written by the next note's own onset (`placeNote`), because a Zxx
              // written now would be resolved against the wrong key.
              track.filterCc34 = clampInt(event.operand, 0, 127);
              if (track.filterResonance > 0 && track.activeNoteKey >= 0 &&
                  event.tick < track.activeNoteEndTick) {
                placeKeyTrackedFilter(t, track, track.activeNoteKey, event.tick);
              }
            } else {
              placeFilterCell(t, /*cutoff=*/true, clampInt(event.operand, 0, 127), event.tick);
            }
            break;
          case akseq::codec::akao::kFilterResonanceOpcode:
            if (options_.filterCutoffKeyTracked) {
              // CC33 IS THE ENABLE AND THE AMOUNT (`n_cspctrl.c`: a voice filters only while its channel's
              // amount is non-zero). IT bypasses the filter only at cutoff 127 WITH resonance 0, so switching
              // the source's filter off has to open the corner or the module keeps filtering at the last one.
              track.filterResonance = clampInt(event.operand, 0, 127);
              placeFilterCell(t, /*cutoff=*/false, track.filterResonance, event.tick);
              if (track.filterResonance <= 0) {
                placeFilterBypass(t, track, event.tick);
              } else if (track.activeNoteKey >= 0 && event.tick < track.activeNoteEndTick) {
                placeKeyTrackedFilter(t, track, track.activeNoteKey, event.tick);
              }
            } else {
              placeFilterCell(t, /*cutoff=*/false, clampInt(event.operand, 0, 127), event.tick);
            }
            break;
          case akseq::codec::akao::kArpeggioOpcode: {
            if (track.arpeggioParam != 0 && track.arpeggioStartTick >= 0 &&
                event.tick > track.arpeggioStartTick) {
              track.arpeggioSegments.push_back(
                  {track.arpeggioStartTick, event.tick, track.arpeggioParam});
            }
            track.arpeggioParam = static_cast<std::uint8_t>(event.operand & 0xFF);
            track.arpeggioStartTick = (track.arpeggioParam != 0) ? event.tick : -1;
            break;
          }
          case 0xAB: {  // PanFade
            const int length = event.raw[0] == 0 ? 256 : static_cast<int>(event.raw[0]);
            const int target = static_cast<int>(event.raw[1] & 0x7F);
            placePanFade(t, event.tick, length, target, track.pan);
            track.pan = target;
            break;
          }
          // THE THREE LFO FAMILIES. The arm (0xB4/0xB8/0xBC) only records the delay/rate/shape in force —
          // the delay is per-note on the Player, so the CELLS belong to the notes, not to the arm; each
          // note while armed records one segment (placeNote), and the flush after the walk fills those
          // rows with U/R/Y. The depth events update the state (a later note's segment snapshots it). The
          // off (0xB6/0xBA/0xBE) truncates the open segment and ends the run with the depth-0 command —
          // the only way an importer (and IT's effect memory) learns the LFO stopped.
          case 0xB4:  // Vibrato: delay, rate, shape
            track.vibratoDelay = std::max<int>(event.raw[0], 0);
            if (event.raw[2] > 0) track.vibratoShape = event.raw[2];
            track.vibratoRate = event.raw[1];
            track.vibratoArmed = true;
            break;
          case 0xB5:  // Vibrato depth
            track.vibratoDepth = event.raw[0];
            break;
          case 0xB6: {  // Vibrato off
            track.vibratoArmed = false;
            truncateLfoSegment(track.vibratoSegments, event.tick);
            placeLfoOff(t, event.tick, kEffectFineVibrato, "0xB6 vibrato off written as Ux0");
            break;
          }
          case 0xB8:  // Tremolo: delay, rate, shape
            track.tremoloDelay = std::max<int>(event.raw[0], 0);
            if (event.raw[2] > 0) track.tremoloShape = event.raw[2];
            track.tremoloRate = event.raw[1];
            track.tremoloArmed = true;
            break;
          case 0xB9:  // Tremolo depth
            track.tremoloDepth = event.raw[0];
            break;
          case 0xBA: {  // Tremolo off
            track.tremoloArmed = false;
            truncateLfoSegment(track.tremoloSegments, event.tick);
            placeLfoOff(t, event.tick, kEffectTremolo, "0xBA tremolo off written as Rx0");
            break;
          }
          case 0xBC:  // Pan LFO: rate, shape (no delay operand)
            if (event.raw[1] > 0) track.panShape = event.raw[1];
            track.panRate = event.raw[0];
            track.panLfoArmed = true;
            break;
          case 0xBD:  // Pan LFO depth
            track.panDepth = event.raw[0];
            break;
          case 0xBE: {  // Pan LFO off
            track.panLfoArmed = false;
            truncateLfoSegment(track.panSegments, event.tick);
            placeLfoOff(t, event.tick, kEffectPanbrello, "0xBE pan LFO off written as Yx0");
            break;
          }
          // 0xCC SLUR ON / 0xCD SLUR OFF. The AKAO slur retunes the sounding voice instead of re-attacking it;
          // the tracker equivalent is `Gxx` (tone portamento) on the target notes, so the state feeds
          // `placeNote`, which emits `G FF` for every note after the first in the run. See docs/141 §3.7.
          case 0xCC:  // SlurOn
            // A REPEATED CC CONTINUES THE RUN. The importer's GFF/G9 convention bakes a SlurOn
            // immediately before EVERY slurred note (it_import's slur rule), so a real song carries
            // CC,note,CC,note,...,CD — measured on Awakening: 24 CCs against 6 CDs. Resetting the
            // counter on every CC made each note the run's "first" note, so none ever became a glide
            // target and every slur vanished. Only a fresh run (slur was off) starts counting.
            if (!track.slur) track.slurNotes = 0;
            track.slur = true;
            break;
          case 0xCD:  // SlurOff
            if (track.slur) ++tally_.slurRuns;
            track.slur = false;
            track.slurNotes = 0;
            break;
          // 0xAD..0xB2 / 0xB7 / 0xBB / 0xBF: THE SEQUENCE'S OWN ENVELOPE OVERRIDES (docs/229 §229.5 item 7).
          //
          // AKAO's ADSR commands patch one field at a time on the TRACK's envelope register, so what a note
          // sounds through is the bank row's envelope with the track's overrides applied. The writer used to
          // COUNT these as "no IT equivalent" and drop them, which meant the bank row's envelope was always
          // written — the same defect class as the invented note cuts: the source stated a shape and the writer
          // decided otherwise. The state is now tracked here and `placeNote` swaps in a per-envelope instrument
          // variant where the track's register differs from the row's.
          case 0xAD:
          case 0xAE:
          case 0xAF:
          case 0xB0:
          case 0xB1:
          case 0xB2:
          case 0xB7:
          case 0xBB:
          case 0xBF: {
            if (!track.adsrKnown) {
              track.adsr = baseAdsrFieldsForProgram(track.program);
              track.adsrKnown = true;
            }
            switch (event.opcode) {
              case 0xAD: track.adsr[0] = static_cast<std::uint8_t>(event.raw[0] & 0x7Fu); break;
              case 0xAE: track.adsr[1] = static_cast<std::uint8_t>(event.raw[0] & 0x0Fu); break;
              case 0xAF: track.adsr[2] = static_cast<std::uint8_t>(event.raw[0] & 0x0Fu); break;
              case 0xB0:
                track.adsr[1] = static_cast<std::uint8_t>(event.raw[0] & 0x0Fu);
                track.adsr[2] = static_cast<std::uint8_t>(event.raw[1] & 0x0Fu);
                break;
              case 0xB1: track.adsr[3] = static_cast<std::uint8_t>(event.raw[0] & 0x7Fu); break;
              case 0xB2: track.adsr[4] = static_cast<std::uint8_t>(event.raw[0] & 0x7Fu); break;
              case 0xB7: track.adsr[5] = event.raw[0]; break;
              case 0xBB: track.adsr[6] = event.raw[0]; break;
              case 0xBF: track.adsr[7] = event.raw[0]; break;
              default: break;
            }
            break;
          }
          case 0xB3:  // AdsrDefault: reload the current program's envelope — the bank row's, i.e. forget overrides
            track.adsrKnown = false;
            break;
          case 0xC0: {  // Transpose (signed whole semitones + optional 1/16 semitone low nibble)
            if (sequence_.itNoteCutMarkers) break;
            track.transposeSemitones =
                static_cast<double>(static_cast<std::int8_t>(event.raw[0])) +
                (event.operandBytes >= 2 ? static_cast<double>(event.raw[1] & 0x0F) / 16.0 : 0.0);
            const double total = track.transposeSemitones + track.tuningSemitones;
            if (!track.pitchPoints.empty() && track.pitchPoints.back().tick == event.tick) {
              track.pitchPoints.back().semitones = total;
            } else {
              track.pitchPoints.push_back({event.tick, total});
            }
            break;
          }
          case 0xD8: {  // Tuning (signed 1/128-octave = 12/128 semitone units)
            if (sequence_.itNoteCutMarkers) break;
            track.tuningSemitones =
                static_cast<double>(static_cast<std::int8_t>(event.raw[0])) * (12.0 / 128.0);
            const double total = track.transposeSemitones + track.tuningSemitones;
            if (!track.pitchPoints.empty() && track.pitchPoints.back().tick == event.tick) {
              track.pitchPoints.back().semitones = total;
            } else {
              track.pitchPoints.push_back({event.tick, total});
            }
            break;
          }
          case 0xE8:  // Tempo: applied globally
          case 0xC8:
          case 0xC9:
          case 0xCA:  // loop brackets: the loop is placed once, globally
          case 0xA0:  // End
            break;
          default:
            if (event.category == Category::Note) {
              if (event.key >= 0) {
                placeNote(t, track, events, i, event, pendingNotes);
              } else {
                tally(tally_.droppedControl, "note event with no key");
              }
            } else if (event.category == Category::Tie || event.category == Category::Rest ||
                       event.category == Category::Meter) {
              // A tie extends the previous note's sounding span (accounted by `audibleTicksOfNote`), a rest
              // is silence, a meter marker has no IT cell.
            } else if (event.category == Category::Control || event.category == Category::Loop ||
                       event.category == Category::Jump || event.category == Category::Unknown) {
              tally(tally_.droppedControl, eventClassName(event));
            }
            break;
        }
      }
      // THE LFO FLUSH, per note: each armed note recorded a segment starting after its delay; fill those
      // rows only. (The user's 2026-11-07 report: the old run-based fill flooded every row of the song
      // and ignored the delay entirely.)
      if (track.arpeggioParam != 0 && track.arpeggioStartTick >= 0) {
        const std::int32_t endTick =
            std::max(track.arpeggioStartTick + timing_.rowTicks, track.activeNoteEndTick);
        track.arpeggioSegments.push_back(
            {track.arpeggioStartTick, endTick, track.arpeggioParam});
        track.arpeggioParam = 0;
        track.arpeggioStartTick = -1;
      }
      for (const auto& seg : track.arpeggioSegments) {
        const int firstRow = timing_.rowFloorFor(seg.startTick);
        const int lastRow = timing_.rowFloorFor(std::max(seg.endTick - 1, seg.startTick));
        for (int row = firstRow; row <= lastRow; ++row) {
          if (row < 0 || row >= timing_.totalRows) continue;
          Cell& cell = grid_[cellIndex(t, row)];
          if (cell.effect == kNone) {
            cell.effect = static_cast<std::int16_t>(kEffectArpeggio);
            cell.param = seg.param;
          }
        }
      }
      fillLfoSegments(t, track.vibratoSegments, kEffectFineVibrato, track.vibratoWrittenWave);
      fillLfoSegments(t, track.tremoloSegments, kEffectTremolo, track.tremoloWrittenWave);
      fillLfoSegments(t, track.panSegments, kEffectPanbrello, track.panWrittenWave);
    }

    // THE RETRIGGER RUNS (the user's 2026-11-07 report: drum rolls — the same note repeating quickly —
    // were truncated by per-hit off cells). Qxy re-triggers the sounding note every y IT ticks with no
    // volume change, which is exactly a roll: the first hit keeps its note cell, the later members'
    // cells are REMOVED (their onsets were the reason the speed law had to stay fine), and Q0y re-sets
    // the retrigger on each member's row. The run's last member keeps its normal note-off so the roll
    // ends; the members in between take no off (each retrigger is the previous hit's end).
    for (const RetriggerRun& run : retriggerRuns_) {
      // Locate the run's members among the placed notes by track and tick (the same law the timing pass
      // detected them with).
      std::vector<PendingNote*> members;
      for (PendingNote& note : pendingNotes) {
        if (note.track != run.track) continue;
        const std::int32_t offset = note.tick - run.firstTick;
        if (offset >= 0 && offset % run.interval == 0 &&
            offset / run.interval < run.members) {
          members.push_back(&note);
        }
      }
      if (members.size() < static_cast<std::size_t>(run.members)) continue;
      if (members.front()->tick % timing_.rowTicks != 0) continue;  // off-grid head: keep the hits
      const int scale = timing_.tickScale > 0 ? timing_.tickScale : 1;
      // THE INTERVAL MUST BE EXACTLY ONE ROW SPAN: the per-row Q re-arm locks the re-keys to the row
      // grid (measured: Q03 at A2 re-keyed nothing, Q03 at A6 re-keyed every 6 ticks, not 3), so only an
      // exact match reproduces the roll's ticks. Anything else stays as written notes.
      if (run.interval != timing_.rowTicks || (run.interval % scale) != 0) continue;
      const int y = run.interval / scale;
      if (y < 1 || y > 15) continue;
      // THE HEAD'S COLUMN, BY FORCE. The density law exempted the members on the promise that Q encodes
      // them; a head whose effect column carries something else (a pan cell, usually) must take the
      // column anyway — bailing here left the exempted members as written notes and the row collisions
      // ate them (measured: four notes lost on 16bitsongtest, the head's X pan winning row 126). The
      // displaced command is counted; a lost pan change is cheaper than lost notes — the same arithmetic
      // as the cut-overrides-effects rule.
      Cell* first = &grid_[cellIndex(run.track, members.front()->row)];
      if (first->effect != kNone && first->effect != static_cast<std::int16_t>(kEffectRetrigger)) {
        ++tally_.retriggerOverriddenEffects;
      }
      first->effect = static_cast<std::int16_t>(kEffectRetrigger);
      first->param = static_cast<std::uint8_t>(y & 0x0F);
      ++tally_.retriggerCells;
      // THE HEAD'S OWN END MUST NOT CUT THE CHAIN: an SCx on the first member's row (the head's audible
      // end usually IS the first re-key tick) ends the note before any re-key fires, and every later Q
      // row then reads noteActive == false and does nothing — measured: all seven members lost. The head
      // skips its off like the members; the run ends at the last member's own note-off.
      members.front()->retriggerMember = true;
      for (std::size_t k = 1; k < members.size(); ++k) {
        PendingNote& member = *members[k];
        member.retriggerMember = k + 1 < members.size();  // the last member keeps its note-off
        Cell& cell = grid_[cellIndex(run.track, member.row)];
        cell.note = kNone;
        cell.instrument = kNone;
        cell.volume = kNone;
        if (cell.effect == static_cast<std::int16_t>(kEffectSpecial) &&
            (cell.param >> 4) == kSpecialNoteDelay) {
          cell.effect = kNone;  // the delayed onset it delayed is gone
        }
        // Q TAKES THE MEMBER ROW'S COLUMN BY FORCE, like the head and like the cuts: the importer (and
        // IT's own player) clear the retrigger on any row without the command, so one displaced pan cell
        // would kill the whole chain at that row — measured: all seven members of the 16bitsongtest roll
        // lost to a pan on a member row. The user's rule: never SCx inside a run; the Q keeps sounding.
        if (cell.effect != kNone && cell.effect != static_cast<std::int16_t>(kEffectRetrigger)) {
          ++tally_.retriggerOverriddenEffects;
        }
        cell.effect = static_cast<std::int16_t>(kEffectRetrigger);
        cell.param = static_cast<std::uint8_t>(y & 0x0F);
        ++tally_.retriggerCells;
      }
      // Q ON EVERY ROW OF THE RUN, not just the member rows: the importer (and IT's own player) clear a
      // row-scoped effect on any row without a cell, so one bare row between members kills the chain —
      // the same every-row law the user stated for the LFO commands. The fill runs AFTER the member loop
      // so the members' own cells are already Q; the overrides are counted once per displaced command.
      const int lastMemberRow = members.back()->row;
      for (int row = members.front()->row; row <= lastMemberRow; ++row) {
        Cell& cell = grid_[cellIndex(run.track, row)];
        if (cell.effect == static_cast<std::int16_t>(kEffectRetrigger)) continue;
        if (cell.effect != kNone) ++tally_.retriggerOverriddenEffects;
        cell.effect = static_cast<std::int16_t>(kEffectRetrigger);
        cell.param = static_cast<std::uint8_t>(y & 0x0F);
        ++tally_.retriggerCells;
      }
      ++tally_.retriggerRuns;
    }

    // Note offs: at the end of each note that ends before the row of the next note/off on that track. The
    // model's sounding length (`audibleTicksOfNote`: written span minus the driver's two-tick cut, plus any
    // ties) is what a staccato part needs; a note whose end row is the next note's row needs nothing.
    //
    // THE OFF IS A RELEASE, NOT A CUT (the user's 2026-11-07 report: "note offs aren't working any more"),
    // AND THE INSTRUMENT'S ENVELOPE IS WHAT DECIDES WHAT THE END SOUNDS LIKE. The writer used to pick between
    // `===` and `^^^` from a 50 ms threshold on a simulated release time, so a source whose envelope the
    // bank conversion could not carry exactly (a snare's 8 ms S-DSP KOFF, an N64 row whose PSX ADSR was
    // saturated, the GC bake's transparent pair) had EVERY note hard-cut — measured 2026-12-01 as 7,744 of
    // 7,923 notes on a Super Mario RPG song and 760 of 876 on a Twilight Princess one. That is the writer
    // overriding the ADSR it had just written: exactly backwards, because a tracker note-off is the same
    // fact as a driver key-off, and the envelope's release segment is what the driver does next.
    //
    // So the law is now THREE cases, each decided by a fact about the SOURCE:
    //   * the source stated a cut (only the IT import can, akhao_seq.h's `itNoteCutMarkers`) -> the
    //     exact-tick cut class (`^^^` / SCx), unchanged;
    //   * the source's envelope holds a sustain level -> `===` on the end's rounded row, up to half a row of
    //     quantisation that the release masks. This is the case the writer used to get wrong;
    //   * the source's envelope fades to silence while the key is down -> the per-length "short" copy, whose
    //     envelope reaches silence at the note's own end (a `===` has no sustain point to release from).
    // An instrument whose bank carries no usable envelope writes `===`: the 128 fadeout is the backstop that
    // ends it, which is a fade rather than an instant silence and is the honest spelling of "this instrument
    // states no release". No case writes a cut the source did not state.
    //
    // A SLUR RUN HAS NO NOTE OFFS BETWEEN ITS NOTES: the AKAO slur keeps the voice sounding and retunes it, so
    // the written `G FF` glides must not be cut by a `===` a couple of ticks before the target. The LAST note
    // of the run still gets its normal off (a slur does not make a note infinite), identified by the next
    // note on that track not being slurred or starting more than a couple of ticks later.
    if (options_.writeNoteOffs) {
      for (std::size_t i = 0; i < pendingNotes.size(); ++i) {
        const PendingNote& note = pendingNotes[i];
        if (note.endTick <= note.tick) continue;
        if (note.retriggerMember) continue;  // the roll's off is the last member's
        if (note.heldIntoGlide) continue;    // the next note glides from this one; it must keep sounding
        const PendingNote* nextNote =
            (i + 1 < pendingNotes.size() && pendingNotes[i + 1].track == note.track)
                ? &pendingNotes[i + 1]
                : nullptr;
        const std::int32_t effectiveEndTick =
            nextNote != nullptr ? std::min(note.endTick, nextNote->tick) : note.endTick;
        if (effectiveEndTick <= note.tick) continue;
        bool midSlur = false;
        if (note.slurred && nextNote != nullptr && nextNote->slurred &&
            nextNote->tick <= note.endTick + 4) {
          midSlur = true;
        }
        if (midSlur) continue;
        // THE SOURCE'S OWN CUT, and only that (`itNoteCutMarkers`): the IT import's `^^^` encoding.
        const bool cut = sequence_.itNoteCutMarkers && hasInstantReleaseNear(note.track, effectiveEndTick);
        // Non-looped (one-shot) samples end naturally when the note lasts at least as long as the sample
        // (or when flagged `ungatedOneShot`, like GC JAudio Perc kits). If a gated one-shot is cut short
        // before its sample finishes (e.g. a 121 ms gate on a 307 ms scream), keep the note off / cut.
        if (!cut && oneShotFinishesNaturally(note, effectiveEndTick)) continue;
        // AN INSTRUMENT WHOSE SOURCE FADES TO SILENCE WHILE THE KEY IS HELD has no sustain point for a
        // `===` to release from (`applyAdsrEnvelope`'s second shape). The faithful spelling is the writer's
        // own per-length copy: its envelope follows the source's held curve and reaches silence at the
        // note's own end, so the source's decay and the note's length are both kept.
        const bool selfEnds = note.instrument >= 1 &&
                              static_cast<std::size_t>(note.instrument) <= instrumentSelfEnds_.size() &&
                              instrumentSelfEnds_[static_cast<std::size_t>(note.instrument - 1)] != 0;
        if (!cut && selfEnds) {
          Cell& noteCell = grid_[cellIndex(note.track, note.row)];
          const int lengthItTicks = std::max<std::int32_t>(
              1, (effectiveEndTick - note.tick) / std::max(timing_.tickScale, 1));
          const int variant = noteCell.instrument > 0
                                  ? shortInstrumentFor(noteCell.instrument, lengthItTicks)
                                  : 0;
          if (variant > 0) {
            noteCell.instrument = static_cast<std::int16_t>(variant);
            ++tally_.noteOffs;
            ++tally_.shortInstrumentNotes;
            continue;
          }
        }
        // Instruments with a real audible release (>= 50 ms) or unknown ADSR release through `===`;
        // fast/absent releases use exact-tick cuts (`^^^`, `SCx`, or "short" envelope copies) so staccato
        // and rhythmic notes end promptly without fading slowly over an extra row or decay tail.
        static constexpr double kAudibleReleaseSeconds = 0.05;
        const bool releases =
            !cut && !selfEnds &&
            note.instrument >= 1 &&
            static_cast<std::size_t>(note.instrument) <= instrumentReleaseSeconds_.size() &&
            instrumentReleaseSeconds_[static_cast<std::size_t>(note.instrument - 1)] >=
                kAudibleReleaseSeconds;
        const int endRow = rowForPlacement(effectiveEndTick);
        const int floorRow = timing_.rowFloorFor(effectiveEndTick);
        const int endDelay = timing_.subRowDelayFor(effectiveEndTick);
        const bool validSubDelay = (endDelay > 0 && endDelay < timing_.speed && endDelay <= 15);
        if (releases) {
          // `===` on the end's rounded row: the envelope leaves its sustain loop and runs its release.
          // Never place `===` on or after the next note's row (a delayed next note on an earlier row
          // such as row 7 SD5 would otherwise be truncated on row 8).
          const int relRow = endRow > note.row ? endRow : (note.row + 1);
          if (relRow >= timing_.totalRows || (nextNote != nullptr && relRow >= nextNote->row)) {
            continue;
          }
          Cell& cell = grid_[cellIndex(note.track, relRow)];
          if (cell.note != kNone) continue;
          cell.note = static_cast<std::int16_t>(kNoteOff);
          ++tally_.noteOffs;
          continue;
        }
        // THE CUT: exact-row `^^^` / sub-row `SCx` / per-length "short" copy.
        if (endDelay == 0 || !validSubDelay) {
          if (nextNote != nullptr && endRow > nextNote->row) continue;
          const bool touchesNextOnSameRow =
              nextNote != nullptr && endRow == nextNote->row &&
              (nextNote->tick - effectiveEndTick) < std::max(timing_.tickScale, 1);
          if (touchesNextOnSameRow) continue;
          if (nextNote == nullptr || endRow < nextNote->row) {
            if (endRow > note.row && endRow < timing_.totalRows) {
              Cell& cell = grid_[cellIndex(note.track, endRow)];
              if (cell.note != kNone) continue;
              cell.note = static_cast<std::int16_t>(kNoteCut);
              ++tally_.noteOffs;
              ++tally_.cuts;
              continue;
            }
          }
          // Sub-tick cut, own-row end, or end sharing nextNote's row before nextNote's SDx: fall through
          // to `SCx` / `shortInstrumentFor`.
        }
        if (endRow >= timing_.totalRows && floorRow >= timing_.totalRows) continue;
        const int clampedFloorRow = std::min(floorRow, timing_.totalRows - 1);
        if (nextNote != nullptr && clampedFloorRow > nextNote->row) continue;
        Cell& endCell = grid_[cellIndex(note.track, clampedFloorRow)];
        const bool ownRow = clampedFloorRow == note.row;
        const bool ownOnsetDelay = ownRow &&
                                   endCell.effect == static_cast<std::int16_t>(kEffectSpecial) &&
                                   (endCell.param >> 4) == kSpecialNoteDelay;
        const bool nextNoteHere = !ownRow && endCell.note != kNone;
        if (nextNote != nullptr && clampedFloorRow == nextNote->row) {
          if (nextNote->row == note.row) continue;
          const Cell& nextCell = grid_[cellIndex(nextNote->track, nextNote->row)];
          const bool nextDelayed = nextCell.effect == static_cast<std::int16_t>(kEffectSpecial) &&
                                   (nextCell.param >> 4) == kSpecialNoteDelay;
          const int nextDelay = nextDelayed ? (nextCell.param & 0x0F) : 0;
          if (nextDelay <= endDelay) continue;
        }
        if (!nextNoteHere && validSubDelay && !ownOnsetDelay &&
            endCell.effect == static_cast<std::int16_t>(kEffectPan) && endCell.volume == kNone) {
          // Move row pan to the free volume column so SCx can occupy the effect column without losing pan.
          const int volPan = clampInt((static_cast<int>(endCell.param) * 64 + 127) / 255, 0, 64);
          endCell.volume = static_cast<std::int16_t>(128 + volPan);
          endCell.effect = kNone;
          endCell.param = 0;
        }
        const bool columnFree = endCell.effect == kNone;
        if (!nextNoteHere && columnFree && validSubDelay) {
          endCell.effect = static_cast<std::int16_t>(kEffectSpecial);
          endCell.param = static_cast<std::uint8_t>((kSpecialNoteCut << 4) | endDelay);
          ++tally_.noteOffs;
          ++tally_.delayedCuts;
          if (cut) ++tally_.cuts;
          continue;
        }
        Cell& noteCell = grid_[cellIndex(note.track, note.row)];
        const int lengthItTicks = std::max<std::int32_t>(
            1, (effectiveEndTick - note.tick) / std::max(timing_.tickScale, 1));
        const int variant = noteCell.instrument > 0
                                ? shortInstrumentFor(noteCell.instrument, lengthItTicks)
                                : 0;
        if (variant > 0) {
          noteCell.instrument = static_cast<std::int16_t>(variant);
          ++tally_.noteOffs;
          ++tally_.shortInstrumentNotes;
          continue;
        }
        // No variant available (the instrument ceiling, or a glide target with no instrument column):
        // the cut takes the column by force rather than let the note ring (without overwriting SDx).
        if (!nextNoteHere && validSubDelay && !ownOnsetDelay) {
          if (endCell.effect != kNone) ++tally_.cutsOverriddenEffects;
          endCell.effect = static_cast<std::int16_t>(kEffectSpecial);
          endCell.param = static_cast<std::uint8_t>((kSpecialNoteCut << 4) | endDelay);
          ++tally_.noteOffs;
          ++tally_.delayedCuts;
          if (cut) ++tally_.cuts;
        } else if (note.row + 1 < timing_.totalRows &&
                   (nextNote == nullptr || note.row + 1 < nextNote->row)) {
          Cell& nextCell = grid_[cellIndex(note.track, note.row + 1)];
          if (nextCell.note == kNone) {
            nextCell.note = static_cast<std::int16_t>(kNoteCut);
            ++tally_.noteOffs;
            ++tally_.cuts;
          }
        }
      }
    }

    // Pitch bends carried in `0xC0` (Transpose) + `0xD8` (Tuning) lanes (e.g. N64 compact MIDI pitch wheel):
    // emit IT Exx / Fxx / EFx / FFx / EEx / FEx (or volume-column e/f fallback, demoting row pan to volume
    // column when free) across each bent note's active rows without spilling past note end.
    if (!sequence_.itNoteCutMarkers) {
      const auto pitchOffsetAt = [](const std::vector<TrackState::PitchPoint>& points,
                                    std::int32_t tick) -> double {
        const auto it = std::upper_bound(
            points.begin(), points.end(), tick,
            [](std::int32_t value, const TrackState::PitchPoint& pt) { return value < pt.tick; });
        if (it == points.begin()) return 0.0;
        return std::prev(it)->semitones;
      };
      for (std::size_t i = 0; i < pendingNotes.size(); ++i) {
        const PendingNote& note = pendingNotes[i];
        if (note.retriggerMember) continue;
        if (note.track >= states.size()) continue;
        const std::vector<TrackState::PitchPoint>& points = states[note.track].pitchPoints;
        if (points.empty()) continue;
        const PendingNote* nextNote =
            (i + 1 < pendingNotes.size() && pendingNotes[i + 1].track == note.track)
                ? &pendingNotes[i + 1]
                : nullptr;
        const std::int32_t effectiveEndTick =
            nextNote != nullptr ? std::min(note.endTick, nextNote->tick) : note.endTick;
        if (effectiveEndTick <= note.tick) continue;

        bool hasBendInsideNote = std::fabs(note.initialPitchResidual) >= (1.0 / 64.0);
        if (!hasBendInsideNote) {
          for (const TrackState::PitchPoint& pt : points) {
            if (pt.tick > note.tick && pt.tick < effectiveEndTick) {
              hasBendInsideNote = true;
              break;
            }
          }
        }
        if (!hasBendInsideNote) continue;

        const int slideTicks = std::max(timing_.speed - 1, 1);
        const int lastActiveRow = std::min(timing_.totalRows - 1, timing_.rowFloorFor(effectiveEndTick - 1));
        double currentSemitones = note.onsetPitchSemitones - note.initialPitchResidual;
        int placed = 0;

        for (int row = note.row; row <= lastActiveRow; ++row) {
          const std::int32_t rowEndTick = std::min<std::int32_t>(
              static_cast<std::int32_t>(row + 1) * timing_.rowTicks, effectiveEndTick);
          if (rowEndTick <= note.tick) continue;
          const double targetSemitones = pitchOffsetAt(points, rowEndTick - 1);
          const double deltaUnits = (targetSemitones - currentSemitones) * 64.0;
          const double absUnits = std::fabs(deltaUnits);
          if (absUnits < 1.0) continue;

          const bool up = deltaUnits > 0.0;
          const std::uint8_t letter = up ? effectByte('F') : effectByte('E');

          // Pick the best representation among extra-fine (0xE1..0xEF = n), fine (0xF1..0xFF = 4n),
          // and normal (0x01..0xDF = 4*slideTicks*p, when speed > 1).
          double bestUnits = 0.0;
          std::uint8_t bestParam = 0;
          double bestErr = absUnits + 1.0;

          const int extraN = clampInt(static_cast<int>(std::lround(absUnits)), 1, 15);
          const double extraErr = std::fabs(static_cast<double>(extraN) - absUnits);
          if (extraErr < bestErr) {
            bestErr = extraErr;
            bestUnits = static_cast<double>(extraN);
            bestParam = static_cast<std::uint8_t>(0xE0 | extraN);
          }

          const int fineN = clampInt(static_cast<int>(std::lround(absUnits / 4.0)), 1, 15);
          const double fineUnits = 4.0 * static_cast<double>(fineN);
          const double fineErr = std::fabs(fineUnits - absUnits);
          if (fineErr < bestErr) {
            bestErr = fineErr;
            bestUnits = fineUnits;
            bestParam = static_cast<std::uint8_t>(0xF0 | fineN);
          }

          if (timing_.speed > 1) {
            const int normP = clampInt(
                static_cast<int>(std::lround(absUnits / (4.0 * static_cast<double>(slideTicks)))),
                1, 0xDF);
            const double normUnits = 4.0 * static_cast<double>(slideTicks * normP);
            const double normErr = std::fabs(normUnits - absUnits);
            if (normErr < bestErr) {
              bestErr = normErr;
              bestUnits = normUnits;
              bestParam = static_cast<std::uint8_t>(normP);
            }
          }
          if (bestParam == 0 || bestUnits <= 0.0) continue;

          Cell& bendCell = grid_[cellIndex(note.track, row)];
          if (bendCell.effect == static_cast<std::int16_t>(kEffectPan) && bendCell.volume == kNone) {
            const int volPan = clampInt((static_cast<int>(bendCell.param) * 64 + 127) / 255, 0, 64);
            bendCell.volume = static_cast<std::int16_t>(128 + volPan);
            bendCell.effect = kNone;
            bendCell.param = 0;
          }
          if (bendCell.effect == kNone) {
            bendCell.effect = static_cast<std::int16_t>(letter);
            bendCell.param = bestParam;
            currentSemitones += (up ? bestUnits : -bestUnits) / 64.0;
            ++placed;
          } else if (bendCell.volume == kNone && timing_.speed > 1 &&
                     absUnits >= 8.0 * static_cast<double>(slideTicks)) {
            const int v = clampInt(
                static_cast<int>(std::lround(absUnits / (16.0 * static_cast<double>(slideTicks)))),
                1, 9);
            bendCell.volume = static_cast<std::int16_t>((up ? 115 : 105) + v);
            const double appliedUnits = 16.0 * static_cast<double>(slideTicks * v);
            currentSemitones += (up ? appliedUnits : -appliedUnits) / 64.0;
            ++placed;
          }
        }
        if (placed > 0) ++tally_.pitchBendRuns;
      }
    }

    // Tempo changes: the header tempo covers tick 0, every later point becomes a Txx cell on a free channel.
    int previousTempo = report_.initialTempo;
    for (const TempoPoint& point : tempoMap_) {
      if (point.tick <= 0) continue;
      const int row = rowForPlacement(point.tick);
      if (row >= timing_.totalRows) continue;
      const int tempo = itTempoForBpm(point.bpm, timing_.ppqn, timing_.tickScale);
      if (tempo == previousTempo) continue;
      const double exact =
          static_cast<double>(timing_.ppqn) * point.bpm / (24.0 * static_cast<double>(timing_.tickScale));
      if (std::fabs(exact - static_cast<double>(tempo)) > 0.5) ++tally_.tempoRounded;
      if (exact > static_cast<double>(kMaxItTempo) || exact < static_cast<double>(kMinItTempo)) {
        ++tally_.tempoClamped;
      }
      bool placed = false;
      for (std::size_t channel = 0; channel < trackCount_; ++channel) {
        Cell& cell = grid_[cellIndex(channel, row)];
        if (cell.effect == kNone) {
          cell.effect = static_cast<std::int16_t>(kEffectTempo);
          cell.param = static_cast<std::uint8_t>(tempo);
          placed = true;
          break;
        }
      }
      if (placed) {
        ++tally_.tempoChanges;
        previousTempo = tempo;
      } else {
        ++tally_.tempoPlacementFailures;
      }
    }

    // THE LOOP JUMP. Bxx = position jump to the order of the loop start; Cxx = the row inside that pattern
    // when the loop does not start on a pattern boundary. Two channels are used when both are needed.
    if (hasLoop_) {
      const int loopStartRow = rowForPlacement(loopRegion_.startTick);
      const int loopEndRow = rowForPlacement(loopRegion_.endTick);
      if (loopStartRow >= 0 && loopEndRow < timing_.totalRows && loopStartRow < loopEndRow) {
        const int destinationOrder = loopStartRow / timing_.rowsPerPattern;
        const int destinationRow = loopStartRow % timing_.rowsPerPattern;
        bool placedOrder = false;
        for (std::size_t channel = 0; channel < trackCount_; ++channel) {
          Cell& cell = grid_[cellIndex(channel, loopEndRow)];
          if (cell.effect != kNone) continue;
          cell.effect = static_cast<std::int16_t>(kEffectJump);
          cell.param = static_cast<std::uint8_t>(destinationOrder & 0xFF);
          placedOrder = true;
          break;
        }
        bool placedRow = destinationRow == 0;
        if (placedOrder && destinationRow != 0) {
          for (std::size_t channel = 0; channel < trackCount_; ++channel) {
            Cell& cell = grid_[cellIndex(channel, loopEndRow)];
            if (cell.effect != kNone) continue;
            cell.effect = static_cast<std::int16_t>(kEffectBreak);
            cell.param = static_cast<std::uint8_t>(destinationRow & 0xFF);
            placedRow = true;
            break;
          }
        }
        if (placedOrder && placedRow) {
          report_.looped = true;
          report_.loopRow = loopEndRow;
        } else {
          report_.diagnostics.push_back(
              "the song loop could not be placed: no free effect column at the loop row");
        }
      } else {
        report_.diagnostics.push_back(
            "the song loop's rows are outside the written timeline; the export plays once and stops");
      }
    }

    // THE CHANNEL DEFAULT PAN (the user's 2026-11-07 item: "you don't have to use the Xxy command ... OR
    // there are default channel pan settings in the song settings"). A channel whose every Xxx cell
    // states the SAME value gets that value in the header's pan table and the cells are removed here —
    // BEFORE the grid packs — so the per-row pan state survives as the channel's own default and the
    // effect column frees up for glides, LFOs and cuts. A channel whose pan varies keeps its cells.
    {
      module_.header.channelPan.fill(32);
      module_.header.channelVolume.fill(64);
      for (std::size_t channel = 0; channel < trackCount_; ++channel) {
        int constantPan = -1;
        bool varies = false;
        int panCells = 0;
        for (int row = 0; row < timing_.totalRows; ++row) {
          const Cell& cell = grid_[cellIndex(channel, row)];
          if (cell.effect != static_cast<std::int16_t>(kEffectPan)) continue;
          ++panCells;
          if (constantPan < 0) {
            constantPan = cell.param;
          } else if (constantPan != cell.param) {
            varies = true;
            break;
          }
        }
        if (varies || panCells == 0 || constantPan < 0) continue;
        // IT's header pan byte is 0..64 (32 = centre); the Xxx effect is 0..255 (128 = centre). /4 is
        // the exact linear map and both centres agree.
        module_.header.channelPan[channel] =
            static_cast<std::uint8_t>(clampInt(constantPan / 4, 0, 64));
        for (int row = 0; row < timing_.totalRows; ++row) {
          Cell& cell = grid_[cellIndex(channel, row)];
          if (cell.effect == static_cast<std::int16_t>(kEffectPan)) {
            cell.effect = kNone;
            cell.param = 0;
            ++tally_.panCellsFoldedToHeader;
          }
        }
      }
    }

    // THE LEVEL LANES GO IN LAST, AS `Mxx` (see `queueChannelVolume`): they are channel state, and they are written
    // after every note, effect and the constant-pan fold (which is what frees those rows' effect column) so the
    // persistent value wins its row instead of being dropped by a cell that happened to be placed there first.
    flushChannelVolume();

    // Pack the grid into patterns. The last pattern carries only the rows that exist.
    const int patternCount = (timing_.totalRows + timing_.rowsPerPattern - 1) / timing_.rowsPerPattern;
    module_.patterns.reserve(static_cast<std::size_t>(patternCount));
    for (int p = 0; p < patternCount; ++p) {
      const int firstRow = p * timing_.rowsPerPattern;
      const int rows = std::min(timing_.rowsPerPattern, timing_.totalRows - firstRow);
      Pattern pattern;
      pattern.present = false;
      pattern.rows = rows;
      pattern.channels = 0;
      pattern.rowsData.resize(static_cast<std::size_t>(rows));
      for (int r = 0; r < rows; ++r) {
        Row& row = pattern.rowsData[static_cast<std::size_t>(r)];
        row.cells.resize(trackCount_);
        bool any = false;
        for (std::size_t channel = 0; channel < trackCount_; ++channel) {
          const Cell& source = grid_[cellIndex(channel, firstRow + r)];
          row.cells[channel] = source;
          if (!source.empty()) any = true;
        }
        while (!row.cells.empty() && row.cells.back().empty()) row.cells.pop_back();
        if (any) pattern.present = true;
      }
      int channels = 0;
      for (const Row& row : pattern.rowsData) {
        channels = std::max(channels, static_cast<int>(row.cells.size()));
      }
      for (Row& row : pattern.rowsData) row.cells.resize(static_cast<std::size_t>(channels));
      pattern.channels = channels;
      module_.patterns.push_back(std::move(pattern));
    }
    report_.patternCount = static_cast<int>(module_.patterns.size());
    report_.orderCount = report_.patternCount + 1;

    // Cell census from the final pattern data (the authoritative numbers).
    std::int64_t effectCells = 0;
    std::int64_t lfoCells = 0;
    for (const Pattern& pattern : module_.patterns) {
      for (const Row& row : pattern.rowsData) {
        for (const Cell& cell : row.cells) {
          if (cell.effect == kNone) continue;
          ++effectCells;
          if (cell.effect == kEffectVibrato || cell.effect == kEffectFineVibrato ||
              cell.effect == kEffectTremolo || cell.effect == kEffectPanbrello) {
            ++lfoCells;
          }
        }
      }
    }
    report_.effectCells = effectCells;
    report_.lfoCells = lfoCells;
  }

  // ---- helpers used by the placement pass -------------------------------------------------------

  [[nodiscard]] bool oneShotFinishesNaturally(const PendingNote& note,
                                              std::int32_t effectiveEndTick) const noexcept {
    if (note.instrument < 1 || static_cast<std::size_t>(note.instrument) > instruments_.size()) {
      return false;
    }
    const Cell& cell = grid_[cellIndex(note.track, note.row)];
    const int key = (cell.note >= kNoteMin && cell.note <= kNoteMax) ? static_cast<int>(cell.note) : note.key;
    if (key < 0 || key >= kKeyboardKeys) return false;
    const auto& inst = instruments_[static_cast<std::size_t>(note.instrument - 1)];
    const int sampleNumber = inst.keyboardSample[static_cast<std::size_t>(key)];
    if (sampleNumber < 1 || static_cast<std::size_t>(sampleNumber) > samples_.size()) {
      return false;
    }
    const std::size_t sampleIdx = static_cast<std::size_t>(sampleNumber - 1);
    const Sample& sample = samples_[sampleIdx];
    if (sample.looped) return false;
    if (sampleIdx < sampleUngatedOneShot_.size() && sampleUngatedOneShot_[sampleIdx]) {
      return true;
    }
    const int mappedNote = inst.keyboardNote[static_cast<std::size_t>(key)];
    const double rateHz = static_cast<double>(std::max<std::uint32_t>(sample.c5Speed, 1u)) *
                          std::pow(2.0, static_cast<double>(mappedNote - 60) / 12.0);
    const double sampleSeconds = static_cast<double>(sample.lengthFrames) / std::max(rateHz, 1.0);
    const double noteItTicks = static_cast<double>(effectiveEndTick - note.tick) /
                               static_cast<double>(std::max(timing_.tickScale, 1));
    const double noteSeconds = noteItTicks * (2.5 / static_cast<double>(itTempoAt(note.tick)));
    return noteSeconds + 0.005 >= sampleSeconds;
  }

  [[nodiscard]] std::size_t cellIndex(std::size_t track, int row) const noexcept {
    return static_cast<std::size_t>(row) * trackCount_ + track;
  }

  // Every placement goes through this so the report's quantisation error is the worst error over the
  // events that were actually written, not an estimate.
  int rowForPlacement(std::int32_t tick) {
    const int row = timing_.rowFor(tick);
    const int error = timing_.errorFor(tick);
    if (error > worstError_) worstError_ = error;
    if (row >= timing_.totalRows && tick <= timing_.lastTick) ++tally_.droppedByBudget;
    return row;
  }

  [[nodiscard]] static int combinedLevel(int volume, int expression) noexcept {
    return (volume * expression + 63) / 127;  // 0..127, the Player's volume x expression law
  }
  [[nodiscard]] static int levelToItVolume(int level127) noexcept {
    return clampInt((level127 * 64 + 63) / 127, 0, 64);
  }

  // A TRACK'S LEVEL IS CHANNEL STATE, AND THE VOLUME COLUMN DOES NOT HOLD CHANNEL STATE.
  //
  // The owner, 2026-12-01: "you're trying to set channel volume states using regular note velocity numbers. If
  // you're trying to set master volume you should be using the Mxy command. note velocity volume columns do change
  // volume for the note playing or the note velocity, but it DOES NOT remember the starting state when a new note
  // is played (at that point it plays the default volume of the instrument, which then scales from the default
  // volume set in the sample)".
  //
  // So the model's 0xA3 Volume / 0xA8 Expression / 0xA9 fade lanes — which are TRACK state, exactly what the
  // Player holds across notes — become `Mxx` (set channel volume, 0..64, persistent) on the row they happen, and
  // the note row's volume column stays reserved for a note's own velocity. A row whose effect column is already
  // taken by a command cannot carry the persistent value; that is counted (`channelVolumeSkipped`) and, where it is
  // safe (a note row with no velocity table), the old volume-column spelling is used as the fallback.
  struct ChannelVolumePoint {
    std::size_t track = 0;
    int row = 0;
    int value = 0;  // 0..64
  };
  std::vector<ChannelVolumePoint> channelVolumePoints_;

  void queueChannelVolume(std::size_t track, int level127, std::int32_t tick) {
    const int row = rowForPlacement(tick);
    if (row < 0 || row >= timing_.totalRows) return;
    channelVolumePoints_.push_back({track, row, levelToItVolume(level127)});
  }

  void flushChannelVolume() {
    if (channelVolumePoints_.empty()) return;
    std::stable_sort(channelVolumePoints_.begin(), channelVolumePoints_.end(),
                     [](const ChannelVolumePoint& a, const ChannelVolumePoint& b) {
                       if (a.track != b.track) return a.track < b.track;
                       return a.row < b.row;
                     });
    std::vector<ChannelVolumePoint> coalesced;
    coalesced.reserve(channelVolumePoints_.size());
    for (const ChannelVolumePoint& point : channelVolumePoints_) {
      if (!coalesced.empty() && coalesced.back().track == point.track &&
          coalesced.back().row == point.row) {
        coalesced.back().value = point.value;
      } else {
        coalesced.push_back(point);
      }
    }
    std::vector<int> lastEmitted(trackCount_, 64);
    const auto zLetter = static_cast<std::int16_t>(effectByte('Z'));
    for (std::size_t idx = 0; idx < coalesced.size(); ++idx) {
      const ChannelVolumePoint& point = coalesced[idx];
      if (point.track >= trackCount_ || point.row < 0 || point.row >= timing_.totalRows) continue;
      if (point.value == lastEmitted[point.track] && point.row > 0) continue;
      const int nextSameTrackRow =
          (idx + 1 < coalesced.size() && coalesced[idx + 1].track == point.track)
              ? coalesced[idx + 1].row
              : timing_.totalRows;
      Cell& cell = grid_[cellIndex(point.track, point.row)];
      bool placed = false;
      if (cell.effect == kNone || cell.effect == kEffectChannelVolume) {
        cell.effect = static_cast<std::int16_t>(kEffectChannelVolume);
        cell.param = static_cast<std::uint8_t>(point.value);
        placed = true;
      } else if (cell.effect == static_cast<std::int16_t>(kEffectPan) && cell.volume == kNone) {
        const int volPan = clampInt((static_cast<int>(cell.param) * 64 + 127) / 255, 0, 64);
        cell.volume = static_cast<std::int16_t>(128 + volPan);
        cell.effect = static_cast<std::int16_t>(kEffectChannelVolume);
        cell.param = static_cast<std::uint8_t>(point.value);
        placed = true;
      } else if (cell.effect == static_cast<std::int16_t>(kEffectGlide) && cell.volume == kNone) {
        cell.volume = kVolumeColumnPortaFast;
        cell.effect = static_cast<std::int16_t>(kEffectChannelVolume);
        cell.param = static_cast<std::uint8_t>(point.value);
        placed = true;
      } else if ((cell.effect == static_cast<std::int16_t>(kEffectFineVibrato) ||
                  cell.effect == static_cast<std::int16_t>(kEffectTremolo) ||
                  cell.effect == static_cast<std::int16_t>(kEffectPanbrello)) &&
                 cell.param != 0) {
        cell.effect = static_cast<std::int16_t>(kEffectChannelVolume);
        cell.param = static_cast<std::uint8_t>(point.value);
        placed = true;
      } else if (cell.effect == zLetter) {
        // Channel volume persists across notes: if a filter Zxx took this row, slide Zxx forward within
        // its 4-row placement window (without crossing another Zxx or a subsequent note) so Mxx lands exact.
        const int limit = std::min(timing_.totalRows, point.row + 4);
        for (int r = point.row + 1; r < limit; ++r) {
          Cell& target = grid_[cellIndex(point.track, r)];
          if (target.effect == zLetter || (target.note >= 0 && target.note < kNoteCut)) break;
          if (target.effect == kNone) {
            target.effect = cell.effect;
            target.param = cell.param;
            ++tally_.filterCellsMoved;
            cell.effect = static_cast<std::int16_t>(kEffectChannelVolume);
            cell.param = static_cast<std::uint8_t>(point.value);
            placed = true;
            break;
          }
        }
      }
      if (!placed && point.row == 0) {
        module_.header.channelVolume[point.track] =
            static_cast<std::uint8_t>(clampInt(point.value, 0, 64));
        placed = true;
      } else if (!placed) {
        const int limit = std::min({timing_.totalRows, point.row + 4, nextSameTrackRow});
        for (int r = point.row + 1; r < limit; ++r) {
          Cell& nextCell = grid_[cellIndex(point.track, r)];
          if (nextCell.effect == kNone) {
            nextCell.effect = static_cast<std::int16_t>(kEffectChannelVolume);
            nextCell.param = static_cast<std::uint8_t>(point.value);
            placed = true;
            break;
          }
        }
      }
      if (placed) {
        lastEmitted[point.track] = point.value;
        ++tally_.channelVolumeCells;
      } else {
        ++tally_.channelVolumeSkipped;
      }
    }
    channelVolumePoints_.clear();
  }

  // 0xA9 ExpressionFade: the Player emits `steps = clamp(length,1,64)` instantaneous values. Writing one Set
  // Volume cell per ROW the fade covers is the same ramp at the module's own resolution.
  // 0xA9 ExpressionFade: one Set Volume cell per ROW the fade covers, each carrying the Player's level at
  // that row's tick (the latest step cue at or before it — `expressionAt`), so the rows and the notes
  // under the fade read the same law.
  void placeVolumeFade(std::size_t track, TrackState& state, std::int32_t tick, int length) {
    const int startRow = rowForPlacement(tick);
    const int endRow = rowForPlacement(tick + length);
    // 0xA9 ExpressionFade belongs to Expression (`Dxy` / `vXX`), keeping `Mxx` reserved for 0xA3 channel
    // volume state. When `useChannelVolumeMode_` carries 0xA3 in `Mxx`, scale by `activeNoteVelocity` alone
    // so `Mxx` is not squared; in single-lane SNES mode (`!useChannelVolumeMode_`), scale by static `volume`.
    const auto fadeLevel127 = [&](std::int32_t rowTick) {
      const int expr = expressionAt(state, rowTick);
      return useChannelVolumeMode_ ? combinedLevel(state.activeNoteVelocity, expr)
                                   : combinedLevel(state.volume, expr);
    };
    int curVol = levelToItVolume(useChannelVolumeMode_
                                     ? combinedLevel(state.activeNoteVelocity, state.expression)
                                     : combinedLevel(state.volume, state.expression));
    for (int row = startRow + 1; row <= endRow && row < timing_.totalRows; ++row) {
      const std::int32_t rowTick = static_cast<std::int32_t>(row) * timing_.rowTicks;
      const int targetVol = levelToItVolume(fadeLevel127(rowTick));
      const int delta = targetVol - curVol;
      if (delta == 0) continue;
      Cell& cell = grid_[cellIndex(track, row)];
      if (cell.effect == kNone && timing_.speed > 1) {
        const int absDelta = std::abs(delta);
        const int slideTicks = std::max(timing_.speed - 1, 1);
        // A fine slide moves n in one step; a normal slide moves n each of `slideTicks` ticks. Both are
        // approximations of the source's linear ramp; pick the closer one, fine on a tie so it undershoots
        // rather than overshoots.
        const int fineN = std::min(absDelta, 14);
        const int fineParam = delta < 0 ? (0xF0 | fineN) : ((fineN << 4) | 0x0F);
        const int fineStep = fineN;
        const int normalN = clampInt((absDelta + slideTicks / 2) / slideTicks, 1, 14);
        const int normalParam = delta < 0 ? normalN : (normalN << 4);
        const int normalStep = normalN * slideTicks;
        const bool useFine = std::abs(absDelta - fineStep) <= std::abs(absDelta - normalStep);
        const int param = useFine ? fineParam : normalParam;
        const int actualStep = useFine ? fineStep : normalStep;
        cell.effect = static_cast<std::int16_t>(kEffectVolumeSlide);
        cell.param = static_cast<std::uint8_t>(param);
        curVol += delta > 0 ? actualStep : -actualStep;
        state.lastWrittenVolume = clampInt(curVol, 0, 64);
      } else if (cell.volume == kNone) {
        cell.volume = static_cast<std::int16_t>(clampInt(targetVol, 0, 64));
        curVol = targetVol;
        state.lastWrittenVolume = curVol;
      }
    }
  }

  // The expression the Player has applied at `tick`: the latest point (an 0xA8 set or an 0xA9 step cue)
  // at or before it, else the track's initial level.
  [[nodiscard]] static int expressionAt(const TrackState& state, std::int32_t tick) {
    const auto it = state.expressionPoints.upper_bound(tick);
    if (it == state.expressionPoints.begin()) return 127;
    return std::prev(it)->second;
  }

  void placePanCell(std::size_t track, int pan127, std::int32_t tick) {
    const int row = rowForPlacement(tick);
    if (row < 0 || row >= timing_.totalRows) return;
    // IT's Xxx is 0..255 with centre at 128; the model's pan is 0..127 with centre at 64, so x2 is the exact
    // linear map and centre lands on centre.
    const int itPan = clampInt(pan127 * 2, 0, 255);
    Cell& cell = grid_[cellIndex(track, row)];
    if (cell.effect == kNone || cell.effect == static_cast<std::int16_t>(kEffectPan)) {
      cell.effect = static_cast<std::int16_t>(kEffectPan);
      cell.param = static_cast<std::uint8_t>(itPan);
      ++tally_.panCells;
      return;
    }
    if (cell.volume == kNone) {
      // IT's volume-column pan: 128..192 maps 0..64 (centre 160). Fallback for a taken effect column.
      const int volumePan = clampInt((pan127 * 64 + 63) / 127, 0, 64);
      cell.volume = static_cast<std::int16_t>(128 + volumePan);
      ++tally_.panCells;
      return;
    }
    ++tally_.effectColumnConflicts;
  }

  void placePanFade(std::size_t track, std::int32_t tick, int length, int target, int startPan) {
    const int startRow = rowForPlacement(tick);
    const int endRow = rowForPlacement(tick + length);
    for (int row = startRow + 1; row <= endRow && row < timing_.totalRows; ++row) {
      const std::int32_t rowTick = static_cast<std::int32_t>(row) * timing_.rowTicks;
      int step = static_cast<int>((static_cast<std::int64_t>(rowTick - tick) * 64) /
                                  static_cast<std::int64_t>(length));
      step = clampInt(step, 0, 64);
      placePanCell(track, startPan + (target - startPan) * step / 64, rowTick);
    }
  }

  // ---- the per-note LFO rows (the user's 2026-11-07 correction) --------------------------------
  //
  // IT's Hxy/Uxy/Rxy/Yxy keep sounding only while the pattern (re)sets the command, and the waveform
  // lives in a separate S3x/S4x/S5x command that must be planted BEFORE the run's first row (ITTECH.TXT's
  // waveform tables; the importer reads the same bytes back into the 0xB4/0xB8/0xBC shape operand). The
  // AKAO delay is PER-NOTE on the Player — the vibrato restarts at every key-on — so the command rows are
  // the NOTES' rows: each armed note records one segment starting at its onset plus the delay, and the
  // flush after the walk fills exactly those rows. Nothing floods the gaps, and the delay is kept.

  // An off event inside the last note's span cuts that note's LFO short at the off tick.
  static void truncateLfoSegment(std::vector<LfoSegment>& segments, std::int32_t tick) {
    if (segments.empty()) return;
    LfoSegment& last = segments.back();
    if (last.endTick > tick) last.endTick = tick;
  }

  // The waveform command goes on the row BEFORE the run starts (the user: "you might need to set the LFO
  // shape BEFORE the effect plays"). Sine needs nothing — it is IT's power-on waveform.
  void placeLfoWaveform(std::size_t track, int firstRow, std::uint8_t effect, int waveform) {
    const int sub = effect == static_cast<std::uint8_t>(kEffectFineVibrato) ? kSpecialVibratoWave
                    : effect == static_cast<std::uint8_t>(kEffectTremolo)   ? kSpecialTremoloWave
                                                                            : kSpecialPanbrelloWave;
    const std::uint8_t param = static_cast<std::uint8_t>((sub << 4) | (waveform & 3));
    if (firstRow > 0 && putEffectCell(track, firstRow - 1, kEffectSpecial, param)) return;
    ++tally_.effectColumnConflicts;  // no free row before the run: IT keeps its default waveform
  }

  // The AKAO LFO rate operand is converted through the tree's own `lfoRateHzForCode` and then into IT's
  // Hxy/Uxy/Rxy speed. Vibrato/tremolo advance a 256-entry table by speed*4 per tick, so one cycle is
  // 64/speed ticks and speed = hz*64*secondsPerTick. PANBRELLO IS FOUR TIMES SLOWER (a 1024-entry table):
  // speed = hz*256*tick. The vibrato rides Uxy (the user's 2026-11-07 ask: "better fine tuning for the
  // vibrato depth ramp" — U's depth nibble is four times finer than H's), falling back to H only when the
  // AKAO depth needs more than U's 15 nibble steps can carry (a clamped U would under-vibrato; H still
  // fits). The depth goes through `it_lfo_map.h`'s inverse of the importer's own depth mapping, so a
  // module the importer armed at depth code D round-trips to the nibble that re-imports to the same
  // audible depth (the importer reads U's depth as y, H's as y*4).
  void placeLfoCell(std::size_t track, int row, std::uint8_t effect, int rate, int shape, int depth) {
    const std::int32_t rowTick = static_cast<std::int32_t>(row) * timing_.rowTicks;
    const double hz = play::lfoRateHzForCode(rate, shape);
    const double secondsPerTick = 2.5 / static_cast<double>(itTempoAt(rowTick));
    const double tableTicks = effect == static_cast<std::uint8_t>(kEffectPanbrello) ? 256.0 : 64.0;
    const int speed = clampInt(static_cast<int>(std::lround(hz * tableTicks * secondsPerTick)), 1, 15);
    std::uint8_t letter = effect;
    int scaledDepth = 0;
    if (depth > 0) {
      if (effect == kEffectFineVibrato) {
        const int uDepth = itUDepthForAkaoVibratoDepth(depth);
        if (uDepth < 15 || itHDepthForAkaoVibratoDepth(depth) >= 15) {
          scaledDepth = uDepth;  // U fits, or H saturates too and U is still the finer ramp
        } else {
          letter = kEffectVibrato;  // deep vibrato: H's coarser nibble carries it, U would clamp
          scaledDepth = itHDepthForAkaoVibratoDepth(depth);
        }
      } else {
        scaledDepth = itTremoloDepthForAkaoDepth(depth);
      }
      scaledDepth = clampInt(scaledDepth, 1, 15);
    }
    Cell& cell = grid_[cellIndex(track, row)];
    const std::uint8_t param = static_cast<std::uint8_t>((speed << 4) | scaledDepth);
    if (cell.effect == kNone || cell.effect == static_cast<std::int16_t>(letter)) {
      cell.effect = static_cast<std::int16_t>(letter);
      cell.param = param;
    } else {
      ++tally_.effectColumnConflicts;  // the LFO pauses on this row: one effect column per cell
    }
  }

  void fillLfoSegments(std::size_t track, const std::vector<LfoSegment>& segments,
                       std::uint8_t effect, int& writtenWave) {
    for (const LfoSegment& segment : segments) {
      const int firstRow = timing_.rowFloorFor(segment.startTick);
      const int lastRow = timing_.rowFloorFor(std::max(segment.endTick - 1, segment.startTick));
      const int waveform = itWaveformForAkaoShape(segment.shape);
      if (waveform != writtenWave) {
        writtenWave = waveform;
        if (waveform != 0) placeLfoWaveform(track, firstRow, effect, waveform);
      }
      // THE DEPTH RAMP (the user's 2026-11-07 correction: "it starts when the delay period is up and
      // then it gradually gets deeper to the deeper depth with the ramp"). The AKAO waveform IS that
      // ramp for the common shapes - shape 6, 976 of 1077 FF7 vibrato events, plays its loopStart
      // entries once (a rise) before looping at its loudest sub-cycle - while IT's sine starts at full
      // depth on its first tick. So the vibrato's depth nibble ramps from 1 to full across the form's
      // pre-loop span; a form with no pre-loop span starts at full depth immediately.
      double rampSeconds = 0.0;
      if (effect == kEffectFineVibrato) {
        const play::LfoForm* form = play::lfoForm(static_cast<unsigned>(segment.shape));
        const double rateHz = play::lfoRateHzForCode(segment.rate, segment.shape);
        if (form != nullptr && form->count > 3 && form->loopStart > 0 && rateHz > 0.0) {
          const double loopLength = static_cast<double>(form->count - 3 - form->loopStart);
          if (loopLength > 0.0) {
            rampSeconds = static_cast<double>(form->loopStart) / (rateHz * loopLength);
          }
        }
      }
      const double secondsPerModelTick =
          60.0 / (static_cast<double>(std::max(report_.initialBpm, 1.0)) *
                  static_cast<double>(timing_.ppqn));
      for (int row = firstRow; row <= lastRow; ++row) {
        if (row < 0 || row >= timing_.totalRows) continue;
        int depth = segment.depth;
        if (rampSeconds > 0.0 && depth > 1) {
          const double sinceStart =
              (static_cast<double>(row * timing_.rowTicks - segment.startTick)) * secondsPerModelTick;
          if (sinceStart < rampSeconds) {
            depth = clampInt(
                static_cast<int>(std::lround(1.0 + (depth - 1) * (sinceStart / rampSeconds))), 1, depth);
          }
        }
        placeLfoCell(track, row, effect, segment.rate, segment.shape, depth);
      }
    }
  }

  void placeLfoOff(std::size_t track, std::int32_t tick, std::uint8_t effect, const char* note) {
    const int row = rowForPlacement(tick);
    if (row < 0 || row >= timing_.totalRows) return;
    Cell& cell = grid_[cellIndex(track, row)];
    if (cell.effect == kNone || cell.effect == static_cast<std::int16_t>(effect)) {
      cell.effect = static_cast<std::int16_t>(effect);
      cell.param = 0;  // y = 0: no depth, which is IT's "off" for H/U/R/Y
    } else {
      ++tally_.effectColumnConflicts;
    }
    (void)note;
  }

  [[nodiscard]] int itTempoAt(std::int32_t tick) const {
    int tempo = report_.initialTempo;
    for (const TempoPoint& point : tempoMap_) {
      if (point.tick <= tick) {
        tempo = itTempoForBpm(point.bpm, timing_.ppqn, timing_.tickScale);
      } else {
        break;
      }
    }
    return tempo > 0 ? tempo : 125;
  }

  void placeNote(std::size_t track, TrackState& state, const std::vector<Event>& events,
                 std::size_t eventIndex, const Event& event, std::vector<PendingNote>& pending) {
    // THE SUB-ROW NOTE (the user's 2026-11-06 item 2). On a coarse row grid the note's exact tick is
    // row*rowTicks + rem, and IT's note delay (SDx) holds the onset x IT ticks past the row — so the note
    // lands on the FLOOR row with SD rem, not on a rounded row. When the delay cannot be written (the
    // column is taken, or the distance exceeds SDx's 15-tick reach) the note falls back to its rounded
    // row, the pre-SD behaviour, and the approximation is counted.
    int row = timing_.rowFloorFor(event.tick);
    int delay = timing_.subRowDelayFor(event.tick);
    if (delay > 15 || delay >= timing_.speed) {
      delay = 0;
      row = rowForPlacement(event.tick);
      ++tally_.noteDelayConflicts;
    }
    if (row < 0 || row >= timing_.totalRows) return;
    int noteKey = event.key;
    const int pendingOnsetBend =
        (state.pendingOnsetBendTick == event.tick) ? state.pendingOnsetBendSemitones : 0;
    state.pendingOnsetBendSemitones = 0;
    state.pendingOnsetBendTick = -1;
    double onsetPitchOffset = 0.0;
    double initialPitchResidual = 0.0;
    const bool melodicNote =
        state.drumKit < 0 &&
        !(track < sequence_.tracks.size() &&
          sequence_.tracks[track].voiceKind == codec::akao::VoiceKind::Percussion);
    if (!sequence_.itNoteCutMarkers) {
      onsetPitchOffset = state.transposeSemitones + state.tuningSemitones;
      if (melodicNote && std::fabs(onsetPitchOffset) > 1e-6) {
        const int wholeShift = static_cast<int>(std::lround(onsetPitchOffset));
        noteKey += wholeShift;
        initialPitchResidual = onsetPitchOffset - static_cast<double>(wholeShift);
      }
      if (melodicNote && pendingOnsetBend != 0) {
        noteKey = clampInt(noteKey + pendingOnsetBend, 0, 127);
      }
    }
    state.activeNoteKey = melodicNote ? clampInt(noteKey, 0, 127) : event.key;
    state.activeNoteRow = row;
    state.activeNoteTick = event.tick;
    // The IT-note mapping is it_bank.h's law (IT note + kItNoteModelKeyOffset == model key); the clamp is
    // the pattern cell's 0..119 space, and a model key outside it is counted rather than silently dropped.
    const int rawNote = itNoteForModelKey(noteKey);
    const int clampedKey = clampInt(rawNote, kNoteMin, kNoteMax);
    if (clampedKey != rawNote) ++tally_.keysClamped;

    Cell& cell = grid_[cellIndex(track, row)];
    if (cell.note != kNone) ++tally_.rowCollisions;  // quantisation put two notes on one row/channel
    cell.note = static_cast<std::int16_t>(clampedKey);

    // A NOTE INSIDE A 0xCC SLUR RUN IS A GLIDE TARGET, NOT A RE-ATTACK. The first note of the run attacks
    // normally; every later one becomes `G FF` (tone portamento to the target at IT's fastest slide) with NO
    // instrument column, so the sounding sample keeps running into the new pitch — the AKAO slur's behaviour.
    // A program change inside the run cannot glide (the sample must change), so that note re-attacks and the
    // approximation is counted rather than hidden.
    // THE PLAYER'S LAW, exactly (the user's 2026-11-07 report: slurs still missing after the CC fix —
    // the old "first note of the run attacks" counter is NOT what the Player does: the importer bakes
    // the CC immediately before each GFF/G9 target, so the note after the CC IS the target, gliding
    // from the note before it).
    const bool glideTarget = state.slur && state.prevNoteEnd >= event.tick;
    const bool glideKeepsSample = glideTarget && state.lastNoteProgram == state.program;

    // THE EFFECT COLUMN'S PRIORITY (the user's 2026-11-07 system): THE SLUR WINS. A lost glide is a
    // re-attack — audible articulation change; a lost note delay is sub-row timing (at most a row early).
    // So a glide target's G FF is written BEFORE the SDx, and a delayed onset whose row carries the glide
    // quantises to the row start. Measured on Awakening: every slur target's G lost its column to the
    // onset's SDx, and the volume column held a velocity, so all 24 slurs vanished.
    if (delay > 0 && !glideKeepsSample) {
      if (putEffectCell(track, row, kEffectSpecial,
                        static_cast<std::uint8_t>((kSpecialNoteDelay << 4) | delay))) {
        ++tally_.noteDelays;
      } else {
        ++tally_.noteDelayConflicts;  // the note quantises to the row start (up to a row early)
      }
    }

    bool glideNeedsVolumeColumn = false;
    if (glideKeepsSample && state.lastPendingIndex < pending.size()) {
      // The note this one glides FROM must keep sounding: its own end-cut would land on or before this
      // row and kill the voice the glide retunes (at fine speeds the driver's 2-tick-early end is a
      // separate row). The Player retargets that note's off to the glide target's end; so does this.
      pending[state.lastPendingIndex].heldIntoGlide = true;
    }
    if (glideKeepsSample) {
      // THE SLUR TAKES THE ROW'S COLUMN BY FORCE (the user's priority system, same arithmetic as the
      // cuts and the Q runs): a pan cell on a glide row is a per-note repeat of the channel's state —
      // the pan value persists — while a lost glide is a re-attack. Measured on Awakening: 321 varying
      // pan cells took every glide row's column and all 24 slurs vanished.
      if (cell.effect != kNone && cell.effect != static_cast<std::int16_t>(kEffectGlide)) {
        ++tally_.glideOverriddenEffects;
      }
      cell.effect = static_cast<std::int16_t>(kEffectGlide);
      cell.param = 0xFF;
      ++tally_.glideCells;
    } else {
      // The SDx above already covered this note (it runs for every non-glide onset); a program change
      // inside the run only costs the glide, counted below.
      if (glideTarget) ++tally_.glideApproximations;
      // A NOTE ON A DRUM KIT plays the KIT RECORD for its drum key (note % 12), not the track's melodic
      // program — the Player's own resolution (player.cpp: the record's articulation at the record's
      // relUnityKey pitch, its attenuation and pan). The writer used to send these through the melodic
      // program, so drums sounded the wrong sample (the user: "not using the alternate articulations").
      const Sequence::DrumRecord* drum = nullptr;
      if (state.drumKit >= 0 && static_cast<std::size_t>(state.drumKit) < sequence_.drumKits.size()) {
        const auto& kit = sequence_.drumKits[static_cast<std::size_t>(state.drumKit)];
        const auto& record = kit.records[static_cast<std::size_t>(((event.key % 12) + 12) % 12)];
        if (record.used) drum = &record;
      }
      // A PERCUSSION TRACK'S KEY SELECTS A BANK KIT ROW (2026-11-21, the owner's "samples are still wrong
      // when converted to IT"). AKAO's kit is the 0xEC overlay handled just above, but the GameCube/Wii target
      // bake has no 0xEC: it publishes each kit piece as its OWN ARTICULATION carrying `percussionIndex` (the
      // JAudio Perc key the piece answers), addressed from a sequence through `programMap[64 + key]`. That
      // program convention only reaches 64 keys, and TP `shop04.bms`'s kit runs 30..100, so nothing in the
      // canonical model ever selects those rows - every drum note played the track's MELODIC slot transposed.
      // MEASURED on `shop04` before this: 663 of 876 notes are on percussion tracks and all of them went to
      // one of the four melodic samples. Impulse Tracker needs no program convention at all - the instrument
      // column addresses any instrument - so the kit row is selected directly here, by the bank's own
      // `percussionIndex`, and the note is forced to the row's unity pitch (a kick is a kick whatever key
      // triggered it, the same law the overlay path above applies through `relUnityKey`).
      const play::AkaoArticulation* kitRow = nullptr;
      int kitRowArticulation = -1;
      if (drum == nullptr && track < sequence_.tracks.size() &&
          sequence_.tracks[track].voiceKind == codec::akao::VoiceKind::Percussion) {
        kitRowArticulation = bankKitRowFor(event.key);
        if (kitRowArticulation >= 0) kitRow = &bank_.articulations[static_cast<std::size_t>(kitRowArticulation)];
      }
      const bool percussionTrack =
          track < sequence_.tracks.size() &&
          sequence_.tracks[track].voiceKind == codec::akao::VoiceKind::Percussion;
      // A GROUPED KIT WINS OVER THE PER-PIECE SHAPES. `bakeHubMaterialToAkaoBank` publishes a kit BOTH as drum
      // records / `percussionIndex` rows (the legacy shape) AND as one grouped instrument with a key map (the shape
      // the editor plays). Measured on shop04 while the per-piece shapes were allowed to win: 559 of 559 percussion
      // notes were written at ONE unity pitch, so every piece played the wave at IT 66 - the owner's "still using
      // wrong samples". The key map selects the piece, so when the bank groups the kit the note keeps its key.
      const bool groupedKitHere = percussionTrack && programIsGroupedKit(state.program);
      if (groupedKitHere) {
        drum = nullptr;
        kitRow = nullptr;
        kitRowArticulation = -1;
      }
      int instrument = drum != nullptr ? drumInstrumentFor(*drum) : 0;
      if (drum == nullptr) {
        // N64/Conker's BANK layout is also marked `drum`, but its notes live on MELODIC tracks and the
        // program selects the articulation; the key only supplies that row's transposition. At two DK Rap
        // events the key and the stored program disagree about the kit whose row should sound (notes 56 and
        // 57 of pattern 11 against the kit-key-70 program): the key map would pick another sample there.
        // Keep program authority for a drum layout on a melodic track; key-selected regions remain the rule
        // for melodic layouts and for a grouped kit actually played through a percussion track.
        const bool programSelectsSample =
            !percussionTrack && drumLayoutForProgram(state.program) != nullptr;
        instrument = kitRow != nullptr ? kitInstrumentForBankRow(kitRowArticulation)
                                       : instrumentForStreamNote(state.program, clampedKey,
                                                                 programSelectsSample);
      }
      // THE TRACK'S OWN ENVELOPE, when the sequence states one that differs from the bank row's (see
      // `envelopeVariantFor`). A kit row and a drum record carry their own register on the row, so they keep it.
      //
      // NOT WHEN THE MODEL IS THE SONG'S OWN ENVELOPE SOURCE: an `.it` import carries each instrument's envelope
      // in the MODEL (`config::Instrument::envelopes`, docs/221) and also bakes the same fields into 0xAD..0xBF
      // events, so comparing against the bank row would find a difference that is not one and copy every
      // instrument — measured: the "rocksolid" round trip lost 63 cutoff and 2 resonance commands because the
      // copies pushed instruments out of the module's ceiling.
      const std::size_t baseArticulation = resolveArticulation(state.program);
      if (instrument > 0 && drum == nullptr && kitRow == nullptr && state.noAttack) {
        instrument = noAttackInstrumentFor(instrument, baseArticulation);
      }
      const bool fromModelTrackerEnv =
          instrument >= 1 &&
          static_cast<std::size_t>(instrument) <= instrumentFromModelEnvelopes_.size() &&
          instrumentFromModelEnvelopes_[static_cast<std::size_t>(instrument - 1)] != 0;
      if (instrument > 0 && drum == nullptr && kitRow == nullptr && state.adsrKnown &&
          !fromModelTrackerEnv) {
        const std::array<std::uint8_t, 8> baseAdsr =
            static_cast<std::size_t>(instrument) <= instrumentEffectiveAdsr_.size()
                ? instrumentEffectiveAdsr_[static_cast<std::size_t>(instrument - 1)]
                : baseAdsrFieldsForProgram(state.program);
        if (baseAdsr != state.adsr) {
          const int variant = envelopeVariantFor(instrument, state.adsr);
          if (variant != instrument) {
            instrument = variant;
            ++tally_.notesWithTrackEnvelope;
          }
        }
      }
      if (instrument > 0) {
        cell.instrument = static_cast<std::int16_t>(instrument);
        if (drum != nullptr) {
          // THE RECORD'S PITCH: the note's written key is forced to the record's relUnityKey through the
          // IT-note mapping (a kick is a kick whatever note triggered it — the Player's law).
          cell.note = static_cast<std::int16_t>(
              clampInt(itNoteForModelKey(drum->relUnityKey != 0 ? drum->relUnityKey : 60),
                       kNoteMin, kNoteMax));
          ++tally_.drumNotes;
        } else if (kitRow != nullptr) {
          // THE BANK ROW'S UNITY PITCH: the articulation's own `drumUnityKey` is the model key at which the
          // wave's recorded rate plays, so the instrument's 1:1 map sounds the piece untransposed there.
          const int unityKey = kitRow->drumUnityKey >= 0 ? kitRow->drumUnityKey : kitRow->unityKey;
          cell.note = static_cast<std::int16_t>(
              clampInt(itNoteForModelKey(unityKey), kNoteMin, kNoteMax));
          ++tally_.drumNotes;
          ++tally_.bankKitNotes;
        } else if (track < sequence_.tracks.size() &&
                   sequence_.tracks[track].voiceKind == codec::akao::VoiceKind::Percussion) {
          // A GROUPED KIT: the instrument's KEY MAP is the piece selector, so the note must be the key the source
          // names. Measured on Twilight Princess `shop04` before this: 559 percussion notes were written at ONE
          // pitch (IT 66) while the kit's map carried a different wave for every key, so every drum piece played
          // the wave at key 66 - "it's still using all the wrong samples" (docs/233 §233.11).
          cell.note = static_cast<std::int16_t>(clampedKey);  // `clampedKey` is ALREADY the IT note
          ++tally_.drumNotes;
          ++tally_.groupedKitNotes;
        }
      } else {
        ++tally_.notesWithoutInstrument;
      }
    }
    if (state.slur) ++state.slurNotes;
    state.lastNoteProgram = state.program;

    // THE TWO CONCEPTS THE MODEL KEEPS APART, AND IT'S VOLUME COLUMN DOES NOT.
    //
    // `NoteVelocities` is the editor's per-note velocity (a side table, no sequence byte). `0xA3`/`0xA8`
    // Level is the sequence's own amplitude automation. IT has ONE volume-column byte and its tracker
    // semantics are "the note's volume", which an importer reasonably reads as BOTH the note's level and its
    // per-note velocity (it_import does: Set Volume -> noteVolume AND -> NoteVelocities). Folding the level
    // into that byte turns baked envelope/amplitude automation into velocity entries on re-import — measured
    // on the corpus: ff6_troian 312 -> 699, smw_airship 253 -> 1375, turittl 2943 -> 4809.
    //
    // So when the caller supplies the velocity table, the note row's volume column carries ONLY the
    // velocity: `round(velocity * 64 / 127)`, empty when the velocity is the default 127 (IT then keeps the
    // instrument's default, which is the model's neutral level for such a note). The sequence's level
    // automation is still written as Set Volume cells at its OWN ticks (see placeVolumeCell), so the two
    // directions stay separate; for an IT-imported model they are two views of the same original byte and
    // the round trip is exact.
    // Per-note velocity combines with 0xA8 Expression in IT's volume column (`vXX`), while `Mxx` carries
    // 0xA3 channel volume state (`useChannelVolumeMode_ = true`). Leaving `64` as `kNone` relies on IT's
    // sample/instrument default of 64.
    const int tableVelocity = velocities_ != nullptr
                                  ? clampInt(velocities_->get(static_cast<std::uint8_t>(track), event.offset), 1,
                                             edit::NoteVelocities::kMax)
                                  : edit::NoteVelocities::kDefault;
    const int velocity = tableVelocity != edit::NoteVelocities::kDefault
                             ? tableVelocity
                             : (event.velocity > 0 ? clampInt(event.velocity, 1, 127)
                                                   : edit::NoteVelocities::kDefault);
    state.activeNoteVelocity = velocity;
    if (velocity != edit::NoteVelocities::kDefault) ++tally_.velocitiesFolded;
    const int expr = expressionAt(state, event.tick);
    const int level127 = useChannelVolumeMode_
                             ? combinedLevel(velocity, expr)
                             : combinedLevel(velocity, combinedLevel(state.volume, expr));
    const int vol = levelToItVolume(level127);
    cell.volume = vol != 64 ? static_cast<std::int16_t>(vol) : kNone;
    state.lastWrittenVolume = vol;
    // THE GLIDE'S SECOND COLUMN, resolved now that the volume byte's fate is known. The volume column's
    // tone portamento is ITTECH.TXT's byte 193..202; 202 is the fastest slide the SlideTable holds (255),
    // what the user calls "volume column G9". A glide note carries no instrument column. In the
    // FF7-shaped export the glide WINS over the row's level byte (a re-attacked slur is a far bigger
    // defect than one note at the carried level; the displacement is counted); in the velocity-table
    // export the per-note velocity is the IT driver's own lane and is never displaced, so the glide only
    // takes a free volume byte.
    if (glideNeedsVolumeColumn) {
      if (cell.volume == kNone) {
        cell.volume = kVolumeColumnPortaFast;
        ++tally_.glideCells;
      } else if (velocities_ == nullptr) {
        cell.volume = kVolumeColumnPortaFast;
        ++tally_.glideCells;
        ++tally_.glideVolumeDisplaced;
      } else {
        ++tally_.glideApproximations;  // both columns taken: the note re-attacks
      }
    }
    // THE SOURCE'S KEY-TRACKED CORNER FOR THIS NOTE (docs/220 §6d). Every note needs its own Zxx because a
    // tracker's cutoff cannot follow the key: the same CC34 on a bass note and on a lead states different
    // corners, and this is the one place the writer knows which note a command is about. Placed last so the
    // glide and the note delay keep their columns (a lost glide is an articulation change; a corner up to three
    // rows late is a few milliseconds).
    if (options_.filterCutoffKeyTracked) {
      placeKeyTrackedFilter(track, state, state.activeNoteKey, event.tick);
    }
    ++tally_.notes;

    PendingNote note;
    note.track = track;
    note.row = row;
    note.key = clampedKey;
    note.instrument = cell.instrument > 0
                          ? static_cast<int>(cell.instrument)
                          : instrumentForStreamNote(state.program, clampedKey);
    note.tick = event.tick;
    note.slurred = state.slur;
    note.onsetPitchSemitones = onsetPitchOffset;
    note.initialPitchResidual = initialPitchResidual;
    const std::int32_t audible = codec::akao::audibleTicksOfNote(events, eventIndex);
    note.endTick = event.tick + std::max<std::int32_t>(audible, 1);
    state.activeNoteEndTick = note.endTick;
    // The Player's prevNoteEnd: the note's OWN duration (ties are not part of the slur test there).
    state.prevNoteEnd = event.tick + std::max<std::int32_t>(event.duration, 1);
    // THE PER-NOTE LFO SEGMENTS (the user's 2026-11-07 correction): the AKAO delay restarts at every
    // key-on, so each armed note gets its own sounding span — onset plus delay, through the note's
    // audible end. A depth change mid-note is an approximation here (the segment snapshots the depth the
    // note started with); the census has arms before or at onsets, so this is the common case exactly.
    if (state.vibratoArmed) {
      state.vibratoSegments.push_back(
          {event.tick + state.vibratoDelay, note.endTick, state.vibratoRate, state.vibratoShape,
           state.vibratoDepth});
    }
    if (state.tremoloArmed) {
      state.tremoloSegments.push_back(
          {event.tick + state.tremoloDelay, note.endTick, state.tremoloRate, state.tremoloShape,
           state.tremoloDepth});
    }
    if (state.panLfoArmed) {
      state.panSegments.push_back(
          {event.tick, note.endTick, state.panRate, state.panShape, state.panDepth});
    }
    pending.push_back(note);
    state.lastPendingIndex = pending.size() - 1;
  }

  // Put one effect byte in a row's effect column, with no fallback: used where losing the cell would change
  // the meaning (the slur glide) rather than where a second-best column exists (pan).
  bool putEffectCell(std::size_t track, int row, std::uint8_t effect, std::uint8_t param) {
    Cell& cell = grid_[cellIndex(track, row)];
    if (cell.effect != kNone && cell.effect != static_cast<std::int16_t>(effect)) return false;
    cell.effect = static_cast<std::int16_t>(effect);
    cell.param = param;
    return true;
  }

  // THE TRACKER FILTER (docs/221): one `Zxx` cell. Cutoff is `Z00`-`Z7F`; resonance is `Z80`-`ZFF`
  // because the writer's own macro configuration maps each fixed macro to the same resonance value, so
  // `Z(0x80 + r)` sets resonance r exactly. The effect column is shared with every other command: the
  // cell prefers its own row, then the next three rows (a tracker keeps the command in force), and only a
  // genuinely occupied run is counted as a conflict.
  //
  // Returns true when the command is IN FORCE after the call (written now, or already there with the same
  // value), false when the column could not take it. The key-tracked path below uses this to remember the
  // corner the MODULE has rather than the corner it meant to write.
  bool placeFilterCell(std::size_t track, bool cutoff, int value, std::int32_t tick) {
    const int firstRow = rowForPlacement(tick);
    if (firstRow < 0 || firstRow >= timing_.totalRows) return false;
    const std::uint8_t letter = effectByte('Z');
    const std::uint8_t param =
        static_cast<std::uint8_t>(cutoff ? clampInt(value, 0, 127) : (0x80 | clampInt(value, 0, 127)));
    const int limit = std::min(timing_.totalRows, firstRow + 4);
    for (int row = firstRow; row < limit; ++row) {
      Cell& cell = grid_[cellIndex(track, row)];
      if (cell.effect == kNone) {
        cell.effect = static_cast<std::int16_t>(letter);
        cell.param = param;
        ++tally_.filterCells;
        if (row != firstRow) ++tally_.filterCellsMoved;
        return true;
      }
      if (cell.effect == static_cast<std::int16_t>(letter) && cell.param == param) {
        return true;  // the row already carries this exact filter command
      }
    }
    ++tally_.filterColumnConflicts;
    return false;
  }

  // THE IT VALUE FOR A FREQUENCY (2026-12-03): the exact inverse of the player's `itCutoffHzForValue`, so a
  // corner written here sounds at the corner the source stated when the module is played by the calibrated
  // filter. Rounding to the nearest Z is a 1/48-octave grid (`2^(1/24)` = 3 %, 50 cents per unit, <= 25 cents
  // of error), which is finer than the source's own semitone (100 cent) command resolution.
  [[nodiscard]] static int itValueForCutoffHz(double hz) noexcept {
    const double reference = play::ResonantFilter::itCutoffHzForValue(0.0);
    const double value = 24.0 * std::log2(std::max(hz, 1.0) / reference);
    return clampInt(static_cast<int>(std::lround(value)), 0, 127);
  }

  // THE SOURCE'S OWN KEY REFERENCE for a key-tracked law. `unityKey - fine/100` is the key that plays the
  // sample at its natural rate only when every row is stored at 44100; the N64 bank stores at the source rate
  // and folds the difference into the unity key, so that fold is undone here - the same identity
  // `N64NativeSample::rootKeyFull` uses (`n64_bank.cpp`, the key the N64 engine itself key-tracks against).
  [[nodiscard]] static double sourceBaseKey(const play::AkaoArticulation& articulation) noexcept {
    const double rate =
        articulation.storedRateHz > 0 ? static_cast<double>(articulation.storedRateHz) : 44100.0;
    return static_cast<double>(articulation.unityKey) -
           static_cast<double>(articulation.fineTuneCents) / 100.0 + 12.0 * std::log2(rate / 44100.0);
  }

  // ONE KEY-TRACKED FILTER COMMAND, CONVERTED (docs/220 §6d). `key` is the model key of the note the command
  // applies to and `cc34` the driver's channel value:
  //     fc = 440 * 2^((key - keyBase + CC34 - 64) / 12)      (n_cspctrl.c, `__n_cspRefreshFilter`)
  // `clamped` reports that the corner lies outside IT's 130.8 Hz..5.12 kHz band, which is a real loss (IT has
  // 5.3 octaves of cutoff where the driver has 10.7) and is counted rather than hidden.
  [[nodiscard]] int keyTrackedCutoffValue(int key, std::size_t articulation, int cc34,
                                          bool* clamped) const {
    const double baseKey = articulation < bank_.articulations.size()
                               ? sourceBaseKey(bank_.articulations[articulation])
                               : 72.0;
    const double hz = 440.0 * std::pow(2.0, (static_cast<double>(key) - baseKey +
                                             static_cast<double>(cc34) - 64.0) / 12.0);
    const double reference = play::ResonantFilter::itCutoffHzForValue(0.0);
    const double raw = 24.0 * std::log2(std::max(hz, 1.0) / reference);
    if (clamped != nullptr) *clamped = raw < -0.5 || raw > 127.5;
    return clampInt(static_cast<int>(std::lround(raw)), 0, 127);
  }

  // Put the corner the source has at `tick` for `key` into the pattern, once per change. A disabled source
  // filter states nothing: the next note does not filter either, and a disable has already opened the corner.
  void placeKeyTrackedFilter(std::size_t track, TrackState& state, int key, std::int32_t tick) {
    if (state.filterResonance <= 0 || key < 0) return;
    bool clamped = false;
    const int value =
        keyTrackedCutoffValue(key, resolveArticulation(state.program), state.filterCc34, &clamped);
    if (value == state.writtenFilterValue) return;
    if (!placeFilterCell(track, true, value, tick)) return;
    state.writtenFilterValue = value;
    ++tally_.filterKeyTrackedCells;
    if (clamped) ++tally_.filterKeyTrackedClamped;
  }

  // IT bypasses its filter only at cutoff 127 with resonance 0 (WAV.MIX); opening it is how a source whose
  // filter is switched off stops filtering instead of holding the last corner.
  void placeFilterBypass(std::size_t track, TrackState& state, std::int32_t tick) {
    if (state.writtenFilterValue == 127) return;
    if (placeFilterCell(track, true, 127, tick)) state.writtenFilterValue = 127;
  }

  // ---- names and mappings ------------------------------------------------------------------------

  [[nodiscard]] std::string sampleNameFor(std::size_t articulation) const {
    // `config::Sample::id` is the BANK ARTICULATION the slot produced (-1 for a slot with no PCM), not the
    // slot's position: it_bank builds one config::Sample per module sample SLOT and the articulation is a
    // subset. The name therefore has to be looked up by id, never by list position.
    if (model_ != nullptr) {
      for (const config::Sample& sample : model_->samples) {
        if (sample.id != static_cast<int>(articulation)) continue;
        if (!sample.name.empty()) return sample.name;
        break;
      }
    }
    const std::string bankName = bank_.nameForArticulation(articulation);
    if (!bankName.empty()) return bankName;
    return "Sample " + std::to_string(articulation + 1);
  }

  [[nodiscard]] std::string instrumentNameForProgram(int program) const {
    const std::size_t articulation = resolveArticulation(program);
    const std::string bankName = bank_.nameForArticulation(articulation);
    if (!bankName.empty()) return bankName;
    return "Program " + std::to_string(program);
  }

  [[nodiscard]] std::string modelLabelForProgram(int program) const {
    return model_ != nullptr ? model_->labelForProgram(program) : ("Program " + std::to_string(program));
  }

  [[nodiscard]] int sampleNumberForModelSample(int sampleId) const {
    // THE SAMPLE-ID LAW, and getting it wrong cost 77 notes in the corpus. `config::Sample::id` is the BANK
    // ARTICULATION index (`it_bank.cpp`: `row.id = build.ok ? build.articulation : -1`), NOT the model
    // sample-list position: it_bank emits one config::Sample per module sample SLOT, and only the slots with
    // PCM become articulations. The written sample numbers come from `articulationToSample_` — which since
    // the used-samples-only law (the user's 2026-11-06 item 3) is COMPACTED to the articulations the song
    // plays, so an id maps through the table, never by position.
    if (sampleId < 0) return 0;
    if (static_cast<std::size_t>(sampleId) < articulationToSample_.size()) {
      return articulationToSample_[static_cast<std::size_t>(sampleId)];
    }
    return 0;
  }

  [[nodiscard]] int instrumentForProgram(int program) const {
    const auto found = programToInstrument_.find(program);
    if (found != programToInstrument_.end()) return found->second;
    if (program >= 0 && static_cast<std::size_t>(program) < instruments_.size()) {
      return program + 1;
    }
    return 0;
  }

  // THE NOTE'S INSTRUMENT: chosen so the written stream sounds the articulation the model's PROGRAM selects.
  //
  // The canonical model's only per-note sound selector is the 0xA1 program, and `AkaoBank::articulationForProgram`
  // is what every Player path resolves it through. The IT import agrees: it emits a program per note and the
  // bank's programMap is 1:1 with the articulation ladder. An IT instrument, by contrast, is a source KEYBOARD
  // MAP — it can transpose, split by key and assign many samples — and that map cannot be inverted from the
  // canonical model: the model keeps the note's ABSOLUTE key and the program, and `InstrumentRegion` has no
  // transposition field (`it_bank.h` documents that the authoritative played pitch lives in ItInstrumentInfo,
  // which the model does not carry). Measured on turittl: a transposing source map made 77 notes land on a
  // written key that the rebuilt region map does not cover; the keyboard sample became 0 and the importer
  // correctly dropped them.
  //
  // So the writer PREFERS the model's own instrument (name/keyboard map preserved) and proves its entry for
  // this written key names the right sample; an unassigned key is filled in (a transposed map's blank), and a
  // CONFLICTING entry (the same instrument+key needed for two different samples by two programs) falls back to
  // a synthesised 1:1 instrument for that articulation. The result is always the right sample at the right
  // absolute pitch, and the model's instrument list/count survives wherever the source map allowed it.
  // TRUE when the BANK groups this program as ONE kit instrument with a key map (the central format's shape: the
  // hub publishes a kit as a single instrument whose key ranges name the pieces). When it does, the key map IS the
  // piece selector, so a percussion note keeps its key instead of the drum record's unity pitch or a kit row's.
  [[nodiscard]] const config::BankInstrumentLayout* drumLayoutForProgram(int program) const {
    const auto programIt = programToInstrument_.find(program);
    if (programIt == programToInstrument_.end() || programIt->second == 0) return nullptr;
    const int number = programIt->second;
    for (const auto& entryAndNumber : instrumentLayoutToWritten_) {
      if (entryAndNumber.second != number) continue;
      const std::size_t entry = entryAndNumber.first;
      if (entry >= bank_.instrumentLayout.size()) return nullptr;
      const config::BankInstrumentLayout& layout = bank_.instrumentLayout[entry];
      return layout.drum ? &layout : nullptr;
    }
    return nullptr;
  }

  [[nodiscard]] bool programIsGroupedKit(int program) const {
    const config::BankInstrumentLayout* layout = drumLayoutForProgram(program);
    return layout != nullptr && layout->regions.size() > 1;
  }

  int instrumentForStreamNote(int program, int writtenNote, bool programSelectsSample = false) {
    if (writtenNote < 0 || writtenNote > kNoteMax) return instrumentForProgram(program);
    if (bank_.articulations.empty() || samples_.empty()) return instrumentForProgram(program);
    const auto key = static_cast<std::size_t>(writtenNote);
    const int candidate = instrumentForProgram(program);
    if (!programSelectsSample && candidate >= 1 && candidate <= static_cast<int>(instruments_.size()) &&
        groupedLayoutInstruments_.count(candidate) != 0) {
      Instrument& map = instruments_[static_cast<std::size_t>(candidate - 1)];
      if (map.keyboardSample[key] > 0) return candidate;
      int bestKey = -1;
      int bestDist = kKeyboardKeys + 1;
      for (int k = 0; k < kKeyboardKeys; ++k) {
        if (map.keyboardSample[static_cast<std::size_t>(k)] <= 0) continue;
        const int dist = std::abs(k - writtenNote);
        if (dist < bestDist) {
          bestDist = dist;
          bestKey = k;
        }
      }
      if (bestKey >= 0) {
        const auto bk = static_cast<std::size_t>(bestKey);
        map.keyboardSample[key] = map.keyboardSample[bk];
        map.keyboardNote[key] = (map.keyboardNote[bk] == bestKey) ? writtenNote : map.keyboardNote[bk];
        ++tally_.keyboardRemaps;
      }
      return candidate;
    }
    const std::size_t articulation = resolveArticulation(program);
    if (articulation >= articulationToSample_.size() || articulationToSample_[articulation] <= 0) {
      return instrumentForProgram(program);
    }
    int targetSample = articulationToSample_[articulation];
    // THE MULTI-ZONE NOISE INSTRUMENT (docs/172 section 6): a zoned row's keyboard table names the
    // ZONE sample this key plays, and the proof below must compare against that -- the base row's own
    // sample is only the answer for its own zone, so proving every key against it would read the zone
    // entries as a conflict and synthesise a duplicate 1:1 instrument per zone note.
    const int splitIndex = bank_.noiseSplitIndexForArticulation(articulation);
    if (splitIndex >= 0) {
      const play::AkaoBank::NoiseKeySplit& split =
          bank_.noiseKeySplits[static_cast<std::size_t>(splitIndex)];
      if (split.baseArticulation == static_cast<std::int32_t>(articulation)) {
        const std::size_t zoneArt = bank_.noiseZoneArticulation(
            split, play::AkaoBank::noiseZoneForNote(split, writtenNote));
        if (zoneArt < articulationToSample_.size() && articulationToSample_[zoneArt] > 0) {
          targetSample = articulationToSample_[zoneArt];
        }
      }
    }
    if (targetSample <= 0) return instrumentForProgram(program);

    if (candidate >= 1 && candidate <= static_cast<int>(instruments_.size())) {
      Instrument& map = instruments_[static_cast<std::size_t>(candidate - 1)];
      if (map.keyboardSample[key] == targetSample && map.keyboardNote[key] == writtenNote) return candidate;
      if (map.keyboardSample[key] == 0) {
        map.keyboardSample[key] = targetSample;
        map.keyboardNote[key] = writtenNote;
        ++tally_.keyboardRemaps;
        return candidate;
      }
    }
    for (std::size_t i = 0; i < instruments_.size(); ++i) {
      if (instruments_[i].keyboardSample[key] == targetSample &&
          instruments_[i].keyboardNote[key] == writtenNote) {
        return static_cast<int>(i) + 1;
      }
    }
    const auto existing = fallbackInstrumentBySample_.find(targetSample);
    if (existing != fallbackInstrumentBySample_.end()) return existing->second;
    if (instruments_.size() >= 255) {
      ++tally_.notesWithoutInstrument;
      return 0;
    }
    Instrument fallback;
    fallback.present = true;
    fallback.name = "Articulation " + std::to_string(articulation + 1);
    fallback.globalVolume = 128;
    fallback.defaultPan = 128;
    applyAdsrEnvelope(fallback,
                      articulation < bank_.articulations.size()
                          ? &bank_.articulations[articulation]
                          : nullptr);
    for (int k = 0; k < kKeyboardKeys; ++k) {
      fallback.keyboardNote[static_cast<std::size_t>(k)] = k;
      fallback.keyboardSample[static_cast<std::size_t>(k)] = targetSample;
    }
    const int number = static_cast<int>(instruments_.size()) + 1;
    instruments_.push_back(std::move(fallback));
    instrumentEffectiveAdsr_.push_back(effectiveAdsrFieldsForArticulation(
        articulation < bank_.articulations.size() ? &bank_.articulations[articulation] : nullptr));
    instrumentFromModelEnvelopes_.push_back(0);
    fallbackInstrumentBySample_.emplace(targetSample, number);
    ++tally_.fallbackInstruments;
    return number;
  }

  [[nodiscard]] int programOfInstrument(int index) const {
    if (model_ != nullptr && index >= 0 && static_cast<std::size_t>(index) < model_->instruments.size()) {
      return model_->instruments[static_cast<std::size_t>(index)].program;
    }
    return index;  // the one-per-program fallback: instrument i is program i
  }

  // ---- header, diagnostics ----------------------------------------------------------------------

  void finaliseHeader() {
    Header& header = module_.header;
    header.songName = options_.songName;
    header.message = options_.message;
    header.hasMessage = !options_.message.empty();
    header.hasMidiConfig = false;
    header.createdWithVersion = 0x0214;
    header.compatibleWithVersion = 0x0214;
    header.globalVolume = 128;
    header.mixVolume = 48;
    header.initialSpeed = timing_.speed;
    header.initialTempo = report_.initialTempo;
    header.separation = 128;
    header.pitchWheelDepth = 0;
    header.highlightMinor = 4;
    header.highlightMajor = 16;
    header.useInstruments = !instruments_.empty();
    header.stereo = true;
    header.linearSlides = true;
    header.oldEffects = false;
    header.linkEffectMemory = false;
    header.midiPitchControllers = false;
    header.flags = static_cast<std::uint16_t>(
        (header.stereo ? 0x01u : 0u) | (header.useInstruments ? 0x04u : 0u) |
        (header.linearSlides ? 0x08u : 0u) | (header.oldEffects ? 0x10u : 0u) |
        (header.linkEffectMemory ? 0x20u : 0u) | (header.midiPitchControllers ? 0x40u : 0u));
    header.special = static_cast<std::uint16_t>(header.hasMessage ? 0x01u : 0u);
    // THE TRACKER FILTER'S MACRO CONFIGURATION (docs/221). Zxx is defined by the module's own MIDI macro
    // strings, so a module that carries filter commands must carry the configuration that makes them mean
    // what this writer intends: SF0 = cutoff from the Zxx parameter, and fixed macro Z(0x80+r) = resonance r
    // for all 128 values (the OpenMPT "Z80-ZFF controls Resonance" preset). Without this block a reader
    // would fall back to IT's defaults, where Z80-Z8F quantise resonance to 16 steps; with it the values
    // round-trip exactly. The block is only written when a filter cell actually exists.
    header.hasMidiConfig = tally_.filterCells > 0;
    if (header.hasMidiConfig) {
      module_.midiMacros = MidiMacroConfig{};
      module_.midiMacros.parametered[0] = "F0F000z";
      for (int i = 0; i < MidiMacroConfig::kFixedCount; ++i) {
        char text[9];
        std::snprintf(text, sizeof(text), "F0F001%02X", i);
        module_.midiMacros.fixed[static_cast<std::size_t>(i)] = text;
      }
      module_.midiMacros.embedded = true;
      header.special = static_cast<std::uint16_t>(header.special | 0x08u);
    }
    // THE CHANNEL PAN TABLE WAS FOLDED IN buildPatterns (constant-pan channels moved to the header
    // default, their Xxx cells removed); untouched channels are already the 32 centre default.
    header.channelPan = module_.header.channelPan;
    header.channelVolume = module_.header.channelVolume;
    header.channelMuted.fill(false);

    module_.orders.clear();
    module_.orders.reserve(module_.patterns.size() + 1);
    for (std::size_t i = 0; i < module_.patterns.size(); ++i) {
      module_.orders.push_back(static_cast<std::uint8_t>(i));
    }
    module_.orders.push_back(kOrderEnd);
    header.orderCount = static_cast<int>(module_.orders.size());
    header.patternCount = static_cast<int>(module_.patterns.size());
    header.instrumentCount = static_cast<int>(instruments_.size());
    header.sampleCount = static_cast<int>(samples_.size());

    module_.instruments = std::move(instruments_);
    module_.samples = std::move(samples_);

    report_.quantiseErrorTicks = worstError_;
    report_.quantiseErrorMs = static_cast<double>(worstError_) * 60000.0 /
                              (report_.initialBpm * static_cast<double>(timing_.ppqn));
    report_.instrumentCount = static_cast<int>(module_.instruments.size());
    report_.sampleCount = 0;
    std::size_t dataBytes = 0;
    for (const Sample& sample : module_.samples) {
      if (!sample.pcm.empty()) {
        ++report_.sampleCount;
        dataBytes += sample.pcm.size() * sizeof(std::int16_t);
      }
    }
    report_.sampleDataBytes = dataBytes;
    report_.noteCells = tally_.notes;
    report_.noteOffCells = tally_.noteOffs;
    report_.volumeCells = tally_.volumeCells;
    report_.panCells = tally_.panCells;
    report_.velocitiesFolded = tally_.velocitiesFolded;
    report_.tempoChanges = tally_.tempoChanges;
    report_.glideCells = tally_.glideCells;
    report_.glideApproximations = tally_.glideApproximations;
    report_.noteDelays = tally_.noteDelays;
    report_.delayedCuts = tally_.delayedCuts;
    report_.retriggerRuns = tally_.retriggerRuns;
    report_.retriggerCells = tally_.retriggerCells;
    report_.retriggerOverriddenEffects = tally_.retriggerOverriddenEffects;
    report_.cutsOverriddenEffects = tally_.cutsOverriddenEffects;
    report_.panCellsFoldedToHeader = tally_.panCellsFoldedToHeader;
    report_.instrumentsDeduplicated = tally_.instrumentsDeduplicated;
    report_.pitchBendRuns = tally_.pitchBendRuns;
    report_.shortInstruments = tally_.shortInstruments;
    report_.shortInstrumentNotes = tally_.shortInstrumentNotes;
    report_.sourceCutNotes = static_cast<int>(tally_.cuts);
    report_.heldFadeInstruments = tally_.heldFadeInstruments;
    report_.trackEnvelopeVariants = tally_.envelopeVariants;
    report_.trackEnvelopeNotes = tally_.notesWithTrackEnvelope;
    report_.trackEnvelopeCapped = tally_.envelopeVariantCapped;
    report_.drumInstruments = tally_.drumInstruments;
    report_.drumNotes = tally_.drumNotes;
    report_.glideOverriddenEffects = tally_.glideOverriddenEffects;
    report_.bendsOverriddenEffects = tally_.bendsOverriddenEffects;
    report_.samplesUnused = tally_.samplesUnused;
  }

  void renderDiagnostics() {
    auto add = [this](std::string text) { report_.diagnostics.push_back(std::move(text)); };
    for (const auto& [name, count] : tally_.droppedControl) {
      add(std::to_string(count) + " control event(s) with no IT equivalent dropped: " + name);
    }
    if (tally_.keysClamped > 0) {
      add(std::to_string(tally_.keysClamped) + " note key(s) clamped into IT's C-0..B-9 range");
    }
    if (tally_.rowCollisions > 0) {
      add(std::to_string(tally_.rowCollisions) +
          " note(s) shared a row/channel after quantisation; the later note was kept");
    }
    if (tally_.droppedAfterEnd > 0) {
      add(std::to_string(tally_.droppedAfterEnd) +
          " event(s) beyond the song's music end dropped (infinite-loop padding)");
    }
    if (tally_.droppedByBudget > 0) {
      add(std::to_string(tally_.droppedByBudget) +
          " event tick(s) fell past the last written row (the song was truncated)");
    }
    if (tally_.notesWithoutInstrument > 0) {
      add(std::to_string(tally_.notesWithoutInstrument) +
          " note(s) carry no instrument column (no program mapping to a written instrument)");
    }
    if (tally_.effectColumnConflicts > 0) {
      add(std::to_string(tally_.effectColumnConflicts) +
          " effect cell(s) shared a row with another effect; one was dropped or moved to the volume column");
    }
    if (tally_.filterCells > 0) {
      std::string line = std::to_string(tally_.filterCells) +
                         " tracker-filter command(s) written as Zxx (cutoff Z00-Z7F, resonance Z80-ZFF); "
                         "the module carries the MIDI macro configuration those commands run through";
      if (tally_.filterCellsMoved > 0) {
        line += "; " + std::to_string(tally_.filterCellsMoved) +
                " moved to a later row because the effect column was taken";
      }
      add(std::move(line));
    }
    if (tally_.filterColumnConflicts > 0) {
      add(std::to_string(tally_.filterColumnConflicts) +
          " filter command(s) found no free effect column within four rows and were not written");
    }
    // THE KEY-TRACKED CONVERSION, NAMED. A module written from a source whose cutoff is key-tracked states
    // the corner as an absolute Zxx, so the resolution has to be visible: how many commands were converted
    // (rather than copied), and how many of the source's corners IT's 5.3-octave cutoff band cannot reach.
    if (tally_.filterKeyTrackedCells > 0) {
      std::string line =
          std::to_string(tally_.filterKeyTrackedCells) +
          " key-tracked cutoff command(s) resolved to IT values from the source's semitone offset "
          "(440 Hz at the sample's base key, 2 Z units per semitone)";
      if (tally_.filterKeyTrackedClamped > 0) {
        line += "; " + std::to_string(tally_.filterKeyTrackedClamped) +
                " clamped to IT's 130.8 Hz..5.12 kHz cutoff band";
      }
      add(std::move(line));
    }
    if (tally_.channelVolumeSkipped > 0) {
      add(std::to_string(tally_.channelVolumeSkipped) +
          " channel-volume change(s) (Mxx) had no free effect column within four rows and were skipped");
    }
    if (tally_.tempoPlacementFailures > 0) {
      add(std::to_string(tally_.tempoPlacementFailures) +
          " tempo change(s) could not be placed (no free effect column on that row)");
    }
    if (tally_.tempoRounded > 0) {
      add(std::to_string(tally_.tempoRounded) +
          " tempo change(s) rounded to IT's whole-number tempo field");
    }
    if (tally_.tempoClamped > 0) {
      add(std::to_string(tally_.tempoClamped) +
          " tempo change(s) clamped into IT's 32..255 range (the model's BPM is outside it)");
    }
    if (tally_.velocitiesFolded > 0) {
      add(std::to_string(tally_.velocitiesFolded) +
          " per-note velocity value(s) folded into the note row's Set Volume cell");
    }
    if (tally_.cuts > 0) {
      add(std::to_string(tally_.cuts) +
          " note(s) ended by `^^^` / SCx cut (fast/absent release or source cut marker)");
    }
    if (tally_.noteDelays > 0) {
      add(std::to_string(tally_.noteDelays) +
          " note onset(s) placed at their exact sub-row tick with the note delay command (SDx)");
    }
    if (tally_.noteDelayConflicts > 0) {
      add(std::to_string(tally_.noteDelayConflicts) +
          " note onset(s) beyond SDx's 15-tick reach or with no free effect column quantised to their "
          "rounded row");
    }
    if (tally_.delayedCuts > 0) {
      add(std::to_string(tally_.delayedCuts) +
          " sub-row note end(s) written as note cuts (SCx) at their exact tick");
    }
    if (tally_.retriggerRuns > 0) {
      add(std::to_string(tally_.retriggerRuns) +
          " drum-roll run(s) written as Qxy retriggers (" + std::to_string(tally_.retriggerCells) +
          " Q0y cell(s)): one attack per run, re-struck every interval the model held — the later hits "
          "kept no note cells of their own");
    }
    if (tally_.retriggerColumnConflicts > 0) {
      add(std::to_string(tally_.retriggerColumnConflicts) +
          " retrigger run(s) whose first row had no free effect column; the hits stay as written notes");
    }
    if (tally_.samplesUnused > 0) {
      add(std::to_string(tally_.samplesUnused) +
          " bank sample(s) the song never plays were not written (only the used samples export)");
    }
    if (tally_.glideOverriddenEffects > 0) {
      add(std::to_string(tally_.glideOverriddenEffects) +
          " slur glide(s) took their row's effect column from another command (a pan repeat, usually); "
          "the displaced command's row is skipped");
    }
    if (tally_.bendsOverriddenEffects > 0) {
      add(std::to_string(tally_.bendsOverriddenEffects) +
          " pitch-bend row(s) took the effect column from another command; the displaced command's row "
          "is skipped");
    }
    if (tally_.drumInstruments > 0) {
      add(std::to_string(tally_.drumNotes) + " drum note(s) placed through " +
          std::to_string(tally_.drumInstruments) +
          " per-drum-key instrument(s) (each carries its record's articulation, pitch and attenuation; the "
          "record's pan is not carried — IT has no per-instrument pan and the track's own pan stands)");
    }
    if (tally_.bankKitInstruments > 0) {
      add(std::to_string(tally_.bankKitNotes) + " percussion note(s) placed through " +
          std::to_string(tally_.bankKitInstruments) +
          " instrument(s) built from the BANK's own kit rows: the target bake publishes each kit piece as an "
          "articulation with a `percussionIndex`, whose 64+key program region reaches only keys 0..63, so a "
          "percussion track is resolved by its key instead and the note is written at the row's unity pitch");
    }
    if (tally_.groupedKitNotes > 0) {
      add(std::to_string(tally_.groupedKitNotes) +
          " percussion note(s) placed through a GROUPED kit's own key map: the central format publishes the kit as "
          "one instrument whose key ranges name the pieces (docs/233 §233.11), so each note keeps its own key and the "
          "key map selects the wave");
    }
    if (tally_.shortInstruments > 0) {
      add(std::to_string(tally_.shortInstrumentNotes) + " note(s) ended by " +
          std::to_string(tally_.shortInstruments) +
          " \"short\" instrument cop(ies) whose volume envelope ends at the note's length (the row's "
          "effect column kept its own command; no cut cell needed)");
    }
    if (tally_.pitchBendRuns > 0) {
      add(std::to_string(tally_.pitchBendRuns) +
          " pitch bend(s) written as Exx/Fxx portamento runs at the model's own rate (the S-DSP "
          "additive register trajectory has no IT equivalent; the linear rate is the approximation)");
    }
    if (tally_.panCellsFoldedToHeader > 0) {
      add(std::to_string(tally_.panCellsFoldedToHeader) +
          " constant-pan cell(s) folded into the header's channel pan defaults; the effect column is "
          "free on those rows");
    }
    if (tally_.glideVolumeDisplaced > 0) {
      add(std::to_string(tally_.glideVolumeDisplaced) +
          " slur glide(s) took the volume column's tone portamento byte (202, full-speed porta) from the "
          "row's level byte; the note plays at the level the voice already carried");
    }
    if (tally_.samplesWithoutData > 0) {
      add(std::to_string(tally_.samplesWithoutData) + " articulation(s) had no decodable PSX ADPCM run");
    }
    if (tally_.samplesClipped > 0) {
      add(std::to_string(tally_.samplesClipped) + " sample(s) clipped at the writer's sample-length ceiling");
    }
    if (tally_.samplesDroppedByCeiling > 0) {
      add(std::to_string(tally_.samplesDroppedByCeiling) +
          " articulation(s) beyond the 255 usable IT sample numbers were not written");
    }
    if (tally_.instrumentsDeduplicated > 0) {
      add(std::to_string(tally_.instrumentsDeduplicated) +
          " byte-identical instrument(s) merged into their first copy (a per-program export's list "
          "carried duplicates; the written list keeps one instrument per distinct sound)");
    }
    if (tally_.instrumentsDroppedByCeiling > 0) {
      add(std::to_string(tally_.instrumentsDroppedByCeiling) +
          " instrument(s) beyond IT's 255 were not written");
    }
    if (tally_.modelSampleUnresolved > 0) {
      add(std::to_string(tally_.modelSampleUnresolved) +
          " instrument region/record sample id(s) had no IT sample number and left the key unmapped");
    }
    if (tally_.keyboardRemaps > 0) {
      add(std::to_string(tally_.keyboardRemaps) +
          " instrument keyboard-map entr(ies) filled in: the source map left that written key unassigned "
          "and the note's program names a sample, so the key was mapped 1:1 to that sample");
    }
    if (tally_.fallbackInstruments > 0) {
      add(std::to_string(tally_.fallbackInstruments) +
          " 1:1 instrument(s) appended after the model's instruments: two programs need different samples at "
          "one written key of the same model instrument, which a single keyboard map cannot express");
    }
    if (tally_.glideCells > 0) {
      add(std::to_string(tally_.glideCells) +
          " slur target note(s) written as `G FF` with no instrument column (0xCC/0xCD slur run: the sounding "
          "sample glides to the new pitch instead of re-attacking)");
    }
    if (tally_.glideApproximations > 0) {
      add(std::to_string(tally_.glideApproximations) +
          " slur target(s) could not glide (program change inside the run, or the effect column was taken); "
          "those notes re-attack — an approximation");
    }
    if (report_.lfoCells > 0) {
      add(std::to_string(report_.lfoCells) +
          " vibrato/tremolo/pan-LFO command row(s) written as Uxy/Rxy/Yxy — the vibrato rides U's finer "
          "depth nibble — re-set on every row of each note the effect sounds (IT's LFOs run only while "
          "the command is set, and the AKAO per-note delay puts the first cell after it); a non-default "
          "waveform is planted as S3x/S4x/S5x on the row before the run; rates and depths convert "
          "through it_lfo_map's laws — audible, not sample-exact");
    }
    add("volume envelopes: every instrument carries its source envelope as nodes — attack, decay, a "
        "sustain point and the release a note-off (`===`) follows, measured by simulating the Player's own "
        "envelope generator at 44.1 kHz. Node ticks are in the header tempo's ticks (2.5/tempo s); segments "
        "the SPU ramps exponentially are written as one linear ramp over the same duration. A note end is "
        "ALWAYS `===` — the release is the envelope's job, never a `^^^` cut the writer invents; only a cut "
        "the SOURCE stated (an .it module's own `^^^`) is written as one. A 128 fadeout is the backstop that "
        "ends whatever the envelope leaves sounding");
    if (tally_.transparentBankEnvelopes > 0) {
      add(std::to_string(tally_.transparentBankEnvelopes) +
          " instrument(s) name a bank envelope that is the bake's TRANSPARENT pair (instant attack, full "
          "sustain, shortest release); " + std::to_string(tally_.hubEnvelopes) +
          " of them took the session hub's ADSR lane instead");
    }
    if (tally_.hubEnvelopes > 0) {      add(std::to_string(tally_.hubEnvelopes) +
          " instrument envelope(s) came from the SESSION HUB's envelope lane instead of the bank's PSX-field "
          "approximation: Capcom V3 S-DSP ADSR/GAIN rows need the driver's GAIN key-off release (`$1D` or the "
          "boot rate), and a GameCube/Wii PS1 fallback bake writes only the transparent pair, so the lane's "
          "measured attack/decay/sustain/release is what shapes these instruments");
    }
    if (tally_.noAttackVariants > 0) {
      add(std::to_string(tally_.noAttackVariants) +
          " no-attack instrument cop(ies) created by duplicating and trimming the pre-loop region for 0xF2 "
          "ProgramChangeNoAttack (avoids eating effect columns with Oxx sample offsets)");
    }
    if (tally_.envelopeVariants > 0) {
      add(std::to_string(tally_.notesWithTrackEnvelope) + " note(s) were written through " +
          std::to_string(tally_.envelopeVariants) +
          " instrument cop(ies) carrying the SEQUENCE's own ADSR register (its 0xAD-0xBF commands patch the "
          "track's envelope field by field; the copy is the only way one tracker instrument can sound two "
          "different registers)");
    }
    if (tally_.hubEnvelopeChanged > 0) {
      add(std::to_string(tally_.hubEnvelopeChanged) +
          " program(s) are played through MORE THAN ONE hub ADSR lane: a tracker instrument carries one envelope, so "
          "the module keeps each program's lane from its first use and those later notes sound the first lane");
    }
    if (tally_.shortVariantCapped > 0) {
      add(std::to_string(tally_.shortVariantCapped) +
          " fade-while-held note(s) could not get a per-length copy (the copy cap or the instrument ceiling) and "
          "kept a plain `===` release instead — a longer tail, never a cut");
    }
    if (tally_.envelopeVariantCapped > 0) {
      add(std::to_string(tally_.envelopeVariantCapped) +
          " track envelope state(s) could not get a copy (the variant cap or the instrument ceiling), so those "
          "notes kept their bank row's envelope — named here, not silent");
    }
    if (tally_.heldFadeInstruments > 0) {      add(std::to_string(tally_.heldFadeInstruments) +
          " instrument envelope(s) fade to silence while the KEY IS STILL DOWN in the source (a "
          "self-terminating sustain); the module holds the settled level until the key lifts and runs the "
          "tail then, because a tracker envelope has one sustain point rather than a per-note decay. A note "
          "held past the source's fade therefore sounds longer than the source — named here, not silent");
    }
    if (!module_.samples.empty()) {
      add("samples: uncompressed signed 16-bit PCM, mono, decoded from each articulation's PSX ADPCM run");
    }
  }

  // ---- state -------------------------------------------------------------------------------------
  const Sequence& sequence_;
  const play::AkaoBank& bank_;
  const config::InstrumentModel* model_ = nullptr;
  const edit::NoteVelocities* velocities_ = nullptr;
  const WriteOptions& options_;
  ExportReport& report_;
  // THE SESSION'S CENTRAL DOCUMENT, when the caller has one (`OutputRequest::hub`). Read for ONE fact: an
  // instrument's envelope, when the target bank cannot state it (see `envelopeOverrideForProgram`).
  const hub::HubScore* hub_ = nullptr;

  play::ExpandedTimeline timeline_;
  Timing timing_;
  std::vector<TempoPoint> tempoMap_;
  edit::LoopRegion loopRegion_{};
  bool hasLoop_ = false;

  Module module_;
  std::vector<Sample> samples_;
  std::vector<bool> sampleUngatedOneShot_;
  std::vector<Instrument> instruments_;
  // PER WRITTEN INSTRUMENT: the effective ADSR fields its envelope was built from (the hub's lane when it
  // replaced a transparent bake row, otherwise the articulation's own), and 1 when the envelope came from the
  // MODEL's tracker data. `placeNote` compares a track register against the first and never second-guesses the
  // second.
  std::vector<std::array<std::uint8_t, 8>> instrumentEffectiveAdsr_;
  std::vector<std::uint8_t> instrumentFromModelEnvelopes_;
  // TRUE when the track's level is written as persistent `Mxx` channel volume. Cleared for a single-lane
  // SPC driver with no per-note velocity and no DYNAMIC `0xA3` (a static master volume is folded into the
  // volume column instead): there the level belongs in the volume column and `0xA9` fades become `Dxy`
  // volume slides.
  bool useChannelVolumeMode_ = true;
  std::vector<bool> usedArticulations_;  // the song's notes name these (user item 3); others are not written
  std::vector<double> instrumentReleaseSeconds_;  // per written instrument, from its simulated ADSR
  // PER WRITTEN INSTRUMENT: does its source envelope reach silence while the key is still down? The note-end
  // pass needs it to choose the per-length copy instead of a `===` (see `applyAdsrEnvelope`'s two shapes).
  std::vector<char> instrumentSelfEnds_;
  // THE BANK'S DECLARED GROUPING, resolved once (`layoutEntriesToWrite`): the layout entries this export
  // writes, and the written instrument number each one became.
  std::vector<std::size_t> layoutEntries_;
  std::map<std::size_t, int> instrumentLayoutToWritten_;
  std::set<int> groupedLayoutInstruments_;
  // The layout entries a PERCUSSION track resolves to as a grouped kit. Only those pin their keyboard
  // notes to `drumUnityKey`; a melodic track using the same layout's key map key-tracks its notes.
  std::set<std::size_t> groupedKitLayoutEntries_;
  // One instrument copy per (base instrument, the track's own ADSR register): see `envelopeVariantFor`.
  std::map<std::pair<int, std::array<std::uint8_t, 8>>, int> envelopeVariants_;
  // The program numbers the sequence's own events select (the report names them when a declared bank
  // grouping selects none of them).
  std::set<int> usedPrograms_;
  // THE HUB'S ADSR LANES, resolved per program on first use (`hubEnvelopeForProgram`).
  std::map<int, std::array<std::uint8_t, 8>> hubEnvelopes_;
  std::map<int, hub::HubAdsrLane> hubLanes_;  // the source lane behind each resolved program/entry
  std::set<int> hubEnvelopePrograms_;  // programs whose envelope came from the hub
  bool hubEnvelopesReady_ = false;
  bool hubReported_ = false;
  std::map<std::pair<int, int>, int> shortVariants_;  // (base instrument, length in IT ticks) -> copy
  std::map<std::pair<int, std::uint32_t>, int> noAttackSamples_;
  std::map<std::pair<int, std::size_t>, int> noAttackInstruments_;
  std::map<std::size_t, int> drumInstruments_;        // kit record articulation -> written instrument
  // The no-model route's articulation -> written instrument, so a percussion note names the instrument the bank
  // route already wrote instead of appending a duplicate (see `kitInstrumentForBankRow`).
  std::map<std::size_t, int> articulationToWritten_;
  // Whether an articulation decodes to any PCM, cached because `bankKitRowFor` asks before the sample table
  // exists (see its comment) and the ADPCM decode is not free.
  std::map<std::size_t, bool> runHasData_;
  std::vector<int> articulationToSample_;
  std::map<int, int> programToInstrument_;
  std::map<int, int> fallbackInstrumentBySample_;  // written sample number -> appended 1:1 instrument
  std::vector<Cell> grid_;
  std::vector<struct RetriggerRun> retriggerRuns_;  // detected in buildTiming, written in buildPatterns
  std::vector<std::int32_t> trackLoopEnd_;  // per track: its own 0xCA tick, -1 when it does not loop
  std::vector<int> trackCountedLoops_;      // per track: counted 0xC9 regions (need the expansion)
  std::size_t trackCount_ = 0;
  int worstError_ = 0;
  BuildTally tally_;
};

// =============================================================================
// THE CONTAINER SERIALISER (stage 2)
// =============================================================================
//
// Layout, in the order IT writes it (and pyIT mirrors):
//
//   192-byte file header
//   order list (ordNum bytes)
//   instrument parapointers (insNum * 4)
//   sample-header parapointers (smpNum * 4)
//   pattern parapointers (patNum * 4)
//   song message, when the special bit says one is attached
//   patterns, each an 8-byte header + packed cells
//   sample headers (80 bytes each)
//   instrument headers (554 bytes each)
//   sample data (PCM)
//
// Every offset is absolute from the first byte of the file, so the whole layout is computed before a
// single byte is written.

struct SampleWrite {
  std::string name;
  std::string filename;
  std::uint32_t lengthFrames = 0;
  std::uint32_t loopBegin = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t c5Speed = 8363;
  std::uint32_t sustainBegin = 0;
  std::uint32_t sustainEnd = 0;
  int globalVolume = 64;
  int volume = 64;
  int defaultPanByte = 0;
  bool present = false;
  bool sixteenBit = true;
  bool stereo = false;
  bool looped = false;
  bool sustainLooped = false;
  bool pingPongLoop = false;
  bool pingPongSustain = false;
  int vibratoSpeed = 0;
  int vibratoDepth = 0;
  int vibratoSweep = 0;
  int vibratoWaveform = 0;
  std::uint32_t dataBytes = 0;
  std::size_t sourceIndex = 0;
};

std::uint8_t sampleFlagsByte(const SampleWrite& sample) {
  std::uint8_t flags = 0;
  if (sample.present) flags |= 0x01;
  if (sample.present && sample.sixteenBit) flags |= 0x02;
  if (sample.present && sample.stereo) flags |= 0x04;
  if (sample.present && sample.looped) flags |= 0x10;
  if (sample.present && sample.sustainLooped) flags |= 0x20;
  if (sample.present && sample.looped && sample.pingPongLoop) flags |= 0x40;
  if (sample.present && sample.sustainLooped && sample.pingPongSustain) flags |= 0x80;
  return flags;
}

// One envelope, 82 bytes. `carry` is intentionally not re-emitted: the parser normalises `carry` nodes to
// absolute values (`it_module.h`), so writing absolute nodes with the flag clear is the same envelope and
// cannot double-apply a delta.
void writeEnvelope(ByteWriter& out, const Envelope& envelope, bool isPitch) {
  std::uint8_t flags = 0;
  if (envelope.enabled) flags |= 0x01;
  if (envelope.loopEnabled) flags |= 0x02;
  if (envelope.sustainEnabled) flags |= 0x04;
  if (isPitch && envelope.filter) flags |= 0x80;
  out.u8(flags);
  const int points = clampInt(envelope.pointCount, 0, kEnvelopePoints);
  out.u8(static_cast<std::uint32_t>(points));
  out.u8(static_cast<std::uint32_t>(clampInt(envelope.loopBegin, 0, std::max(points - 1, 0))));
  out.u8(static_cast<std::uint32_t>(clampInt(envelope.loopEnd, 0, std::max(points - 1, 0))));
  out.u8(static_cast<std::uint32_t>(clampInt(envelope.sustainBegin, 0, std::max(points - 1, 0))));
  out.u8(static_cast<std::uint32_t>(clampInt(envelope.sustainEnd, 0, std::max(points - 1, 0))));
  for (int i = 0; i < kEnvelopePoints; ++i) {
    int value = 0;
    int tick = 0;
    if (i < points) {
      value = envelope.points[static_cast<std::size_t>(i)].value;
      tick = envelope.points[static_cast<std::size_t>(i)].tick;
      switch (envelope.kind) {
        case EnvelopeKind::Volume:
          value = clampInt(value, 0, 64);
          break;
        case EnvelopeKind::Panning:
          // ITTECH.TXT's pan envelope is 0..64 in IT 2.14's own files; a parser that keeps an older
          // -32..+32 convention has its value preserved by the wider clamp below.
          value = clampInt(value, -32, 64);
          break;
        case EnvelopeKind::Pitch:
          value = clampInt(value, -32, 32);
          break;
      }
    }
    out.u8(static_cast<std::uint32_t>(static_cast<std::uint8_t>(static_cast<std::int8_t>(value))));
    out.u16(static_cast<std::uint32_t>(clampInt(tick, 0, 9999)));
  }
  out.u8(0);  // reserved
}

void writeInstrumentHeader(ByteWriter& out, const Instrument& instrument, int sampleCount) {
  // "IMPI" as four bytes in file order: 49 4D 50 49 -> little-endian 0x49504D49. (An integer written in
  // hex big-endian order here would produce "IPMP"; the test pins the four file bytes for exactly this.)
  out.u32(0x49504D49u);
  writeNameField(out, "", 13);  // DOS filename: informational, left blank
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.nna, 0, 3)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.dct, 0, 3)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.dca, 0, 2)));
  out.u16(static_cast<std::uint32_t>(clampInt(instrument.fadeOut, 0, 65535)));
  out.u8(static_cast<std::uint32_t>(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(clampInt(instrument.pitchPanSeparation, -32, 32)))));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.pitchPanCentre, 0, 119)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.globalVolume, 0, 128)));
  // DfP: 0..64, or 128 = "do not use"; ITTECH.TXT writes the flag in the value's top bit for samples and
  // inverts it for instruments, so for an instrument 128 is the neutral value.
  out.u8(static_cast<std::uint32_t>(instrument.defaultPan >= 128 ? 128
                                                                 : clampInt(instrument.defaultPan, 0, 64)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.randomVolume, 0, 100)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.randomPanning, 0, 100)));
  out.u16(0x0214u);  // TrkVers: informational
  out.u8(0);         // NoS: informational
  out.u8(0);         // reserved
  writeNameField(out, instrument.name, 26);
  // IFC/IFR: bit 7 is the "use this value" bit (SwiftIT §3.6 errata; the reader keeps it in the separate
  // `filterCutoffSet`/`filterResonanceSet`). Writing only the 7-bit value would silently turn every initial
  // filter off, which is exactly what the round-trip test caught.
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.filterCutoff, 0, 127) |
                                    (instrument.filterCutoffSet ? 0x80 : 0)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.filterResonance, 0, 127) |
                                    (instrument.filterResonanceSet ? 0x80 : 0)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.midiChannel, 0, 15)));
  out.u8(static_cast<std::uint32_t>(clampInt(instrument.midiProgram, 0, 127)));
  out.u16(static_cast<std::uint32_t>(clampInt(instrument.midiBank, 0, 65535)));
  for (int key = 0; key < kKeyboardKeys; ++key) {
    out.u8(static_cast<std::uint32_t>(clampInt(instrument.keyboardNote[static_cast<std::size_t>(key)],
                                               kNoteMin, kNoteMax)));
    const int sampleNumber = instrument.keyboardSample[static_cast<std::size_t>(key)];
    out.u8(static_cast<std::uint32_t>(sampleNumber >= 1 && sampleNumber <= sampleCount ? sampleNumber : 0));
  }
  writeEnvelope(out, instrument.volumeEnvelope, false);
  writeEnvelope(out, instrument.panEnvelope, false);
  writeEnvelope(out, instrument.pitchEnvelope, true);
  // The four bytes after the pitch envelope: IT padding. The Module carries them raw so a parsed module
  // round-trips them; a built module leaves them zero.
  out.u8(static_cast<std::uint32_t>(instrument.vibratoSpeed & 0xFF));
  out.u8(static_cast<std::uint32_t>(instrument.vibratoDepth & 0xFF));
  out.u8(static_cast<std::uint32_t>(instrument.vibratoSweep & 0xFF));
  out.u8(static_cast<std::uint32_t>(instrument.vibratoWaveform & 0xFF));
}

void writeSampleHeader(ByteWriter& out, const SampleWrite& sample, std::uint32_t dataOffset) {
  out.u32(0x53504D49u);  // 'IMPS' little-endian
  writeNameField(out, sample.filename, 13);
  out.u8(static_cast<std::uint32_t>(clampInt(sample.globalVolume, 0, 64)));
  out.u8(sampleFlagsByte(sample));
  out.u8(static_cast<std::uint32_t>(clampInt(sample.volume, 0, 64)));
  writeNameField(out, sample.name, 26);
  out.u8(1);  // Cvt: bit 0 set = signed samples (IT 2.02+), every other bit 0 = plain PCM
  out.u8(static_cast<std::uint32_t>(sample.defaultPanByte & 0xFF));
  out.u32(sample.lengthFrames);
  out.u32(sample.loopBegin);
  out.u32(sample.loopEnd);
  out.u32(sample.c5Speed);
  out.u32(sample.sustainBegin);
  out.u32(sample.sustainEnd);
  out.u32(dataOffset);
  out.u8(static_cast<std::uint32_t>(clampInt(sample.vibratoSpeed, 0, 64)));
  out.u8(static_cast<std::uint32_t>(clampInt(sample.vibratoDepth, 0, 64)));
  out.u8(static_cast<std::uint32_t>(clampInt(sample.vibratoSweep, 0, 64)));
  out.u8(static_cast<std::uint32_t>(clampInt(sample.vibratoWaveform, 0, 3)));
}

// Pack one pattern: its 8-byte header plus the S3M-style cell stream. A pattern whose packed data cannot
// fit the u16 length field (a 200-row, 64-channel pattern of dense cells is the only way there) is written
// as empty rows with a diagnostic rather than producing a file with a wrong length.
void packPattern(const Pattern& pattern, std::vector<std::uint8_t>& out,
                 std::vector<std::string>& diagnostics, int patternIndex) {
  const int rows = clampInt(pattern.rows, 1, 200);
  int channels = 0;
  for (const Row& row : pattern.rowsData) {
    channels = std::max(channels, static_cast<int>(row.cells.size()));
  }
  channels = clampInt(channels, 0, kChannelsPerPattern);

  std::vector<std::uint8_t> packed;
  if (channels > 0) {
    packed.reserve(static_cast<std::size_t>(rows) * 32);
    for (int r = 0; r < rows; ++r) {
      if (static_cast<std::size_t>(r) < pattern.rowsData.size()) {
        const Row& row = pattern.rowsData[static_cast<std::size_t>(r)];
        for (int channel = 0; channel < channels; ++channel) {
          const Cell* cell = static_cast<std::size_t>(channel) < row.cells.size()
                                 ? &row.cells[static_cast<std::size_t>(channel)]
                                 : nullptr;
          if (cell == nullptr || cell->empty()) continue;
          std::uint8_t mask = 0;
          if (cell->note != kNone) mask |= 0x01;
          if (cell->instrument != kNone) mask |= 0x02;
          if (cell->volume != kNone) mask |= 0x04;
          if (cell->effect != kNone) mask |= 0x08;
          if (mask == 0) continue;
          // The mask is written EXPLICITLY every time (bit 7 set): no last-value-mask memory is relied on,
          // so a reader needs no per-channel history to walk this stream. Correctness over size.
          packed.push_back(static_cast<std::uint8_t>((channel + 1) | 0x80));
          packed.push_back(mask);
          if ((mask & 0x01) != 0) {
            packed.push_back(static_cast<std::uint8_t>(clampInt(cell->note, kNoteMin, 255)));
          }
          if ((mask & 0x02) != 0) {
            packed.push_back(static_cast<std::uint8_t>(clampInt(cell->instrument, 0, 255)));
          }
          if ((mask & 0x04) != 0) {
            packed.push_back(static_cast<std::uint8_t>(clampInt(cell->volume, 0, 255)));
          }
          if ((mask & 0x08) != 0) {
            packed.push_back(static_cast<std::uint8_t>(clampInt(cell->effect, 0, 255)));
            packed.push_back(static_cast<std::uint8_t>(cell->param));
          }
        }
      }
      packed.push_back(0);  // end of row
    }
  } else {
    packed.assign(static_cast<std::size_t>(rows), 0);  // every row empty
  }
  if (packed.size() > 0xFFFFu) {
    diagnostics.push_back("pattern " + std::to_string(patternIndex) +
                          " is too large for IT's 16-bit packed length and was written empty");
    packed.assign(static_cast<std::size_t>(rows), 0);
  }
  out.clear();
  out.reserve(packed.size() + 8);
  const std::uint32_t length = static_cast<std::uint32_t>(packed.size());
  out.push_back(static_cast<std::uint8_t>(length & 0xFF));
  out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(rows & 0xFF));
  out.push_back(static_cast<std::uint8_t>((rows >> 8) & 0xFF));
  out.insert(out.end(), 4, std::uint8_t{0});  // reserved
  out.insert(out.end(), packed.begin(), packed.end());
}

}  // namespace

// =============================================================================
// THE LAWS THE HEADER EXPOSES
// =============================================================================

std::uint32_t c5SpeedForUnity(int unityKey, int fineTuneCents) noexcept {
  const double semitones = (72.0 - static_cast<double>(unityKey)) +
                           static_cast<double>(fineTuneCents) / 100.0;
  const double rate = kC5ReferenceRate * std::pow(2.0, semitones / 12.0);
  if (!(rate >= 1.0)) return 1;
  if (rate > 9999999.0) return 9999999;
  return static_cast<std::uint32_t>(std::llround(rate));
}

int itTempoForBpm(double bpm, int ppqn, int tickScale) noexcept {
  const int scale = tickScale > 0 ? tickScale : 1;
  const int p = ppqn > 0 ? ppqn : codec::akao::kPpqn;
  const double exact = static_cast<double>(p) * bpm / (24.0 * static_cast<double>(scale));
  if (!(exact > 0.0)) return kMinItTempo;
  const long rounded = std::lround(exact);
  return clampInt(static_cast<int>(clamp64(rounded, kMinItTempo, kMaxItTempo)), kMinItTempo,
                  kMaxItTempo);
}

// =============================================================================
// STAGE 1 — canonical model -> container module
// =============================================================================

Result<Module> moduleFromSong(const codec::akao::Sequence& sequence, const play::AkaoBank& bank,
                              const config::InstrumentModel* model,
                              const edit::NoteVelocities* velocities, const WriteOptions& options,
                              ExportReport* report, const hub::HubScore* hub) {
  ExportReport localReport;
  ExportReport& outReport = report != nullptr ? *report : localReport;
  outReport = ExportReport{};
  SongBuilder builder(sequence, bank, model, velocities, options, outReport, hub);
  Result<Module> result = builder.build();
  if (!result.ok()) {
    outReport.ok = false;
    outReport.error = result.error.detail;
  }
  return result;
}

Result<std::vector<std::uint8_t>> exportItFile(const codec::akao::Sequence& sequence,
                                              const play::AkaoBank& bank,
                                              const config::InstrumentModel* model,
                                              const edit::NoteVelocities* velocities,
                                              const WriteOptions& options, ExportReport* report,
                                              const hub::HubScore* hub) {
  ExportReport localReport;
  ExportReport& outReport = report != nullptr ? *report : localReport;
  Result<Module> module = moduleFromSong(sequence, bank, model, velocities, options, &outReport, hub);
  if (!module.ok()) return Result<std::vector<std::uint8_t>>{{}, module.error};
  std::vector<std::string> serialiseDiagnostics;
  Result<std::vector<std::uint8_t>> bytes =
      writeItFile(module.value, &serialiseDiagnostics);
  for (std::string& text : serialiseDiagnostics) {
    outReport.diagnostics.push_back(std::move(text));
  }
  if (bytes.ok()) {
    outReport.fileBytes = bytes.value.size();
    outReport.ok = true;
  } else {
    outReport.ok = false;
    outReport.error = bytes.error.detail;
  }
  return bytes;
}

// =============================================================================
// STAGE 2 — container module -> bytes
// =============================================================================

Result<std::vector<std::uint8_t>> writeItFile(const Module& module,
                                              std::vector<std::string>* diagnostics) {
  auto fail = [](Code code, std::string detail) {
    return Result<std::vector<std::uint8_t>>{{}, Error{code, std::move(detail), 0}};
  };
  auto report = [diagnostics](std::string text) {
    if (diagnostics != nullptr) diagnostics->push_back(std::move(text));
  };

  // ---- ceilings and consistency ----
  if (module.patterns.size() > static_cast<std::size_t>(kMaxPatterns)) {
    return fail(Code::UnsupportedValue,
                "module has " + std::to_string(module.patterns.size()) + " patterns; IT holds at most " +
                    std::to_string(kMaxPatterns));
  }
  if (module.instruments.size() > 255) {
    return fail(Code::UnsupportedValue, "module has more than 255 instruments (the keyboard map's sample "
                                        "byte addresses at most 255)");
  }
  if (module.samples.size() > 255) {
    return fail(Code::UnsupportedValue, "module has more than 255 samples");
  }

  // ---- instrument mode and the sample list ----
  std::vector<Instrument> synthesizedInstruments;
  const std::vector<Instrument>* instruments = &module.instruments;
  bool instrumentMode = module.header.useInstruments && !module.instruments.empty();
  if (module.header.useInstruments && module.instruments.empty() && !module.samples.empty()) {
    // A module that says "instruments" but carries none would leave every pattern instrument column
    // dangling. Synthesise the 1:1 map (instrument i -> sample i) so the file is well-formed.
    synthesizedInstruments.reserve(module.samples.size());
    for (std::size_t i = 0; i < module.samples.size(); ++i) {
      Instrument instrument;
      instrument.present = true;
      instrument.name = "Instrument " + std::to_string(i + 1);
      instrument.globalVolume = 128;
      instrument.defaultPan = 128;
      for (int key = 0; key < kKeyboardKeys; ++key) {
        instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
        instrument.keyboardSample[static_cast<std::size_t>(key)] = static_cast<int>(i) + 1;
      }
      synthesizedInstruments.push_back(std::move(instrument));
    }
    instruments = &synthesizedInstruments;
    instrumentMode = true;
    report("instrument mode was set with no instrument headers; 1:1 instruments were synthesised from the "
           "samples");
  }
  const std::size_t instrumentCount = instrumentMode ? instruments->size() : 0;
  if (!module.header.useInstruments && !module.instruments.empty()) {
    report("the header is in sample mode but carried instrument headers; they were not written");
  }
  const std::size_t sampleCount = module.samples.size();

  // ---- orders ----
  std::vector<std::uint8_t> orders = module.orders;
  const std::size_t patternCount = module.patterns.size();
  int coercedOrderEntries = 0;
  for (std::uint8_t& entry : orders) {
    if (entry == kOrderEnd || entry == kOrderSkip) continue;
    if (entry >= 240 || static_cast<std::size_t>(entry) >= patternCount) {
      ++coercedOrderEntries;
      entry = kOrderSkip;  // a reference to a pattern that is not in the file: skip the position
    }
  }
  if (coercedOrderEntries > 0) {
    report(std::to_string(coercedOrderEntries) +
           " order entr(ies) referenced a pattern that is not in the module and were written as `+++`");
  }
  if (orders.empty()) {
    if (patternCount > 0) orders.push_back(0);
    orders.push_back(kOrderEnd);
    report("the module had no order list; a minimal one was written");
  }
  if (orders.size() > static_cast<std::size_t>(kMaxOrders)) {
    return fail(Code::UnsupportedValue, "module has more than " + std::to_string(kMaxOrders) + " orders");
  }
  if (orders.size() < static_cast<std::size_t>(kMaxOrders) && orders.back() != kOrderEnd) {
    orders.push_back(kOrderEnd);  // always end the list, or a player that ignores the implicit end runs off
  }

  // ---- patterns ----
  std::vector<std::vector<std::uint8_t>> packedPatterns;
  packedPatterns.reserve(patternCount);
  std::vector<std::string> discardedPatternDiagnostics;
  std::size_t patternsBytes = 0;
  for (std::size_t i = 0; i < patternCount; ++i) {
    const Pattern& pattern = module.patterns[i];
    const int rows = clampInt(pattern.rows, 1, 200);
    const bool canBeNull = !pattern.present && rows == kDefaultRows;
    std::vector<std::uint8_t> bytes;
    if (canBeNull) {
      // Offset 0 means "a 64-row empty pattern"; that is smaller than writing 64 empty rows, and every
      // tracker reads it.
      packedPatterns.push_back(bytes);
      continue;
    }
    packPattern(pattern, bytes,
                diagnostics != nullptr ? *diagnostics : discardedPatternDiagnostics,
                static_cast<int>(i));
    patternsBytes += bytes.size();
    packedPatterns.push_back(std::move(bytes));
  }

  // ---- sample headers ----
  std::vector<SampleWrite> samples;
  samples.reserve(sampleCount);
  std::size_t sampleDataBytes = 0;
  for (std::size_t i = 0; i < sampleCount; ++i) {
    const Sample& source = module.samples[i];
    SampleWrite sample;
    sample.sourceIndex = i;
    sample.name = source.name;
    sample.filename = source.filename;
    sample.globalVolume = clampInt(source.globalVolume, 0, 64);
    sample.volume = clampInt(source.volume, 0, 64);
    sample.c5Speed = clampU32(source.c5Speed, 1, 9999999);
    sample.defaultPanByte = source.hasDefaultPan ? (0x80 | clampInt(source.defaultPan, 0, 64)) : 0;
    sample.vibratoSpeed = source.vibratoSpeed;
    sample.vibratoDepth = source.vibratoDepth;
    sample.vibratoSweep = source.vibratoSweep;
    sample.vibratoWaveform = source.vibratoWaveform;

    const int channels = (source.channels == 2 || source.stereo) ? 2 : 1;
    std::size_t frames = source.pcm.empty() ? 0 : source.pcm.size() / static_cast<std::size_t>(channels);
    if (!source.pcm.empty() && source.pcm.size() % static_cast<std::size_t>(channels) != 0) {
      report("sample " + std::to_string(i) + " had a partial stereo frame dropped");
    }
    sample.present = source.present && frames > 0;
    sample.sixteenBit = true;  // the writer always stores signed 16-bit PCM (see the diagnostics note)
    sample.stereo = sample.present && channels == 2;
    sample.lengthFrames = sample.present ? static_cast<std::uint32_t>(frames) : 0;
    sample.looped = false;
    sample.sustainLooped = false;
    sample.pingPongLoop = false;
    sample.pingPongSustain = false;
    if (sample.present) {
      if (source.looped && source.loopEnd > source.loopBegin) {
        const std::uint32_t begin = clampU32(source.loopBegin, 0, sample.lengthFrames);
        const std::uint32_t end = clampU32(source.loopEnd, begin, sample.lengthFrames);
        if (end > begin) {
          sample.looped = true;
          sample.loopBegin = begin;
          sample.loopEnd = end;
          sample.pingPongLoop = source.pingPongLoop;
        }
      }
      if (source.sustainLooped && source.sustainEnd > source.sustainBegin) {
        const std::uint32_t begin = clampU32(source.sustainBegin, 0, sample.lengthFrames);
        const std::uint32_t end = clampU32(source.sustainEnd, begin, sample.lengthFrames);
        if (end > begin) {
          sample.sustainLooped = true;
          sample.sustainBegin = begin;
          sample.sustainEnd = end;
          sample.pingPongSustain = source.pingPongSustain;
        }
      }
      sample.dataBytes = static_cast<std::uint32_t>(frames * static_cast<std::size_t>(channels) * 2);
      sampleDataBytes += sample.dataBytes;
    }
    samples.push_back(sample);
  }

  // ---- layout ----
  const std::size_t headerBytes = 192;
  const std::size_t ordersPos = headerBytes;
  const std::size_t instrumentOffsetsPos = ordersPos + orders.size();
  const std::size_t sampleOffsetsPos = instrumentOffsetsPos + instrumentCount * 4;
  const std::size_t patternOffsetsPos = sampleOffsetsPos + sampleCount * 4;

  std::vector<std::uint8_t> messageBytes;
  if (!module.header.message.empty()) {
    for (const char c : module.header.message) {
      if (c == '\r') continue;              // normalise CRLF to IT's single CR
      messageBytes.push_back(c == '\n' ? 0x0D : static_cast<std::uint8_t>(c));
    }
    messageBytes.push_back(0);  // ITTECH.TXT: "EndOfMsg = 0", and MsgLgth counts it (pyIT does the same)
  }
  const std::size_t messagePos = patternOffsetsPos + patternCount * 4;
  // THE MIDI MACRO BLOCK (docs/221): it follows the offset tables (this writer never emits an edit
  // history), and when it exists the message comes after it.
  const std::size_t macroPos = messagePos;
  const std::size_t macroBytes = module.midiMacros.embedded
                                     ? static_cast<std::size_t>(MidiMacroConfig::kFieldBytes) * 153u
                                     : 0u;
  const std::size_t messageStart = macroPos + macroBytes;
  const std::size_t patternsPos = messageStart + messageBytes.size();
  const std::size_t sampleHeadersPos = patternsPos + patternsBytes;
  const std::size_t instrumentHeadersPos = sampleHeadersPos + sampleCount * 80;
  const std::size_t sampleDataPos = instrumentHeadersPos + instrumentCount * 554;

  // ---- header ----
  ByteWriter out;
  out.u32(0x4D504D49u);  // "IMPM" as four file bytes: 49 4D 50 4D
  writeNameField(out, module.header.songName, 26);
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.highlightMinor, 0, 255)));
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.highlightMajor, 0, 255)));
  out.u16(static_cast<std::uint32_t>(orders.size()));
  out.u16(static_cast<std::uint32_t>(instrumentCount));
  out.u16(static_cast<std::uint32_t>(sampleCount));
  out.u16(static_cast<std::uint32_t>(patternCount));
  out.u16(static_cast<std::uint32_t>(module.header.createdWithVersion != 0
                                         ? module.header.createdWithVersion
                                         : 0x0214));
  out.u16(static_cast<std::uint32_t>(module.header.compatibleWithVersion != 0
                                         ? module.header.compatibleWithVersion
                                         : 0x0214));
  std::uint16_t flags = module.header.flags;
  flags &= static_cast<std::uint16_t>(~0x0480u);  // bit 7 request-MIDI-config, bit 10 unassigned: not written
  flags = static_cast<std::uint16_t>(flags & ~0x04u);
  if (instrumentCount > 0) flags |= 0x04u;  // "use instruments"
  out.u16(flags);
  std::uint16_t special = module.header.special;
  // THE MIDI MACRO BLOCK IS PART OF THE FILE, NOT A FLAG: write the bit exactly when the block is written.
  if (module.midiMacros.embedded) {
    special = static_cast<std::uint16_t>(special | 0x08u);
  } else {
    special = static_cast<std::uint16_t>(special & ~0x08u);
  }
  if (messageBytes.empty()) {
    special = static_cast<std::uint16_t>(special & ~0x01u);
  } else {
    special |= 0x01u;
  }
  out.u16(special);
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.globalVolume, 0, 128)));
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.mixVolume, 0, 128)));
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.initialSpeed, kMinItSpeed, kMaxItSpeed)));
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.initialTempo, kMinItTempo, kMaxItTempo)));
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.separation, 0, 128)));
  out.u8(static_cast<std::uint32_t>(clampInt(module.header.pitchWheelDepth, 0, 255)));
  out.u16(static_cast<std::uint32_t>(messageBytes.size()));
  // ITTECH.TXT: the offset is only meaningful when the special bit says a message is attached. Writing 0
  // for "no message" is the value every tracker's writer uses and keeps the header free of a dangling
  // offset (some 1990s readers treat a non-zero offset as "a message might live there").
  out.u32(static_cast<std::uint32_t>(messageBytes.empty() ? 0 : messageStart));
  out.u32(0);  // reserved (IT's encrypted edit timer; "OMPT" for OpenMPT - no marker is written)
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    int pan = clampInt(module.header.channelPan[static_cast<std::size_t>(channel)], 0, 255);
    // The byte's low 7 bits are 0..64 / 100 (surround); bit 7 disables the channel.
    pan &= 0x7F;
    if (pan > 64 && pan != 100) pan = 100;
    if (module.header.channelMuted[static_cast<std::size_t>(channel)]) pan |= 0x80;
    out.u8(static_cast<std::uint32_t>(pan));
  }
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    out.u8(static_cast<std::uint32_t>(
        clampInt(module.header.channelVolume[static_cast<std::size_t>(channel)], 0, 64)));
  }

  // ---- orders ----
  for (const std::uint8_t entry : orders) out.u8(entry);

  // ---- offset tables ----
  for (std::size_t i = 0; i < instrumentCount; ++i) {
    out.u32(static_cast<std::uint32_t>(instrumentHeadersPos + i * 554));
  }
  for (std::size_t i = 0; i < sampleCount; ++i) {
    out.u32(static_cast<std::uint32_t>(sampleHeadersPos + i * 80));
  }
  std::size_t patternCursor = patternsPos;
  for (std::size_t i = 0; i < patternCount; ++i) {
    if (packedPatterns[i].empty()) {
      out.u32(0);
    } else {
      out.u32(static_cast<std::uint32_t>(patternCursor));
      patternCursor += packedPatterns[i].size();
    }
  }

  // ---- MIDI macro configuration (before the message, after the offset tables) ----
  if (module.midiMacros.embedded) {
    const auto writeField = [&out](const std::string& text) {
      const std::size_t limit = std::min<std::size_t>(text.size(), 31);
      for (std::size_t i = 0; i < limit; ++i) {
        out.u8(static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])));
      }
      for (std::size_t i = limit; i < static_cast<std::size_t>(MidiMacroConfig::kFieldBytes); ++i) {
        out.u8(0);
      }
    };
    for (const std::string& text : module.midiMacros.global) writeField(text);
    for (const std::string& text : module.midiMacros.parametered) writeField(text);
    for (const std::string& text : module.midiMacros.fixed) writeField(text);
  }

  // ---- message, patterns ----
  out.append(messageBytes);
  for (const std::vector<std::uint8_t>& packed : packedPatterns) out.append(packed);

  // ---- sample headers ----
  std::size_t sampleDataCursor = sampleDataPos;
  for (const SampleWrite& sample : samples) {
    writeSampleHeader(out, sample, sample.present ? static_cast<std::uint32_t>(sampleDataCursor)
                                                  : 0u);
    sampleDataCursor += sample.dataBytes;
  }

  // ---- instrument headers ----
  for (std::size_t i = 0; i < instrumentCount; ++i) {
    writeInstrumentHeader(out, (*instruments)[i], static_cast<int>(sampleCount));
  }

  // ---- sample data (signed 16-bit little-endian; stereo is PLANAR: all L frames then all R frames per ITTECH.TXT) ----
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const Sample& source = module.samples[samples[i].sourceIndex];
    if (!samples[i].present) continue;
    const int channels = samples[i].stereo ? 2 : 1;
    const std::size_t frames = static_cast<std::size_t>(samples[i].lengthFrames);
    for (int ch = 0; ch < channels; ++ch) {
      for (std::size_t f = 0; f < frames; ++f) {
        const std::size_t idx = f * static_cast<std::size_t>(channels) + static_cast<std::size_t>(ch);
        const std::int16_t value = idx < source.pcm.size() ? source.pcm[idx] : 0;
        out.u8(static_cast<std::uint32_t>(static_cast<std::uint16_t>(value) & 0xFF));
        out.u8(static_cast<std::uint32_t>((static_cast<std::uint16_t>(value) >> 8) & 0xFF));
      }
    }
  }

  if (out.size() != sampleDataPos + sampleDataBytes) {
    return fail(Code::CorruptHeader, "internal layout error: wrote " + std::to_string(out.size()) +
                                         " bytes but planned " +
                                         std::to_string(sampleDataPos + sampleDataBytes));
  }
  return Result<std::vector<std::uint8_t>>{std::move(out.bytes), Error{}};
}

}  // namespace akseq::codec::it
