// Akao Sequencer — Standard MIDI File (SMF) import, the target-aware pipeline.
// docs/143: strict parser, target-driven velocity, ramp detection for the merged mode,
// pitch bend through the sony_seq_import A4+D8 law, GM drum-channel routing.

#include "akseq/midi/midi_import.h"

#include "akseq/config/target_effects.h"
#include "akseq/midi/midi_calibration.h"
#include "akseq/midi/midi_modulation.h"
#include "akseq/midi/midi_pitch.h"
#include "akseq/midi/midi_repeats.h"
#include "akseq/midi/midi_slur.h"

#include "midi_structure.h"

#include "midi_smf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace akseq::midi {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::kMaxModelTracks;
using codec::akao::kPpqn;
using codec::akao::Sequence;
using codec::akao::Track;
// THE SHARED PARSE (docs/153 §153.2): the parser and its result types live in the internal header so the
// analysis pass (midi_analysis.cpp) reads exactly the same file conversion does.
using detail::EvKind;
using detail::ParsedFile;
using detail::RawEvent;
using detail::TempoChange;

// ---------------------------------------------------------------------------
// Laws shared with the rest of the codebase (duplicated deliberately and small:
// the V1_0 tempo law lives in midi_io.cpp, the velocity law in sony_seq_import.cpp).
// ---------------------------------------------------------------------------

constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;

std::uint16_t bpmToAkaoPeriod(double bpm, std::int32_t ppqn) {
  if (bpm <= 0.0) return 25800;
  const double period = (bpm * ppqn * 65536.0 * (kFreqV1 / kClockPer8)) / 60.0;
  return static_cast<std::uint16_t>(
      std::clamp<int>(static_cast<int>(std::lround(period)), 1, 65535));
}

// The ramp detector's law (docs/143 §4). A "run" is a sustained one-directional drift: the
// neighbours are close in time and step, the run has enough events and span to be a gesture, and
// every nonzero step moves the same way (a wobble is not a slide).
constexpr std::int32_t kRampGapTicks = 48;   // one beat at 48 PPQN
constexpr int kRampMaxStep = 24;             // levels per event
constexpr std::size_t kRampMinEvents = 3;
constexpr std::int32_t kRampMinSpan = 6;
constexpr double kBendSkipCents = 5.0;       // below the D8 grid
constexpr double kDefaultBendSemitones = 2.0;
constexpr int kDrumChannel = 9;              // "channel 10" in every MIDI document

// ---------------------------------------------------------------------------
// The SMF parser. Everything structural that the old importer tolerated into silence is an
// error here: a partial import must never report success. The parser's result types are in
// midi_smf.h (shared with the analysis pass, docs/153 §153.2); only its implementation is here.
// ---------------------------------------------------------------------------

bool readVLQ(const std::uint8_t* data, std::size_t size, std::size_t& pos, std::uint32_t& out) {
  out = 0;
  for (int i = 0; i < 4; ++i) {
    if (pos >= size) return false;
    const std::uint8_t b = data[pos++];
    out = (out << 7) | (b & 0x7F);
    if ((b & 0x80) == 0) return true;
  }
  return true;
}

bool parseSmf(const std::vector<std::uint8_t>& data, ParsedFile& out, std::string* error) {
  auto fail = [error](const std::string& what) {
    if (error != nullptr) *error = what;
    return false;
  };

  std::size_t pos = 0;
  // RIFF-wrapped RMID (.rmi): the MIDI data starts at the MThd signature past the RIFF header.
  if (data.size() >= 4 && data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F') {
    bool found = false;
    const std::size_t scanEnd = std::min<std::size_t>(data.size(), 1024);
    for (std::size_t i = 4; i + 4 <= scanEnd; ++i) {
      if (data[i] == 'M' && data[i + 1] == 'T' && data[i + 2] == 'h' && data[i + 3] == 'd') {
        pos = i;
        found = true;
        break;
      }
    }
    if (!found) return fail("RIFF container carries no MThd chunk: not a MIDI file");
  }

  if (data.size() < pos + 14 || data[pos] != 'M' || data[pos + 1] != 'T' || data[pos + 2] != 'h' ||
      data[pos + 3] != 'd') {
    return fail("Not a valid MIDI file (missing MThd header)");
  }
  const std::uint32_t headerLen = (static_cast<std::uint32_t>(data[pos + 4]) << 24) |
                                  (static_cast<std::uint32_t>(data[pos + 5]) << 16) |
                                  (static_cast<std::uint32_t>(data[pos + 6]) << 8) |
                                  static_cast<std::uint32_t>(data[pos + 7]);
  if (headerLen < 6) return fail("MThd chunk is shorter than the six bytes every SMF must have");
  out.format = static_cast<std::uint16_t>((data[pos + 8] << 8) | data[pos + 9]);
  const std::uint16_t numTracks = static_cast<std::uint16_t>((data[pos + 10] << 8) | data[pos + 11]);
  const std::uint16_t division = static_cast<std::uint16_t>((data[pos + 12] << 8) | data[pos + 13]);
  // 64-BIT ON PURPOSE: headerLen is a declared (untrusted) 32-bit length, and `8 + headerLen`
  // wraps in uint32_t for a claim near 4 GiB, leaving pos stuck on the MThd it just read.
  pos += static_cast<std::size_t>(8) + headerLen;

  if (out.format == 2) {
    return fail("Format 2 MIDI files are a collection of independent sequences, not one song; "
                "8Cetra does not stack them on top of each other");
  }
  if ((division & 0x8000) != 0) {
    return fail("SMPTE-timed MIDI file (division has the high bit): its ticks are timecode "
                "frames, not quarter-note divisions, and importing it at 48 PPQN would play it "
                "at the wrong speed");
  }
  if (division == 0) return fail("MIDI file declares a zero time division");
  out.division = division;
  // The model runs at 48 PPQN whatever the file says; every tick below is rescaled.
  const double tickScale = static_cast<double>(kPpqn) / static_cast<double>(division);

  std::size_t tracksFound = 0;
  while (pos + 8 <= data.size()) {
    const std::uint32_t chunkLen = (static_cast<std::uint32_t>(data[pos + 4]) << 24) |
                                   (static_cast<std::uint32_t>(data[pos + 5]) << 16) |
                                   (static_cast<std::uint32_t>(data[pos + 6]) << 8) |
                                   static_cast<std::uint32_t>(data[pos + 7]);
    const bool isTrack = data[pos] == 'M' && data[pos + 1] == 'T' && data[pos + 2] == 'r' &&
                         data[pos + 3] == 'k';
    pos += 8;
    if (pos + chunkLen > data.size()) {
      return fail("MIDI file is truncated: the chunk at byte " + std::to_string(pos - 8) +
                  " declares " + std::to_string(chunkLen) + " bytes but the file ends early");
    }
    const std::size_t trackEnd = pos + chunkLen;
    if (!isTrack) {
      pos = trackEnd;  // an unknown chunk is skipped whole, never interpreted
      continue;
    }
    ++tracksFound;
    const int sourceTrack = static_cast<int>(tracksFound) - 1;
    if (out.trackNames.size() < tracksFound) out.trackNames.resize(tracksFound);

    std::uint32_t currentTick = 0;
    std::uint8_t runningStatus = 0;
    while (pos < trackEnd) {
      std::uint32_t delta = 0;
      if (!readVLQ(data.data(), trackEnd, pos, delta)) {
        return fail("Truncated VLQ delta-time in MTrk chunk " + std::to_string(tracksFound - 1));
      }
      currentTick += delta;
      const std::int32_t tick = static_cast<std::int32_t>(std::lround(static_cast<double>(currentTick) * tickScale));
      if (pos >= trackEnd) {
        return fail("MTrk chunk " + std::to_string(tracksFound - 1) +
                    " ends after a delta-time with no event");
      }
      std::uint8_t status = data[pos];
      if ((status & 0x80) != 0) {
        // SysEx (F0/F7) and meta (FF) CANCEL running status per the SMF spec: neither carries
        // note data, so storing one would read a following data byte as a continuation and
        // misparse it as a meta event body.
        runningStatus = status < 0xF0 ? status : 0;
        ++pos;
      } else {
        if (runningStatus == 0) {
          return fail("MIDI data byte with no running status in MTrk chunk " +
                      std::to_string(tracksFound - 1));
        }
        status = runningStatus;
      }

      if (status == 0xFF) {
        if (pos >= trackEnd) return fail("Truncated meta event");
        const std::uint8_t metaType = data[pos++];
        std::uint32_t metaLen = 0;
        if (!readVLQ(data.data(), trackEnd, pos, metaLen) || pos + metaLen > trackEnd) {
          return fail("Truncated meta event in MTrk chunk " + std::to_string(tracksFound - 1));
        }
        if (metaType == 0x51 && metaLen == 3) {
          TempoChange tempo;
          tempo.tick = tick;
          tempo.usPerBeat = (static_cast<std::uint32_t>(data[pos]) << 16) |
                            (static_cast<std::uint32_t>(data[pos + 1]) << 8) | data[pos + 2];
          if (tempo.usPerBeat > 0) out.tempos.push_back(tempo);
        } else if (metaType == 0x03 && metaLen > 0) {
          // THE TRACK NAME, kept per source track: it is the only human label a multi-track file gives
          // its parts, and the MIDI import's patch report uses it. The FIRST name is also the song name,
          // which is what the shell shows (unchanged).
          const std::string name(reinterpret_cast<const char*>(data.data() + pos), metaLen);
          if (out.songName.empty()) out.songName = name;
          if (out.trackNames[static_cast<std::size_t>(sourceTrack)].empty()) {
            out.trackNames[static_cast<std::size_t>(sourceTrack)] = name;
          }
        } else if (metaType == 0x2F) {
          pos = trackEnd;
          break;
        } else if (metaType == 0x58 && metaLen >= 2) {
          // THE BAR GRID (docs/153 §153.6): the repeat detector and the score both need the meter, which
          // this parser used to skip. A denominator exponent over 7 is not a value an SMF player can
          // mean; it is clamped rather than shifting into undefined territory.
          detail::MeterChange meter;
          meter.tick = tick;
          meter.numerator = std::max<int>(1, data[pos]);
          const int exponent = std::min<int>(data[pos + 1], 7);
          meter.denominator = 1 << exponent;
          out.meters.push_back(meter);
        } else if (metaType == 0x06 || metaType == 0x07 || metaType == 0x01 || metaType == 0x05) {
          // MARKERS, CUES, TEXT AND LYRICS. The loop conventions in the wild are ordinary text/marker
          // events ("loopStart"/"loopEnd" is the Final Fantasy convention), so they are kept in file
          // order with their type. Bounded so a pathological file cannot grow the parse without limit.
          if (metaLen <= 1024 && out.texts.size() < 512) {
            detail::MidiMetaText entry;
            entry.tick = tick;
            entry.type = metaType;
            entry.text.assign(reinterpret_cast<const char*>(data.data() + pos), metaLen);
            out.texts.push_back(std::move(entry));
          } else {
            ++out.unknownMetaCount;
          }
        } else if (metaType == 0x59) {
          ++out.keySignatureCount;  // no model representation; counted and reported
        } else if (metaType == 0x54) {
          ++out.smpteOffsetCount;  // SMPTE division is already refused; this is the offset event
        } else if (metaType == 0x7F) {
          ++out.sequencerSpecificCount;
        } else {
          ++out.unknownMetaCount;
        }
        pos += metaLen;
        continue;
      }

      if (status == 0xF0 || status == 0xF7) {
        std::uint32_t sysexLen = 0;
        if (!readVLQ(data.data(), trackEnd, pos, sysexLen) || pos + sysexLen > trackEnd) {
          return fail("Truncated SysEx event in MTrk chunk " + std::to_string(tracksFound - 1));
        }
        // SYSEX IS KEPT, NOT SKIPPED (docs/153 §153.4): a GM/GS/XG reset changes channel state, and the
        // calibration pass has to see it. Bounded like the text events.
        if (out.sysex.size() < 64 && sysexLen <= 4096) {
          detail::SysexEvent sysex;
          sysex.tick = tick;
          sysex.bytes.assign(data.begin() + static_cast<std::ptrdiff_t>(pos),
                             data.begin() + static_cast<std::ptrdiff_t>(pos + sysexLen));
          out.sysex.push_back(std::move(sysex));
        }
        pos += sysexLen;
        continue;
      }
      if (status >= 0xF0) {
        // System common (F1/F2/F3 carry 1/2/1 data bytes; the rest carry none in a file).
        static constexpr int kSystemBytes[16] = {1, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        const int extra = kSystemBytes[status & 0x0F];
        if (pos + extra > trackEnd) return fail("Truncated system event");
        pos += static_cast<std::size_t>(extra);
        continue;
      }

      const std::uint8_t type = status & 0xF0;
      const std::uint8_t ch = status & 0x0F;
      const int dataBytes = (type == 0xC0 || type == 0xD0) ? 1 : 2;
      if (pos + dataBytes > trackEnd) {
        return fail("Truncated channel event in MTrk chunk " + std::to_string(tracksFound - 1));
      }

      RawEvent ev;
      ev.tick = tick;
      ev.ch = ch;
      ev.a = data[pos];
      ev.b = dataBytes > 1 ? data[pos + 1] : 0;
      ev.sourceTrack = sourceTrack;
      pos += static_cast<std::size_t>(dataBytes);

      if (type == 0x80) {
        ev.kind = EvKind::NoteOff;
      } else if (type == 0x90) {
        ev.kind = ev.b == 0 ? EvKind::NoteOff : EvKind::NoteOn;  // velocity 0 IS a note-off
      } else if (type == 0xB0) {
        ev.kind = EvKind::Control;
      } else if (type == 0xC0) {
        ev.kind = EvKind::Program;
      } else if (type == 0xE0) {
        ev.kind = EvKind::Bend;
      } else if (type == 0xA0) {
        // Polyphonic aftertouch: no AKAO representation, but the analysis counts and reports it rather
        // than walking past it like the old parser did.
        ev.kind = EvKind::PolyPressure;
      } else if (type == 0xD0) {
        ev.kind = EvKind::ChannelPressure;
      } else {
        continue;
      }
      out.events.push_back(ev);
    }
    pos = trackEnd;
  }

  out.declaredTracks = static_cast<int>(numTracks);
  out.foundTracks = static_cast<int>(tracksFound);
  if (tracksFound == 0) return fail("MIDI file declares tracks but carries no MTrk chunk");
  if (tracksFound < numTracks) {
    return fail("MIDI file declares " + std::to_string(numTracks) + " tracks but carries " +
                std::to_string(tracksFound));
  }

  std::stable_sort(out.events.begin(), out.events.end(),
                   [](const RawEvent& a, const RawEvent& b) { return a.tick < b.tick; });
  return true;
}

// ---------------------------------------------------------------------------
// The level streams: the ramp detector (docs/143 §4).
// ---------------------------------------------------------------------------

struct LevelChange {
  std::int32_t tick = 0;
  int value = 0;      // a set's new level, a fade's target
  bool fade = false;  // true: glide from the level in force to `value` over `length` ticks
  int length = 0;     // fade only, 1..255 (the length byte saturates at 255)
};

struct LevelStats {
  int collapses = 0;  // consecutive equal values collapsed before detection
  int ramps = 0;
  int sets = 0;
  int fades = 0;
};

// One linear glide of at most 255 ticks: the length byte cannot say more, so a longer ramp is
// chained segments with linearly interpolated landing values.
void emitFade(std::vector<LevelChange>& out, std::int32_t t0, int v0, std::int32_t t1, int v1,
              LevelStats& stats) {
  const std::int32_t total = std::max<std::int32_t>(t1 - t0, 1);
  std::int32_t done = 0;
  while (done < total) {
    const std::int32_t len = std::min<std::int32_t>(total - done, 255);
    LevelChange change;
    change.tick = t0 + done;
    change.value = std::clamp(v0 + (v1 - v0) * (done + len) / total, 0, 127);
    change.fade = true;
    change.length = static_cast<int>(len);
    out.push_back(change);
    ++stats.fades;
    done += len;
  }
}

struct LevelLaw {
  std::int32_t gapTicks = kRampGapTicks;
  int maxStep = kRampMaxStep;
  int minEvents = static_cast<int>(kRampMinEvents);
};

void buildLevels(const std::vector<std::pair<std::int32_t, int>>& stream, bool allowFades,
                 const LevelLaw& law, std::vector<LevelChange>& out, LevelStats& stats) {
  if (stream.empty()) return;
  // Consecutive equal values collapse first: DAW-rendered automation repeats its level a lot.
  // A→B→A stays three real changes; per-track redundancy is decided at fan-out.
  std::vector<std::pair<std::int32_t, int>> pts;
  for (const auto& point : stream) {
    if (!pts.empty() && point.second == pts.back().second) {
      ++stats.collapses;
      continue;
    }
    pts.push_back(point);
  }

  std::size_t i = 0;
  while (i < pts.size()) {
    if (allowFades) {
      std::size_t j = i;
      int direction = 0;
      bool directionFlip = false;
      while (j + 1 < pts.size() && pts[j + 1].first - pts[j].first <= law.gapTicks &&
             std::abs(pts[j + 1].second - pts[j].second) <= law.maxStep) {
        const int step = pts[j + 1].second - pts[j].second;
        if (step != 0) {
          if (direction == 0) direction = step > 0 ? 1 : -1;
          if ((step > 0 ? 1 : -1) != direction) directionFlip = true;
        }
        ++j;
      }
      const bool isRun = (j - i + 1) >= static_cast<std::size_t>(law.minEvents) &&
                         (pts[j].first - pts[i].first) >= kRampMinSpan &&
                         pts[j].second != pts[i].second && !directionFlip;
      if (isRun) {
        LevelChange set;
        set.tick = pts[i].first;
        set.value = pts[i].second;
        out.push_back(set);
        ++stats.sets;
        emitFade(out, pts[i].first, pts[i].second, pts[j].first, pts[j].second, stats);
        ++stats.ramps;
        i = j + 1;
        continue;
      }
    }
    LevelChange set;
    set.tick = pts[i].first;
    set.value = pts[i].second;
    out.push_back(set);
    ++stats.sets;
    ++i;
  }
}

// ---------------------------------------------------------------------------
// The pitch bend law (sony_seq_import.cpp's, in its standalone shape): each gesture becomes an
// instant A4 whole-semitone step (RELATIVE to the step already in force) plus an ABSOLUTE D8
// residual, chosen together so the pair lands closest to the gesture's cents on the player's
// grid (D8 moves raw * 1.5 / 16 semitones per unit, about 9.4 cents).
// ---------------------------------------------------------------------------

void emitBend(std::vector<Event>& events, std::int32_t tick, double cents, int& emittedStep,
              int& emittedRaw) {
  int bestStep = emittedStep;
  int bestRaw = emittedRaw;
  double bestError = 1e9;
  const int centerStep = static_cast<int>(std::lround(cents / 100.0));
  for (int step = std::max(centerStep - 1, -127); step <= std::min(centerStep + 1, 127); ++step) {
    const double residual = cents - static_cast<double>(step) * 100.0;
    for (int raw = -127; raw <= 127; ++raw) {
      const double applied = static_cast<double>(std::llround(static_cast<double>(raw) * 1.5)) /
                             16.0 * 100.0;
      const double err = std::abs(residual - applied);
      if (err < bestError) {
        bestError = err;
        bestStep = step;
        bestRaw = raw;
      }
    }
  }
  if (bestStep != emittedStep) {
    Event slide;
    slide.tick = tick;
    slide.opcode = 0xA4;
    slide.category = Category::Control;
    slide.mnemonic = "PitchSlide";
    slide.operandBytes = 2;
    slide.raw[0] = 1;  // instantaneous: the bend is a step, not a glide
    slide.raw[1] = static_cast<std::uint8_t>(
        static_cast<std::int8_t>(std::clamp(bestStep - emittedStep, -127, 127)));
    slide.operand = 1;
    events.push_back(slide);
    emittedStep = bestStep;
  }
  if (bestRaw != emittedRaw) {
    Event tuning;
    tuning.tick = tick;
    tuning.opcode = 0xD8;
    tuning.category = Category::Control;
    tuning.mnemonic = "Tuning";
    tuning.operandBytes = 1;
    tuning.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(bestRaw));
    tuning.operand = bestRaw;
    events.push_back(tuning);
    emittedRaw = bestRaw;
  }
}

Event makeControl(std::int32_t tick, std::uint8_t opcode, const char* mnemonic,
                  std::initializer_list<std::uint8_t> raw, int operand = 0) {
  Event ev;
  ev.tick = tick;
  ev.opcode = opcode;
  ev.category = Category::Control;
  ev.mnemonic = mnemonic;
  int i = 0;
  for (std::uint8_t b : raw) ev.raw[static_cast<std::size_t>(i++)] = b;
  if (i > 0) {
    ev.operandBytes = static_cast<std::uint8_t>(i);
    ev.operand = operand;
  }
  return ev;
}

// Controls before notes at the same tick: a program change, a level or a bend that lands on a
// note's own tick shapes that note. Among controls the push order (stable) decides.
int eventRank(const Event& e) { return e.category == Category::Note ? 1 : 0; }

// ---------------------------------------------------------------------------
// The conversion.
// ---------------------------------------------------------------------------

struct SoundingNote {
  int track = 0;
  int key = 0;
  std::int32_t startTick = 0;
  bool sustained = false;
};

// ONE PROGRAM CHANGE AS ITS OWN SOURCE TRACK MEANT IT (docs/153 §153.11k). The old report said
// "patches: 22 of 22 resolved" and named nothing, which is exactly the user's complaint that the
// imported patches do not match the configured driver ones. A record per change lets the report print
// the GM pair, the catalogue program it resolved to and its name, which source track carried it, and how
// many instruments claim that patch.
struct PatchResolution {
  int sourceTrack = 0;
  std::int32_t tick = 0;
  int gmBank = 0;
  int gmPatch = 0;
  int program = -1;
  bool resolved = false;
  int exactClaimants = 0;  // instruments declaring exactly this bank + patch
  int patchClaimants = 0;  // instruments declaring this patch on ANY bank (the GM 48 six-way case)
};

// A SOURCE MIDI TRACK'S OWN PATCH STATE ON ONE CHANNEL. MIDI says bank/program are channel state, but
// a Format-1 part carries its own Program Change at its own start; several parts share one channel and
// alternate (the user's file: channel 0 = Flute Alt / Trumpet / Harp), so the channel-global state
// cannot say which patch a note meant. This is the per-part memory: only that track's own CC 0/32 and
// Program Changes move it, and it is what makes the patch report say WHICH part got WHICH program.
struct SourceTrackState {
  int bankMsb = 0;
  int bankLsb = 0;
  int program = 0;
  bool programKnown = false;
  std::vector<int> lanes;  // the model tracks this part owns: its own (channel, source track) pool
  std::int32_t lastNoteTick = -1;
};

struct ChannelState {
  int bankMsb = 0;
  int bankLsb = 0;
  int program = 0;               // resolved through the model's GM definitions
  bool programKnown = false;
  double bendSemitones = kDefaultBendSemitones;  // GM's own default, overridable by RPN 0
  int bendValue = 8192;
  int rpnMsb = -1;               // the RPN number being selected, CC 101/100
  int rpnLsb = -1;
  int rpnValue = -1;             // MSB<<7 | LSB of the selected RPN, -1 = none/null
  // NRPN selection + the data-entry target space (audit finding: an NRPN 0109 data entry after an RPN must
  // not overwrite the RPN's value; the analysis pass already keeps this flag).
  int nrpnMsb = -1;
  int nrpnLsb = -1;
  int nrpnValue = -1;
  bool dataEntryIsNrpn = false;
  // CC 91 state for tracks born later; -1 = the file never set it (the default stamp applies then).
  int reverbDepth = -1;
  bool rpnUsed = false;          // RPN 0 actually set a sensitivity
  bool sustain = false;
  // CC 68 legato footswitch state, so a track born while it is down opens with the slur on (docs/153 §153.3).
  bool legatoOn = false;
  // The file itself carries CC 68 legato state on this channel: that is explicit slur intent, so the
  // auto-slur inference must leave this channel's parts alone (docs/153 §153.11k).
  bool explicitLegato = false;
  int bendCoarse = 0;
  int bendFine = 0;
  std::vector<int> tracks;       // every lane the channel owns (all source tracks), in birth order
  std::map<int, SourceTrackState> sourceTracks;  // source MIDI track -> its own patch state and lanes
  std::vector<SoundingNote> sounding;
  std::map<int, std::vector<std::pair<std::int32_t, int>>> ccStream;  // CC 7/10/11
  // CC 1 for the modulation detector, and the RPN 5 range that turns it into cents (docs/153 §153.3/4).
  std::vector<MidiCcPoint> cc1;
  int modulationDepthCents = 50;
  int dataMsb = 0;
  int dataLsb = 0;
  // RPN 1/2 channel tuning (docs/153 §153.4): written as 0xC0 transpose plus the 0xD8 residual.
  int fineTuneCents = 0;
  int coarseTuneSemitones = 0;
  bool tuningUsed = false;
  bool receivedLevel[128] = {};
  int levelValue[128] = {};      // the last value each CC carried; the track-birth stamp reads this
};

struct ImportStats {
  int notes = 0;
  int drumNotes = 0;
  int drumMisses = 0;
  int ignoredDrumPCs = 0;
  int patchMatches = 0;
  int patchTotal = 0;
  int patchAmbiguousPatches = 0;
  int programForcedLanes = 0;  // new lanes the program-immutability law had to create
  int channelNotes[16] = {};   // per MIDI channel, for the drum-routing sentence
  int bendsCarried = 0;
  int bendsDropped = 0;
  int rpnChannels = 0;
  int sustained = 0;
  int flushed = 0;
  int stolen = 0;
  int droppedCC[128] = {};
  int collapsed = 0;
  int redundant = 0;
  int ramps = 0;
  int sets = 0;
  int fades = 0;
  int pcEvents = 0;
  int aftertouch = 0;
  int slidesEmitted = 0;
  int slideEventsFolded = 0;
  int slidesChained = 0;
  int tuningEvents = 0;
  int pedalEvents = 0;
  int aftertouchMapped = 0;
  int legatoEvents = 0;
  int legatoMapped = 0;
  int resetEvents = 0;
  int songLoops = 0;
  int repeatFolds = 0;
  int repeatBarsFolded = 0;
  int repeatEventsRemoved = 0;
  int volumeStepsOnly = 0;
};

}  // namespace

namespace detail {

bool loadAndParseMidiFile(const std::string& path, ParsedFile& out, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error != nullptr) *error = "Failed to open MIDI file: " + path;
    return false;
  }
  const std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)),
                                       std::istreambuf_iterator<char>());
  return parseSmf(data, out, error);
}

}  // namespace detail

bool importMidiFile(const std::string& path, const config::InstrumentModel& model,
                    const MidiImportOptions& options, MidiImportResult& out, std::string* error) {
  auto fail = [error](const std::string& what) {
    if (error != nullptr) *error = what;
    return false;
  };

  std::ifstream in(path, std::ios::binary);
  if (!in) return fail("Failed to open MIDI file: " + path);
  std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());

  ParsedFile parsed;
  if (!parseSmf(data, parsed, error)) return false;

  const std::string& target = options.targetDriverId;
  const bool nativeVelocity = target == "ffx" || target == "it";
  const bool oneToOne = nativeVelocity;
  // docs/153 §153.3: "Off" means the target has no reverb/echo unit (IT by the user's rule, and FFX's
  // writer carries its own per-track send), so no C2/EA pair is stamped and CC 91 is counted as dropped.
  const bool keepReverb = !nativeVelocity && options.choices.reverb != MidiEffectChoice::Off;

  // The target's capability row, read once: every native-vs-baked decision below is gated on it, so an
  // effect the target would drop is never written (docs/153 §153.2).
  const config::TargetEffectCapabilities* targetCaps = config::targetEffectCapabilities(target);
  const auto supportsFamily = [targetCaps](config::MidiEffectFamily family) {
    return targetCaps != nullptr && config::supportsNative(*targetCaps, family);
  };
  const bool canNativeSustain = supportsFamily(config::MidiEffectFamily::SustainPedal);
  const bool canMapAftertouch = supportsFamily(config::MidiEffectFamily::Expression);
  const bool canNativeLegato = supportsFamily(config::MidiEffectFamily::Legato);

  Sequence& seq = out.sequence;
  seq = Sequence{};
  seq.ppqn = kPpqn;
  seq.reverbType = target == "it" ? 0 : 1;
  seq.tracks.resize(kMaxModelTracks);

  int defaultPiano = 0;
  if (const auto* inst = model.instrumentForGm(0, 0)) defaultPiano = inst->program;

  std::vector<ChannelState> channels(16);
  for (auto& ch : channels) ch.program = defaultPiano;

  // Per-track conversion state, indexed by track. -1 means "never set" for the levels.
  std::vector<std::vector<Event>> trackEvents(kMaxModelTracks);
  std::vector<std::vector<int>> trackVelocities(kMaxModelTracks);
  std::vector<int> lastVolume(kMaxModelTracks, -1);
  std::vector<int> lastExpression(kMaxModelTracks, -1);
  std::vector<int> lastPan(kMaxModelTracks, -1);
  std::vector<int> lastProgram(kMaxModelTracks, -1);
  std::vector<int> lastBendStep(kMaxModelTracks, 0);
  std::vector<int> lastBendRaw(kMaxModelTracks, 0);
  std::vector<int> lastLegato(kMaxModelTracks, -1);  // -1 = never set, 0 = off, 1 = slur on
  std::vector<int> lastReverbDepth(kMaxModelTracks, -1);
  std::vector<int> trackChannel(kMaxModelTracks, -1);
  std::vector<bool> trackUsed(kMaxModelTracks, false);
  // THE LANE LABEL (docs/153 §153.11k): a lane is one (channel, source MIDI track, program) part. The
  // program is fixed once the lane is used; -1 means the lane is between owners after a ceiling steal.
  std::vector<int> laneProgram(kMaxModelTracks, -1);
  std::vector<int> laneLastKey(kMaxModelTracks, 60);
  std::vector<int> laneNotes(kMaxModelTracks, 0);
  std::vector<int> laneSourceTrack(kMaxModelTracks, -1);
  std::vector<PatchResolution> patchResolutions;
  int totalTracks = 0;
  ImportStats stats;

  auto setLevelAt = [&](int track, std::int32_t tick, std::uint8_t opcode, int value) {
    int& last = opcode == 0xA3   ? lastVolume[static_cast<std::size_t>(track)]
                : opcode == 0xA8 ? lastExpression[static_cast<std::size_t>(track)]
                                 : lastPan[static_cast<std::size_t>(track)];
    if (value == last) return;
    const char* mnemonic = opcode == 0xA3 ? "Volume" : opcode == 0xA8 ? "Expression" : "Pan";
    trackEvents[static_cast<std::size_t>(track)].push_back(
        makeControl(tick, opcode, mnemonic, {static_cast<std::uint8_t>(value)}, value));
    last = value;
  };

  auto closeNote = [&](int track, std::int32_t startTick, std::int32_t endTick) {
    for (Event& e : trackEvents[static_cast<std::size_t>(track)]) {
      if (e.category == Category::Note && e.tick == startTick && e.duration == 0) {
        e.duration = std::max<std::int32_t>(endTick - startTick, 1);
        e.deltaTime = e.duration;
        break;
      }
    }
  };

  // ---- the lane pool: one lane is one (channel, source MIDI track, program) part -------------------
  //
  // TWO LAWS FROM THE 2026-11-04 CLOUD SMILES INVESTIGATION (docs/153 §153.11k), and they are the
  // difference between the old per-channel allocator and a correct one:
  //
  //   * A LANE NEVER CHANGES PROGRAM. The old walk let a note of a new program take any free lane of the
  //     channel and then stamped the channel's Program Change on every track it owned, so one model track
  //     carried two programs and the change re-voiced the rest of that track. A new program means a NEW
  //     LANE, up to the model's 64-track ceiling - the fix `planMidiTrackLayout` documents as its own law.
  //   * A LANE BELONGS TO A SOURCE TRACK. A Format-1 file's parts that share one MIDI channel (the user's
  //     channel 0 carries Flute Alt, Trumpet and Harp) keep their own lane pools, so one part's patch,
  //     voice leading and legato never leak into another part's notation.
  //
  // The ranked choice inside the pool is the planner's: a free lane of the SAME program always wins over
  // creating one, the nearest previous pitch wins among them, and a used lane wins over an unused one.
  auto sourceTrackState = [&](ChannelState& ch, int sourceTrack) -> SourceTrackState& {
    const auto found = ch.sourceTracks.find(sourceTrack);
    if (found != ch.sourceTracks.end()) return found->second;
    SourceTrackState state;
    state.program = defaultPiano;  // a part with no Program Change of its own plays the GM default
    return ch.sourceTracks.emplace(sourceTrack, std::move(state)).first->second;
  };

  // The state a lane is born with: the channel's current sound, not the file's defaults. Shared by a new
  // lane and by a lane reassigned at the 64-lane ceiling.
  auto initializeLaneState = [&](ChannelState& ch, int track, int program, std::int32_t tick) {
    trackEvents[static_cast<std::size_t>(track)].push_back(
        makeControl(tick, 0xA1, "ProgramChange", {static_cast<std::uint8_t>(program & 0xFF)}, program));
    lastProgram[static_cast<std::size_t>(track)] = program;
    if (ch.receivedLevel[7]) setLevelAt(track, tick, 0xA3, ch.levelValue[7]);
    if (ch.receivedLevel[11]) setLevelAt(track, tick, 0xA8, ch.levelValue[11]);
    if (ch.receivedLevel[10]) setLevelAt(track, tick, 0xAA, ch.levelValue[10]);
    if (ch.tuningUsed) {
      // A track born after an RPN 1/2 change plays in the channel's tuning.
      trackEvents[static_cast<std::size_t>(track)].push_back(
          makeControl(tick, 0xC0, "Transpose",
                      {static_cast<std::uint8_t>(static_cast<std::int8_t>(ch.coarseTuneSemitones))},
                      ch.coarseTuneSemitones));
      const int residual = std::clamp(
          static_cast<int>(std::lround(ch.fineTuneCents / 9.375)), -128, 127);
      trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
          tick, 0xD8, "Tuning",
          {static_cast<std::uint8_t>(static_cast<std::int8_t>(residual))}, residual));
    }
    if (keepReverb && ch.reverbDepth >= 0) {
      // A track born after CC 91 plays the channel's reverb state (including an explicit 0 = off).
      auto& events = trackEvents[static_cast<std::size_t>(track)];
      if (ch.reverbDepth > 0) {
        events.push_back(makeControl(tick, 0xC2, "ReverbOn", {}));
        events.push_back(makeControl(tick, 0xEA, "ReverbDepth",
                                     {static_cast<std::uint8_t>(ch.reverbDepth & 0xFF),
                                      static_cast<std::uint8_t>((ch.reverbDepth >> 8) & 0xFF), 0},
                                     ch.reverbDepth << 7));
      }
      lastReverbDepth[static_cast<std::size_t>(track)] = ch.reverbDepth << 7;
    }
    if (canNativeSustain && ch.sustain &&
        options.choices.sustainPedal == MidiEffectChoice::Native) {
      trackEvents[static_cast<std::size_t>(track)].push_back(
          makeControl(tick, 0xFB, "SustainPedal", {1}, 1));
      ++stats.pedalEvents;
    }
    if (canNativeLegato && ch.legatoOn &&
        options.choices.legato == MidiEffectChoice::Native) {
      trackEvents[static_cast<std::size_t>(track)].push_back(
          makeControl(tick, 0xCC, "SlurOn", {}));
      lastLegato[static_cast<std::size_t>(track)] = 1;
      ++stats.legatoMapped;
    }
  };

  auto newLane = [&](ChannelState& ch, int sourceTrack, int program, bool drum,
                     std::int32_t tick) -> int {
    // A channel's first lane still prefers the channel's own index (the old importer's track == channel
    // identity, which the tests and the user's reading of the track list both use), then the lowest free
    // slot. Later source tracks on the same channel get their own lanes from the free slot list.
    const int channelIndex = static_cast<int>(&ch - channels.data());
    int track = -1;
    if (channelIndex < kMaxModelTracks && !trackUsed[static_cast<std::size_t>(channelIndex)]) {
      track = channelIndex;
    } else {
      for (int candidate = 0; candidate < kMaxModelTracks; ++candidate) {
        if (!trackUsed[static_cast<std::size_t>(candidate)]) {
          track = candidate;
          break;
        }
      }
    }
    if (track < 0) return -1;
    trackUsed[static_cast<std::size_t>(track)] = true;
    totalTracks = std::max(totalTracks, track + 1);
    trackChannel[static_cast<std::size_t>(track)] = channelIndex;
    laneProgram[static_cast<std::size_t>(track)] = drum ? -2 : program;  // -2: kit lane, program per note
    laneLastKey[static_cast<std::size_t>(track)] = 60;
    laneNotes[static_cast<std::size_t>(track)] = 0;
    laneSourceTrack[static_cast<std::size_t>(track)] = sourceTrack;
    ch.tracks.push_back(track);
    sourceTrackState(ch, sourceTrack).lanes.push_back(track);
    initializeLaneState(ch, track, program, tick);
    return track;
  };

  auto reassignLaneAtCeiling = [&](ChannelState& ch, int sourceTrack, int program, bool drum,
                                   std::int32_t tick) -> int {
    // THE MODEL'S 64-LANE CEILING: nothing is free, so the OLD law applies - the lane whose current note
    // began earliest loses it. The lane's earlier material stays on that model track, which is the one
    // place a lane can still carry two programs; it is counted as a steal and the report says so rather
    // than silently re-voicing anything.
    const SoundingNote* chosen = nullptr;
    for (int pass = 0; pass < 2 && chosen == nullptr; ++pass) {
      for (const SoundingNote& note : ch.sounding) {
        if (pass == 0 && note.sustained) continue;
        if (chosen == nullptr || note.startTick < chosen->startTick) chosen = &note;
      }
    }
    if (chosen == nullptr) return -1;
    const int track = chosen->track;
    const std::int32_t stolenStart = chosen->startTick;
    closeNote(track, stolenStart, tick);
    const auto stolen =
        std::find_if(ch.sounding.begin(), ch.sounding.end(),
                     [track, stolenStart](const SoundingNote& n) {
                       return n.track == track && n.startTick == stolenStart;
                     });
    if (stolen != ch.sounding.end()) ch.sounding.erase(stolen);
    const std::size_t index = static_cast<std::size_t>(track);
    for (auto& entry : ch.sourceTracks) {
      std::vector<int>& pool = entry.second.lanes;
      pool.erase(std::remove(pool.begin(), pool.end(), track), pool.end());
    }
    // The lane's per-track state is reset before it takes the new part, or the inherited levels and the
    // old program would leak into the stolen lane.
    lastProgram[index] = -1;
    lastVolume[index] = -1;
    lastExpression[index] = -1;
    lastPan[index] = -1;
    lastBendStep[index] = 0;
    lastBendRaw[index] = 0;
    lastLegato[index] = -1;
    lastReverbDepth[index] = -1;
    laneProgram[index] = drum ? -2 : program;
    laneLastKey[index] = 60;
    laneNotes[index] = 0;
    laneSourceTrack[index] = sourceTrack;
    sourceTrackState(ch, sourceTrack).lanes.push_back(track);
    initializeLaneState(ch, track, program, tick);
    ++stats.stolen;
    return track;
  };

  // RPN 1/2 tuning -> 0xC0 Transpose (whole semitones) + 0xD8 residual (the 9.375-cent grid), emitted on
  // every track currently owned by the channel (docs/153 §153.4). A track born later inherits it above.
  auto emitChannelTuning = [&](ChannelState& ch, std::int32_t tick) {
    const int residual = std::clamp(
        static_cast<int>(std::lround(static_cast<double>(ch.fineTuneCents) / 9.375)), -128, 127);
    for (const int track : ch.tracks) {
      auto& events = trackEvents[static_cast<std::size_t>(track)];
      events.push_back(makeControl(
          tick, 0xC0, "Transpose",
          {static_cast<std::uint8_t>(static_cast<std::int8_t>(ch.coarseTuneSemitones))},
          ch.coarseTuneSemitones));
      events.push_back(makeControl(tick, 0xD8, "Tuning",
                                   {static_cast<std::uint8_t>(static_cast<std::int8_t>(residual))},
                                   residual));
    }
    ch.tuningUsed = true;
    ++stats.tuningEvents;
  };

  // ONE Program Change resolved from ITS OWN source track's GM bank/patch pair, recorded for the report
  // (docs/153 §153.11k). The bank is the part's bank, not the channel's: a Format-1 part carries its own
  // CC 0/32 before its Program Change, and the user's file does (`CC0 = 0/1` at the change).
  auto resolveGmProgram = [&](int bank, int patch, int sourceTrack, std::int32_t tick) -> int {
    ++stats.patchTotal;
    const config::Instrument* inst = model.instrumentForGm(bank, patch);
    int program = patch;
    bool resolved = false;
    if (inst != nullptr) {
      program = inst->program;
      resolved = true;
    } else if (const config::Sample* sample = model.sampleForGm(bank, patch); sample != nullptr) {
      program = sample->id;
      resolved = true;
    }
    PatchResolution record;
    record.sourceTrack = sourceTrack;
    record.tick = tick;
    record.gmBank = bank;
    record.gmPatch = patch;
    record.program = program;
    record.resolved = resolved;
    // The claimant set is the model's own answer (`InstrumentModel::claimantsForGm`, docs/153 §153.11k):
    // exact-tier claimants first, then the instruments that claim the same patch on another bank. GM 48's
    // six FF7 strings are the measured case: bank 0 selects one of them, the other five are reachable only
    // through a bank select the file did not send.
    const config::GmClaimants claims = model.claimantsForGm(bank, patch);
    record.exactClaimants = static_cast<int>(claims.exact.size());
    record.patchClaimants = static_cast<int>(claims.claimantCount());
    if (resolved) ++stats.patchMatches;
    patchResolutions.push_back(record);
    return program;
  };

  // ---- GM/GS/XG reset SysEx (docs/153 §153.3): honour the reset instead of ignoring it ---------------
  std::vector<std::int32_t> resetTicks;
  for (const detail::SysexEvent& sysex : parsed.sysex) {
    if (detail::isMidiResetSysex(sysex.bytes)) resetTicks.push_back(sysex.tick);
  }
  std::stable_sort(resetTicks.begin(), resetTicks.end());
  std::size_t nextReset = 0;

  // ---- pitch gestures, pre-computed so the walk can fold a slide into one 0xA4 (docs/153 §153.3) ------
  //
  // The pre-pass reproduces only the RPN 0 state, because a gesture's HEIGHT depends on the channel's bend
  // range and that can be set before the music. The walk below already does this for emission; this pass
  // exists so a variable-length 0xA4 can be written at the gesture's first event.
  struct ChannelBendPrep {
    std::vector<MidiBendPoint> points;
    std::vector<std::size_t> eventIndexes;
    std::vector<MidiPitchGesture> gestures;
    std::map<std::size_t, std::size_t> gestureOfEvent;
  };
  std::array<ChannelBendPrep, 16> bendPrep;
  {
    std::array<int, 16> rpnMsb{};
    std::array<int, 16> rpnLsb{};
    std::array<int, 16> rpnValue{};
    // GM default: a channel with no RPN 0 is 2 semitones, NOT 0 — the analysis uses the same default, and
    // a file that relies on the default must yield the same slide gestures in both passes (audit finding).
    std::array<int, 16> bendCoarse{};
    std::array<int, 16> bendFine{};
    std::array<bool, 16> dataEntryIsNrpn{};
    for (int i = 0; i < 16; ++i) {
      rpnMsb[i] = -1;
      rpnLsb[i] = -1;
      rpnValue[i] = -1;
      bendCoarse[i] = 2;
      bendFine[i] = 0;
      dataEntryIsNrpn[i] = false;
    }
    std::size_t nextResetPrep = 0;
    for (std::size_t eventIndex = 0; eventIndex < parsed.events.size(); ++eventIndex) {
      const RawEvent& event = parsed.events[eventIndex];
      const std::size_t channel = static_cast<std::size_t>(event.ch);
      // A GM/GS/XG reset returns the bend range and the parameter selections to their defaults, exactly as
      // the main walk does; the prepass must see that or its gesture heights would disagree with conversion.
      while (nextResetPrep < resetTicks.size() && resetTicks[nextResetPrep] <= event.tick) {
        for (std::size_t c = 0; c < 16; ++c) {
          rpnMsb[c] = -1;
          rpnLsb[c] = -1;
          rpnValue[c] = -1;
          bendCoarse[c] = 2;
          bendFine[c] = 0;
          dataEntryIsNrpn[c] = false;
        }
        ++nextResetPrep;
      }
      if (event.kind == EvKind::Control) {
        switch (event.a) {
          case 100:
            rpnLsb[channel] = event.b;
            rpnValue[channel] = rpnMsb[channel] >= 0 ? (rpnMsb[channel] << 7) | rpnLsb[channel] : -1;
            if (rpnValue[channel] == ((0x7F << 7) | 0x7F)) rpnValue[channel] = -1;
            dataEntryIsNrpn[channel] = false;
            break;
          case 101:
            rpnMsb[channel] = event.b;
            rpnValue[channel] = rpnLsb[channel] >= 0 ? (rpnMsb[channel] << 7) | rpnLsb[channel] : -1;
            if (rpnValue[channel] == ((0x7F << 7) | 0x7F)) rpnValue[channel] = -1;
            dataEntryIsNrpn[channel] = false;
            break;
          case 98:
          case 99:
            // NRPN selected: data entry now belongs to the NRPN space, not to RPN 0/1/2/5.
            dataEntryIsNrpn[channel] = true;
            break;
          case 6:
            if (rpnValue[channel] == 0 && !dataEntryIsNrpn[channel]) bendCoarse[channel] = event.b;
            break;
          case 38:
            if (rpnValue[channel] == 0 && !dataEntryIsNrpn[channel]) bendFine[channel] = event.b;
            break;
          case 121:  // reset all controllers
            rpnMsb[channel] = -1;
            rpnLsb[channel] = -1;
            rpnValue[channel] = -1;
            bendCoarse[channel] = 2;
            bendFine[channel] = 0;
            dataEntryIsNrpn[channel] = false;
            break;
          default:
            break;
        }
      } else if (event.kind == EvKind::Bend) {
        const int bendValue = static_cast<int>(event.a) | (static_cast<int>(event.b) << 7);
        const double semitones = std::clamp(
            static_cast<double>(bendCoarse[channel]) + static_cast<double>(bendFine[channel]) / 100.0,
            0.0, 24.0);
        const double cents = (static_cast<double>(bendValue) - 8192.0) / 8192.0 * semitones * 100.0;
        bendPrep[channel].points.push_back(MidiBendPoint{event.tick, cents});
        bendPrep[channel].eventIndexes.push_back(eventIndex);
      }
    }
    for (ChannelBendPrep& prep : bendPrep) {
      prep.gestures = detectPitchGestures(prep.points, options.choices.pitch.minSlideTicks,
                                          options.choices.pitch.minSlideSemitones);
      for (std::size_t gestureIndex = 0; gestureIndex < prep.gestures.size(); ++gestureIndex) {
        for (std::size_t point = prep.gestures[gestureIndex].firstPoint;
             point <= prep.gestures[gestureIndex].lastPoint; ++point) {
          prep.gestureOfEvent[prep.eventIndexes[point]] = gestureIndex;
        }
      }
    }
  }
  const bool canNativeSlide =
      options.choices.pitch.how == MidiEffectChoice::Native && targetCaps != nullptr &&
      config::supportsNative(*targetCaps, config::MidiEffectFamily::PitchSlide);
  // ONE length-carrying 0xA4 for the whole gesture, plus the 0xD8 residual, instead of one instant step per
  // bend event. The ramp is RELATIVE and starts from the wheel state the gesture's first point declares, so
  // the start offset is written first (emitBend); the landing is computed from the LAST point's cents, a
  // gesture longer than the 255-tick length byte is chained into consecutive relative 0xA4 segments, and the
  // per-track emitted state ends at the gesture's final semitone so the next note-on's reset returns to zero
  // (audit finding).
  auto emitNativeSlide = [&](ChannelState& ch, const ChannelBendPrep& prep,
                             const MidiPitchGesture& gesture) {
    if (ch.sounding.empty()) return;  // nothing is sounding: the final wheel state is re-emitted at the next note
    const double startCents = prep.points[gesture.firstPoint].cents;
    const double endCents = prep.points[gesture.lastPoint].cents;
    const std::int32_t span = std::max<std::int32_t>(gesture.endTick - gesture.startTick, 1);
    for (const SoundingNote& note : ch.sounding) {
      if (note.sustained) continue;
      auto& events = trackEvents[static_cast<std::size_t>(note.track)];
      int& emittedStep = lastBendStep[static_cast<std::size_t>(note.track)];
      int& emittedRaw = lastBendRaw[static_cast<std::size_t>(note.track)];
      // 1. Account for the first point: the wheel state the slide starts from.
      emitBend(events, gesture.startTick, startCents, emittedStep, emittedRaw);
      // 2. The landing point: whole semitones in the A4, the 9.375-cent residual in D8.
      const int endStep =
          std::clamp(static_cast<int>(std::lround(endCents / 100.0)), -127, 127);
      const int endRaw = std::clamp(
          static_cast<int>(std::lround((endCents - static_cast<double>(endStep) * 100.0) / 9.375)),
          -128, 127);
      const int deltaStep = endStep - emittedStep;
      const int segments = static_cast<int>((span + 254) / 255);
      int emittedDelta = 0;
      for (int segment = 0; segment < segments; ++segment) {
        const std::int32_t length = std::min<std::int32_t>(255, span - segment * 255);
        const int targetCumulative = static_cast<int>(
            std::lround(static_cast<double>(deltaStep) * static_cast<double>(segment + 1) /
                        static_cast<double>(segments)));
        const int segmentStep = targetCumulative - emittedDelta;
        Event slide;
        slide.tick = gesture.startTick + segment * 255;
        slide.opcode = 0xA4;
        slide.category = Category::Control;
        slide.mnemonic = "PitchSlide";
        slide.operandBytes = 2;
        slide.raw[0] = static_cast<std::uint8_t>(length);
        slide.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(segmentStep));
        slide.operand = static_cast<int>(length);
        events.push_back(slide);
        emittedDelta = targetCumulative;
      }
      if (segments > 1) ++stats.slidesChained;
      // 3. The residual tuning lands on the last point exactly; per-track state ends at the final pitch.
      if (endRaw != emittedRaw) {
        Event tuning;
        tuning.tick = gesture.endTick;
        tuning.opcode = 0xD8;
        tuning.category = Category::Control;
        tuning.mnemonic = "Tuning";
        tuning.operandBytes = 1;
        tuning.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(endRaw));
        tuning.operand = endRaw;
        events.push_back(tuning);
      }
      emittedStep = endStep;
      emittedRaw = endRaw;
    }
    ++stats.slidesEmitted;
    stats.slideEventsFolded += gesture.eventCount - 1;
  };

  // ---- the walk ---------------------------------------------------------------------------
  for (std::size_t rawIndex = 0; rawIndex < parsed.events.size(); ++rawIndex) {
    const RawEvent& raw = parsed.events[rawIndex];
    // A GM/GS/XG reset returns channel state to the spec defaults: bend centred, RPN cleared, pedal and
    // slur released, bank/program back to "not chosen". Sounding notes are left to their own note-offs; the
    // reset is a state change, not a note-off (docs/153 §153.3).
    while (nextReset < resetTicks.size() && resetTicks[nextReset] <= raw.tick) {
      for (ChannelState& state : channels) {
        state.bendValue = 8192;
        state.bendSemitones = kDefaultBendSemitones;
        state.bendCoarse = 2;
        state.bendFine = 0;
        state.rpnMsb = -1;
        state.rpnLsb = -1;
        state.rpnValue = -1;
        state.nrpnMsb = -1;
        state.nrpnLsb = -1;
        state.nrpnValue = -1;
        state.dataEntryIsNrpn = false;
        state.reverbDepth = -1;
        state.sustain = false;
        state.legatoOn = false;
        state.programKnown = false;
        state.program = defaultPiano;  // GM reset returns the channel to the piano
        state.bankMsb = 0;
        state.bankLsb = 0;
        // A GM reset is addressed to the CHANNEL, so every source-track part on it goes back to the
        // default patch too; a part whose first Program Change comes later starts from there.
        for (auto& entry : state.sourceTracks) {
          entry.second.bankMsb = 0;
          entry.second.bankLsb = 0;
          entry.second.program = defaultPiano;
          entry.second.programKnown = false;
        }
      }
      ++stats.resetEvents;
      ++nextReset;
    }
    ChannelState& ch = channels[static_cast<std::size_t>(raw.ch)];

    switch (raw.kind) {
      case EvKind::Program: {
        if (raw.ch == kDrumChannel) {
          // A channel-10 Program Change is honoured only when it names a drum row; the kit is
          // otherwise chosen per note (docs/143 §6).
          const auto* inst = model.instrumentForGm(ch.bankMsb, raw.a);
          if (inst != nullptr && inst->kind == config::InstrumentKind::Drum) {
            ch.program = inst->program;
            ch.programKnown = true;
          } else {
            ++stats.ignoredDrumPCs;
          }
          break;
        }
        // THE PART'S OWN BANK, not the channel's: a Format-1 part writes its CC 0/32 before this
        // Program Change, and another part on the same channel may have set a different channel bank
        // earlier in the merged walk (the Cloud Smiles flute track writes CC0=1 on channel 1, which must
        // not move the trombone part that shares that channel). `sourceTrackState` is the per-part memory.
        SourceTrackState& part = sourceTrackState(ch, raw.sourceTrack);
        const int program = resolveGmProgram(part.bankMsb, raw.a, raw.sourceTrack, raw.tick);
        part.program = program;
        part.programKnown = true;
        ++stats.pcEvents;
        // NO FAN-OUT HERE, and that is the fix for the user's changed patches (docs/153 §153.11k): the
        // old code wrote this Program Change into every track the channel owned, so a lane holding
        // another part's notes was re-voiced mid-track. A lane now gets its program ONCE, at birth; a
        // change that has notes after it creates a new lane through the allocator below.
        ch.program = program;  // the channel's fallback for a lane born with no Program Change of its own
        ch.programKnown = true;
        break;
      }

      case EvKind::Control: {
        const std::uint8_t cc = raw.a;
        switch (cc) {
          case 0:
            // Bank select belongs to the PART as well as the channel: a Format-1 part writes its own
            // CC 0/32 before its Program Change, and that part's bank (not the last other part's) is
            // what its patch resolves through.
            ch.bankMsb = raw.b;
            sourceTrackState(ch, raw.sourceTrack).bankMsb = raw.b;
            break;
          case 32:
            ch.bankLsb = raw.b;
            sourceTrackState(ch, raw.sourceTrack).bankLsb = raw.b;
            break;
          case 1:
            // CC 1 is not dropped any more: the analysis reports its shape and, when the user chose the
            // driver-native vibrato, the detector below maps it (docs/153 §153.3).
            ch.cc1.push_back(MidiCcPoint{raw.tick, static_cast<int>(raw.b)});
            break;
          case 6:
            ch.dataMsb = raw.b;
            // MIDI data entry targets whichever parameter space (RPN or NRPN) was selected LAST. Without
            // this guard a GM2 NRPN 0109 data entry overwrites the RPN value (audit finding; the analysis
            // pass already has the flag).
            if (ch.dataEntryIsNrpn) break;
            if (ch.rpnValue == 0) {
              ch.bendCoarse = raw.b;
              ch.bendSemitones = std::clamp(
                  static_cast<double>(ch.bendCoarse) + static_cast<double>(ch.bendFine) / 100.0,
                  0.0, 24.0);
              ch.rpnUsed = true;
            } else if (ch.rpnValue == 5) {
              ch.modulationDepthCents =
                  std::clamp(ch.dataMsb * 100 + ch.dataLsb, 0, 1200);  // RPN 5: st then cents
            } else if (ch.rpnValue == 1) {
              const int value14 = (ch.dataMsb << 7) | ch.dataLsb;
              ch.fineTuneCents = std::clamp((value14 - 8192) * 100 / 8192, -100, 100);
              emitChannelTuning(ch, raw.tick);
            } else if (ch.rpnValue == 2) {
              const int value14 = (ch.dataMsb << 7) | ch.dataLsb;
              ch.coarseTuneSemitones = (value14 - 8192) / 128;
              emitChannelTuning(ch, raw.tick);
            }
            break;
          case 38:
            ch.dataLsb = raw.b;
            if (ch.dataEntryIsNrpn) break;
            if (ch.rpnValue == 0) {
              ch.bendFine = raw.b;
              ch.bendSemitones = std::clamp(
                  static_cast<double>(ch.bendCoarse) + static_cast<double>(ch.bendFine) / 100.0,
                  0.0, 24.0);
              ch.rpnUsed = true;
            } else if (ch.rpnValue == 5) {
              ch.modulationDepthCents =
                  std::clamp(ch.dataMsb * 100 + ch.dataLsb, 0, 1200);
            } else if (ch.rpnValue == 1) {
              const int value14 = (ch.dataMsb << 7) | ch.dataLsb;
              ch.fineTuneCents = std::clamp((value14 - 8192) * 100 / 8192, -100, 100);
              emitChannelTuning(ch, raw.tick);
            } else if (ch.rpnValue == 2) {
              const int value14 = (ch.dataMsb << 7) | ch.dataLsb;
              ch.coarseTuneSemitones = (value14 - 8192) / 128;
              emitChannelTuning(ch, raw.tick);
            }
            break;
          case 98:
            ch.nrpnLsb = raw.b;
            ch.nrpnValue = ch.nrpnMsb >= 0 ? (ch.nrpnMsb << 7) | ch.nrpnLsb : -1;
            if (ch.nrpnValue == (0x7F << 7 | 0x7F)) ch.nrpnValue = -1;
            ch.dataEntryIsNrpn = true;
            break;
          case 99:
            ch.nrpnMsb = raw.b;
            ch.nrpnValue = ch.nrpnLsb >= 0 ? (ch.nrpnMsb << 7) | ch.nrpnLsb : -1;
            if (ch.nrpnValue == (0x7F << 7 | 0x7F)) ch.nrpnValue = -1;
            ch.dataEntryIsNrpn = true;
            break;
          case 100:
            ch.rpnLsb = raw.b;
            ch.rpnValue = ch.rpnMsb >= 0 ? (ch.rpnMsb << 7) | ch.rpnLsb : -1;
            if (ch.rpnValue == (0x7F << 7 | 0x7F)) ch.rpnValue = -1;  // the null RPN
            ch.dataEntryIsNrpn = false;
            break;
          case 101:
            ch.rpnMsb = raw.b;
            ch.rpnValue = ch.rpnLsb >= 0 ? (ch.rpnMsb << 7) | ch.rpnLsb : -1;
            if (ch.rpnValue == (0x7F << 7 | 0x7F)) ch.rpnValue = -1;  // the null RPN
            ch.dataEntryIsNrpn = false;
            break;
          case 64: {
            const bool down = raw.b >= 64;
            if (ch.sustain && !down) {
              for (SoundingNote& note : ch.sounding) {
                if (note.sustained) {
                  closeNote(note.track, note.startTick, raw.tick);
                  ++stats.sustained;
                }
              }
              ch.sounding.erase(std::remove_if(ch.sounding.begin(), ch.sounding.end(),
                                               [](const SoundingNote& n) { return n.sustained; }),
                                ch.sounding.end());
            }
            ch.sustain = down;
            // "Pedal events" choice (docs/153 §153.3): keep the model's own 0xFB SustainPedal on every track
            // of the channel. Note lengths stay baked for playback/export because AKAO writers drop 0xFB by
            // design; the report says so. Only offered where the target row keeps the pedal (ffx).
            if (canNativeSustain &&
                options.choices.sustainPedal == MidiEffectChoice::Native) {
              for (const int track : ch.tracks) {
                trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
                    raw.tick, 0xFB, "SustainPedal",
                    {static_cast<std::uint8_t>(down ? 1 : 0)}, down ? 1 : 0));
                ++stats.pedalEvents;
              }
            }
            break;
          }
          case 68: {
            // CC 68 legato footswitch -> 0xCC SlurOn / 0xCD SlurOff where the target has the command.
            ++stats.legatoEvents;
            ch.explicitLegato = true;
            const bool down = raw.b >= 64;
            ch.legatoOn = down;
            if (canNativeLegato && options.choices.legato == MidiEffectChoice::Native) {
              for (const int track : ch.tracks) {
                if (lastLegato[static_cast<std::size_t>(track)] == (down ? 1 : 0)) continue;
                trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
                    raw.tick, down ? 0xCC : 0xCD, down ? "SlurOn" : "SlurOff", {}));
                lastLegato[static_cast<std::size_t>(track)] = down ? 1 : 0;
                ++stats.legatoMapped;
              }
            }
            break;
          }
          case 7:
          case 10:
          case 11:
            ch.ccStream[cc].emplace_back(raw.tick, raw.b);
            ch.receivedLevel[cc] = true;
            ch.levelValue[cc] = raw.b;
            break;
          case 91: {
            if (!keepReverb) {
              ++stats.droppedCC[cc];
              break;
            }
            ch.reverbDepth = raw.b;
            const int depth = raw.b << 7;
            for (const int track : ch.tracks) {
              if (lastReverbDepth[static_cast<std::size_t>(track)] == depth) continue;
              auto& events = trackEvents[static_cast<std::size_t>(track)];
              if (depth > 0 && lastReverbDepth[static_cast<std::size_t>(track)] <= 0) {
                events.push_back(makeControl(raw.tick, 0xC2, "ReverbOn", {}));
              }
              if (depth > 0) {
                events.push_back(makeControl(raw.tick, 0xEA, "ReverbDepth",
                                             {static_cast<std::uint8_t>(depth & 0xFF),
                                              static_cast<std::uint8_t>((depth >> 8) & 0xFF)},
                                             depth));
              }
              lastReverbDepth[static_cast<std::size_t>(track)] = depth;
            }
            break;
          }
          case 121:  // reset all controllers: the MIDI defaults come back
            ch.bendValue = 8192;
            ch.bendSemitones = kDefaultBendSemitones;
            ch.bendCoarse = 2;
            ch.bendFine = 0;
            ch.rpnMsb = -1;
            ch.rpnLsb = -1;
            ch.rpnValue = -1;
            ch.nrpnMsb = -1;
            ch.nrpnLsb = -1;
            ch.nrpnValue = -1;
            ch.dataEntryIsNrpn = false;
            ch.reverbDepth = -1;
            ch.ccStream[7].emplace_back(raw.tick, 100);
            ch.ccStream[11].emplace_back(raw.tick, 127);
            ch.ccStream[10].emplace_back(raw.tick, 64);
            ch.levelValue[7] = 100;
            ch.levelValue[11] = 127;
            ch.levelValue[10] = 64;
            break;
          default:
            ++stats.droppedCC[cc];
            break;
        }
        break;
      }

      case EvKind::ChannelPressure: {
        // "Map aftertouch to expression" (docs/153 §153.3): a channel-pressure value becomes the expression
        // level on every track currently sounding on the channel. Off by default; polyphonic pressure is not
        // mapped (no per-note route).
        if (options.choices.aftertouch == MidiEffectChoice::Native && canMapAftertouch) {
          const int level = std::clamp<int>(static_cast<int>(raw.a), 1, 127);
          for (const SoundingNote& note : ch.sounding) {
            if (note.sustained) continue;
            setLevelAt(note.track, raw.tick, 0xA8, level);
          }
          ++stats.aftertouchMapped;
        } else {
          ++stats.aftertouch;
        }
        break;
      }
      case EvKind::PolyPressure:
        // Aftertouch has no AKAO representation (docs/153 §153.3); it is counted so the report can name it
        // instead of the old parser's silent skip.
        ++stats.aftertouch;
        break;

      case EvKind::Bend: {
        ch.bendValue = static_cast<int>(raw.a) | (static_cast<int>(raw.b) << 7);
        // Native slide mode: a bend event that belongs to a detected gesture contributes ONE length-carrying
        // 0xA4 at the gesture's first event; the rest of the gesture is represented by that ramp (docs/153
        // §153.3). A bend outside any gesture keeps the instant step form.
        if (canNativeSlide) {
          ChannelBendPrep& prep = bendPrep[static_cast<std::size_t>(raw.ch)];
          const auto mapped = prep.gestureOfEvent.find(rawIndex);
          if (mapped != prep.gestureOfEvent.end()) {
            const MidiPitchGesture& gesture = prep.gestures[mapped->second];
            if (rawIndex == prep.eventIndexes[gesture.firstPoint]) {
              emitNativeSlide(ch, prep, gesture);
            }
            break;
          }
        }
        const double cents =
            (static_cast<double>(ch.bendValue) - 8192.0) / 8192.0 * ch.bendSemitones * 100.0;
        if (std::abs(cents) < kBendSkipCents) {
          ++stats.bendsDropped;
          break;
        }
        // A bend is per channel; AKAO pitch state is per track. Every track sounding on the
        // channel carries it; with nothing sounding it is remembered and the next note-on
        // re-emits it before the note.
        for (const SoundingNote& note : ch.sounding) {
          if (note.sustained) continue;
          emitBend(trackEvents[static_cast<std::size_t>(note.track)], raw.tick, cents,
                   lastBendStep[static_cast<std::size_t>(note.track)],
                   lastBendRaw[static_cast<std::size_t>(note.track)]);
          ++stats.bendsCarried;
        }
        break;
      }

      case EvKind::NoteOn: {
        // WHICH PATCH THIS NOTE MEANS, resolved from ITS OWN source track's patch state (docs/153
        // §153.11k). A part's Program Change can no longer voice another part's notes: channel 0's
        // Flute Alt, Trumpet and Harp each keep the patch their own track selected.
        const bool drumChannel = raw.ch == kDrumChannel;
        SourceTrackState& part = sourceTrackState(ch, raw.sourceTrack);
        int program = part.programKnown ? part.program : defaultPiano;
        bool drumMatched = false;
        if (drumChannel) {
          // THE KIT PIECE, resolved by note number (the inverse of export's drumNoteForProgram).
          for (const auto& inst : model.instruments) {
            if (inst.kind != config::InstrumentKind::Drum) continue;
            if (model.drumNoteForProgram(inst.program) != raw.a) continue;
            program = inst.program;
            drumMatched = true;
            break;
          }
          if (drumMatched) ++stats.drumNotes;
          else ++stats.drumMisses;
        }

        // THE RANKED CHOICE, now inside the part's own lane pool and with PROGRAM IMMUTABILITY. A used
        // lane whose program differs is not a candidate at all; that is the law the ranked allocator
        // (midi_track_layout.h) carries too. A free lane of this program beats creating one, the nearest
        // previous pitch wins among those, and a used lane beats an unused one.
        int track = -1;
        long bestCost = std::numeric_limits<long>::max();
        for (const int candidate : part.lanes) {
          const std::size_t index = static_cast<std::size_t>(candidate);
          if (laneProgram[index] == -1) continue;  // between owners after a ceiling steal
          if (!drumChannel && laneProgram[index] >= 0 && laneProgram[index] != program) continue;
          const bool busy = std::any_of(ch.sounding.begin(), ch.sounding.end(),
                                        [candidate](const SoundingNote& n) {
                                          return n.track == candidate;
                                        });
          if (busy) continue;
          long cost = 0;
          if (!drumChannel) cost += std::abs(raw.a - laneLastKey[index]);
          if (laneNotes[index] == 0) cost += 1000;
          if (cost < bestCost) {
            bestCost = cost;
            track = candidate;
          }
        }
        if (track < 0) {
          // Distinguish "no lane free" from "a lane is free but carries another program": the second is
          // the immutability law at work and is reported, the first is a plain polyphony split.
          bool programForced = false;
          for (const int lane : part.lanes) {
            if (laneProgram[static_cast<std::size_t>(lane)] >= 0 &&
                laneProgram[static_cast<std::size_t>(lane)] != program) {
              programForced = true;
            }
          }
          track = newLane(ch, raw.sourceTrack, program, drumChannel, raw.tick);
          if (track >= 0 && programForced) ++stats.programForcedLanes;
        }
        if (track < 0) {
          track = reassignLaneAtCeiling(ch, raw.sourceTrack, program, drumChannel, raw.tick);
        }
        if (track < 0) break;  // nothing sounds to steal: the note cannot be written

        // A track's pitch state resets at key-on: the driver does not carry a wheel position
        // into a note (sony_seq_import.cpp measured exactly that). Reset, then re-emit the
        // wheel's current offset so a note started under a held bend plays bent.
        if (lastBendStep[static_cast<std::size_t>(track)] != 0 ||
            lastBendRaw[static_cast<std::size_t>(track)] != 0) {
          emitBend(trackEvents[static_cast<std::size_t>(track)], raw.tick, 0.0,
                   lastBendStep[static_cast<std::size_t>(track)],
                   lastBendRaw[static_cast<std::size_t>(track)]);
        }
        if (ch.bendValue != 8192) {
          const double heldCents =
              (static_cast<double>(ch.bendValue) - 8192.0) / 8192.0 * ch.bendSemitones * 100.0;
          if (std::abs(heldCents) >= kBendSkipCents) {
            emitBend(trackEvents[static_cast<std::size_t>(track)], raw.tick, heldCents,
                     lastBendStep[static_cast<std::size_t>(track)],
                     lastBendRaw[static_cast<std::size_t>(track)]);
          }
        }

        // A DRUM LANE IS ADDRESSED BY NOTE, NOT BY PROGRAM: one lane carries a KIT, so its kit pieces may
        // change the track's program between note numbers. Melodic lanes keep the one program they were
        // born with (the immutability law above).
        if (drumChannel && drumMatched && lastProgram[static_cast<std::size_t>(track)] != program) {
          trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
              raw.tick, 0xA1, "ProgramChange", {static_cast<std::uint8_t>(program & 0xFF)}, program));
          lastProgram[static_cast<std::size_t>(track)] = program;
        }

        // Velocity (docs/143 §3): the FF10 driver reads it off the note event, the Impulse
        // Tracker writer reads the per-note table, everything else gets it baked into the
        // expression level, the sony_seq law.
        const int vel = std::clamp<int>(raw.b, 1, 127);
        if (target == "it") trackVelocities[static_cast<std::size_t>(track)].push_back(vel);
        if (!nativeVelocity) {
          const int expression = std::clamp(
              static_cast<int>(
                  std::lround(127.0 * std::pow(static_cast<double>(vel) / 127.0, 2.0))),
              1, 127);
          setLevelAt(track, raw.tick, 0xA8, expression);
        }

        Event note;
        note.tick = raw.tick;
        note.category = Category::Note;
        note.mnemonic = "Note";
        note.key = raw.a;
        note.opcode = static_cast<std::uint8_t>((raw.a % 12) * 11);
        // THE SOURCE VELOCITY travels on the model event for the hub and both exports; the Player's own note
        // velocity still comes from the operand (only the FF10 target puts it there), so this is not a second bake.
        note.velocity = vel;
        if (target == "ffx") {
          note.operand = vel;  // the FF10 note byte, Cue::b's source
          note.operandBytes = 1;
        }
        trackEvents[static_cast<std::size_t>(track)].push_back(note);
        ch.sounding.push_back(SoundingNote{track, raw.a, raw.tick, false});
        // The lane's own last pitch/first-use record (the ranked choice reads it on the next note) and the
        // part's last note tick (the patch report uses it to say a late Program Change re-voiced nothing).
        laneLastKey[static_cast<std::size_t>(track)] = raw.a;
        laneNotes[static_cast<std::size_t>(track)] += 1;
        part.lastNoteTick = std::max(part.lastNoteTick, raw.tick);
        if (raw.ch < 16) ++stats.channelNotes[raw.ch];
        ++stats.notes;
        break;
      }

      case EvKind::NoteOff: {
        SoundingNote* match = nullptr;
        for (int pass = 0; pass < 2 && match == nullptr; ++pass) {
          for (SoundingNote& n : ch.sounding) {
            if (n.key != raw.a || (pass == 0 && n.sustained)) continue;
            if (match == nullptr || n.startTick < match->startTick) match = &n;
          }
        }
        if (match == nullptr) break;
        if (ch.sustain) {
          match->sustained = true;  // the pedal holds it; closed when the pedal lifts
          break;
        }
        const int offTrack = match->track;
        const std::int32_t offStart = match->startTick;
        closeNote(offTrack, offStart, raw.tick);
        // THE SINGLE-ELEMENT OVERLOAD, and this is the defect the user heard (docs/153 §153.11i): passing
        // `find_if(...)` as the range START with `end()` as the range END erases the matched note AND every
        // sounding note that follows it in the list — e.g. a first note's note-off silently deletes the
        // second and third notes of a chord, whose own note-offs then find no match and leave their model
        // events at duration 0. Measured on `test.mid`: 53 of 209 notes at duration 0, 59 shortened.
        const auto finished =
            std::find_if(ch.sounding.begin(), ch.sounding.end(),
                         [offTrack, offStart](const SoundingNote& n) {
                           return n.track == offTrack && n.startTick == offStart;
                         });
        if (finished != ch.sounding.end()) ch.sounding.erase(finished);
        break;
      }
    }
  }

  // ---- flush notes the file never closed ----------------------------------------------------
  // MOVED UP from the old post-marker position: the one-voice lane merge and the slur pass below need
  // every note's span final, so a note the file never released is given its 24-tick fallback length first.
  for (ChannelState& ch : channels) {
    for (SoundingNote& note : ch.sounding) {
      closeNote(note.track, note.startTick, note.startTick + 24);
      ++stats.flushed;
    }
  }

  // One collector for both slur passes (pre-merge classification and post-fold emission): every model
  // note with the source MIDI track it came from, plus the lane and event index it lives in. Drum lanes
  // and channels that carry their own CC 68 legato are left to their own laws.
  auto collectSlurNotes = [&](std::vector<SlurNote>& notes, std::vector<int>& lanes,
                              std::vector<std::size_t>& eventIndexes) {
    for (int t = 0; t < totalTracks; ++t) {
      const std::size_t ti = static_cast<std::size_t>(t);
      if (!trackUsed[ti]) continue;
      if (laneProgram[ti] == -2) continue;  // drum lane
      const int sourceTrack = laneSourceTrack[ti];
      if (sourceTrack < 0) continue;
      const int channelOfLane = trackChannel[ti];
      if (channelOfLane >= 0 &&
          channels[static_cast<std::size_t>(channelOfLane)].explicitLegato) {
        continue;
      }
      std::vector<Event>& events = trackEvents[ti];
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].category != Category::Note) continue;
        SlurNote note;
        note.sourceTrack = sourceTrack;
        note.tick = events[i].tick;
        note.duration = std::max<std::int32_t>(events[i].duration, 1);
        note.key = events[i].key;
        notes.push_back(note);
        lanes.push_back(t);
        eventIndexes.push_back(i);
      }
    }
  };

  // ---- merge each ONE-VOICE part onto a single lane, and trim its legato overlaps ------------
  //
  // WHY (docs/153 §153.11k): the user wants the strings/brass/winds slurred, but a slur retunes ONE
  // sounding voice and those parts are written with small LEGATO OVERLAPS (measured on the Cloud Smiles
  // file: every string/brass/wind part overlaps itself somewhere, up to 23 model ticks). The ordinary
  // polyphony split therefore puts consecutive notes on different lanes and no lane can carry a run. For a
  // part the planner certifies as ONE voice (midi_slur.h's law: no chord, no held voice under a moving
  // line) this pass merges the part's lanes into the lane that carries most of its notes and trims each
  // note to its successor's onset - exactly what a slur's retune does to the previous note. Piano, harps
  // and other polyphonic parts are REFUSED by the planner, so they are never merged and never slurred.
  //
  // Timing: BEFORE the level/vibrato passes (they fan out to the surviving lanes only) and BEFORE the
  // repeat folder (the folded bars are then the merged notation).
  if (canNativeLegato && options.choices.autoSlur == MidiAutoSlur::Auto) {
    std::vector<SlurNote> notes;
    std::vector<int> noteLanes;
    std::vector<std::size_t> noteEvents;
    collectSlurNotes(notes, noteLanes, noteEvents);
    if (!notes.empty()) {
      SlurOptions slurOptions;
      slurOptions.maxGapTicks = 1;
      const SlurPlan classification = planSlurs(notes, slurOptions);
      std::set<int> oneVoiceParts;
      for (const SlurRun& run : classification.runs) oneVoiceParts.insert(run.sourceTrack);
      int mergedLanes = 0;
      int mergedParts = 0;
      int trimmedLegato = 0;
      for (const int sourceTrack : oneVoiceParts) {
        std::vector<int> lanes;
        for (int t = 0; t < totalTracks; ++t) {
          const std::size_t ti = static_cast<std::size_t>(t);
          if (!trackUsed[ti] || laneProgram[ti] == -2 || laneSourceTrack[ti] != sourceTrack) continue;
          lanes.push_back(t);
        }
        if (lanes.size() < 2) continue;
        const int program = laneProgram[static_cast<std::size_t>(lanes.front())];
        bool sameProgram = true;
        for (const int lane : lanes) {
          if (laneProgram[static_cast<std::size_t>(lane)] != program) sameProgram = false;
        }
        if (!sameProgram) continue;  // a patch change is a different part; the slur run splits there
        int primary = lanes.front();
        std::size_t primaryNotes = 0;
        for (const int lane : lanes) {
          std::size_t count = 0;
          for (const Event& event : trackEvents[static_cast<std::size_t>(lane)]) {
            if (event.category == Category::Note) ++count;
          }
          if (count > primaryNotes) {
            primaryNotes = count;
            primary = lane;
          }
        }
        const int channelIndex = trackChannel[static_cast<std::size_t>(primary)];
        for (const int lane : lanes) {
          if (lane == primary) continue;
          std::vector<Event>& targetEvents = trackEvents[static_cast<std::size_t>(primary)];
          std::vector<Event>& sourceEvents = trackEvents[static_cast<std::size_t>(lane)];
          targetEvents.insert(targetEvents.end(), std::make_move_iterator(sourceEvents.begin()),
                              std::make_move_iterator(sourceEvents.end()));
          sourceEvents.clear();
          trackUsed[static_cast<std::size_t>(lane)] = false;
          ++mergedLanes;
        }
        if (channelIndex >= 0) {
          ChannelState& ch = channels[static_cast<std::size_t>(channelIndex)];
          const auto isMerged = [&lanes, primary](int lane) {
            return lane != primary && std::find(lanes.begin(), lanes.end(), lane) != lanes.end();
          };
          ch.tracks.erase(std::remove_if(ch.tracks.begin(), ch.tracks.end(), isMerged),
                          ch.tracks.end());
          for (auto& entry : ch.sourceTracks) {
            std::vector<int>& pool = entry.second.lanes;
            pool.erase(std::remove_if(pool.begin(), pool.end(), isMerged), pool.end());
          }
        }
        // A merged lane inherits EVERY merged lane's birth Program Change. They all carry the same operand
        // (the merge refuses a part whose patch changed), but TWO identical Program Changes on one track
        // still read like the old double-ProgramChange defect the user reported (tracks 21-24, flip at tick
        // 16512). Keep the first, drop the duplicates: the surviving lane has exactly one PC.
        {
          std::set<int> seenPrograms;
          std::vector<Event> keptEvents;
          keptEvents.reserve(trackEvents[static_cast<std::size_t>(primary)].size());
          for (Event& event : trackEvents[static_cast<std::size_t>(primary)]) {
            if (event.category == Category::Control && event.opcode == 0xA1) {
              if (!seenPrograms.insert(event.operand).second) continue;
            }
            keptEvents.push_back(std::move(event));
          }
          trackEvents[static_cast<std::size_t>(primary)] = std::move(keptEvents);
        }
        // Trim every non-final note of the part to its successor's onset: the legato overlap becomes the
        // retune boundary the slur actually produces, and the part becomes one sounding voice.
        std::vector<Event*> ordered;
        for (Event& event : trackEvents[static_cast<std::size_t>(primary)]) {
          if (event.category == Category::Note) ordered.push_back(&event);
        }
        std::stable_sort(ordered.begin(), ordered.end(), [](const Event* a, const Event* b) {
          if (a->tick != b->tick) return a->tick < b->tick;
          return a->key < b->key;
        });
        for (std::size_t i = 0; i + 1 < ordered.size(); ++i) {
          Event& current = *ordered[i];
          const std::int32_t nextTick = ordered[i + 1]->tick;
          if (nextTick <= current.tick) continue;
          const std::int32_t span = std::max<std::int32_t>(current.duration, 1);
          if (current.tick + span > nextTick) {
            current.duration = nextTick - current.tick;
            current.deltaTime = current.duration;
            ++trimmedLegato;
          }
        }
        ++mergedParts;
      }
      if (mergedParts > 0) {
        std::ostringstream line;
        line << "slur: " << mergedParts << " one-voice part(s) merged onto one lane each (" << mergedLanes
             << " lane(s) freed), " << trimmedLegato
             << " legato overlap(s) trimmed to the next onset so the slur is a retune, not a chord";
        out.report.push_back(line.str());
      }
    }
  }

  // ---- the level streams (after the walk, so the detector sees whole channels) -------------
  for (const int cc : {7, 11, 10}) {
    for (ChannelState& ch : channels) {
      const auto it = ch.ccStream.find(cc);
      if (it == ch.ccStream.end() || ch.tracks.empty()) continue;
      // CC 11's comparison baseline must be per STREAM, not the expression the final note's velocity left
      // behind at the end of the walk; otherwise a tick-0 CC 11 equal to that leftover value was skipped
      // (audit finding). The other level streams have no such second writer.
      if (cc == 11) {
        for (const int track : ch.tracks) lastExpression[static_cast<std::size_t>(track)] = -1;
      }
      std::vector<LevelChange> changes;
      LevelStats levelStats;
      // docs/153 §153.3: the level law is a user choice. Ramp detector = the docs/143 §4 run law; the
      // one-to-one law writes every controller change as its own set command (the FF10/IT-side rule).
      //
      // CC 7 NEVER fades: the AKAO model has no VolumeFade opcode (0xA3 is a static set and the player
      // multiplies Volume * Expression), so a "fade" would be written as 0xA9 ExpressionFade while 0xA3
      // Volume stayed at the ramp START value — permanently muting the track when the ramp started at 0
      // (audit finding). Volume ramps are therefore written as stepped 0xA3 sets; a target with a real
      // volume ramp can gain a dedicated law later, but no target is muted by an approximation now.
      const bool allowFades =
          !oneToOne && options.choices.levels.law == MidiLevelChoice::Law::RampDetector && cc != 7;
      // The modal's ramp thresholds are the run law's own parameters; wiring them here is what makes the
      // "ramp detector" choice editable instead of a hidden constant.
      LevelLaw law;
      law.gapTicks = options.choices.levels.rampGapTicks;
      law.maxStep = options.choices.levels.rampMaxStep;
      law.minEvents = options.choices.levels.rampMinEvents;
      buildLevels(it->second, allowFades, law, changes, levelStats);
      if (cc == 7 && options.choices.levels.law == MidiLevelChoice::Law::RampDetector &&
          it->second.size() >= static_cast<std::size_t>(kRampMinEvents)) {
        ++stats.volumeStepsOnly;
      }
      stats.collapsed += levelStats.collapses;
      stats.ramps += levelStats.ramps;
      stats.sets += levelStats.sets;
      stats.fades += levelStats.fades;

      const std::uint8_t setOp = cc == 10 ? 0xAA : (cc == 11 ? 0xA8 : 0xA3);
      const std::uint8_t fadeOp = cc == 10 ? 0xAB : 0xA9;
      const char* setMnemonic = cc == 10 ? "Pan" : (cc == 11 ? "Expression" : "Volume");
      const char* fadeMnemonic = cc == 10 ? "PanFade" : "ExpressionFade";
      for (const LevelChange& change : changes) {
        bool allSkipped = true;
        for (const int track : ch.tracks) {
          int& last = setOp == 0xA3   ? lastVolume[static_cast<std::size_t>(track)]
                      : setOp == 0xA8 ? lastExpression[static_cast<std::size_t>(track)]
                                      : lastPan[static_cast<std::size_t>(track)];
          if (change.value != last) {
            allSkipped = false;
            if (change.fade) {
              trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
                  change.tick, fadeOp, fadeMnemonic,
                  {static_cast<std::uint8_t>(change.length),
                   static_cast<std::uint8_t>(change.value & 0x7F)},
                  change.value));
            } else {
              trackEvents[static_cast<std::size_t>(track)].push_back(
                  makeControl(change.tick, setOp, setMnemonic,
                              {static_cast<std::uint8_t>(change.value)}, change.value));
            }
          }
          last = change.value;
        }
        if (allSkipped) ++stats.redundant;
      }
    }
  }

  // ---- CC 1 modulation -> the target's own vibrato (docs/153 §153.3/§153.4) ------------------
  //
  // The user's case: "a lot of MIDI files will do gradual vibrato, but the music turns on delay and vibrato
  // later … set the delay to 0 so that the depth can be set by the midi controller". The detector (shared
  // with the analysis pass) gives the delay/constant/rate/depth; the capability table's law gives the target
  // operands; this loop writes them. When the choice is off, nothing is written and the report says so.
  {
    const config::TargetEffectCapabilities* caps = config::targetEffectCapabilities(target);
    const bool canNativeVibrato =
        caps != nullptr &&
        config::supportsNative(*caps, config::MidiEffectFamily::Vibrato);
    double secondsPerTick = 60.0 / (120.0 * 48.0);
    if (!parsed.tempos.empty()) {
      const double bpm = 60000000.0 / static_cast<double>(parsed.tempos.front().usPerBeat);
      if (bpm > 1.0) secondsPerTick = 60.0 / (bpm * 48.0);
    }
    int detectedChannels = 0;
    int mappedChannels = 0;
    int armedLfos = 0;
    int depthEvents = 0;
    int droppedForTarget = 0;
    for (int chIndex = 0; chIndex < 16; ++chIndex) {
      ChannelState& ch = channels[static_cast<std::size_t>(chIndex)];
      if (ch.cc1.empty() || ch.tracks.empty()) continue;
      std::vector<MidiNoteSpan> channelSpans;
      for (const int track : ch.tracks) {
        for (const Event& event : trackEvents[static_cast<std::size_t>(track)]) {
          if (event.category == Category::Note) {
            channelSpans.push_back(
                MidiNoteSpan{event.tick, event.tick + std::max<std::int32_t>(event.duration, 1)});
          }
        }
      }
      if (channelSpans.empty()) continue;
      const MidiVibratoDetection detection =
          detectMidiVibrato(ch.cc1, channelSpans, secondsPerTick, ch.modulationDepthCents);
      if (!detection.detected) continue;
      ++detectedChannels;
      if (options.choices.vibrato.how != MidiEffectChoice::Native) continue;
      if (!canNativeVibrato) {
        ++droppedForTarget;
        continue;
      }
      // The Sequence being built is the CANONICAL AKAO model; its 0xB5 operand must use a cents-per-unit law
      // the model can answer. A target row that says "no honest cents law" (ff4 V1, ff5 V3: 0.0) must not
      // turn a real depth into operand 0 — the SNES writers translate canonical operands themselves. Fall
      // back to the model's own PlayStation law (docs/43 §4) for emission (audit finding).
      config::LfoLaw emissionLaw = caps->vibrato;
      if (emissionLaw.centsPerDepthUnit <= 0.0) emissionLaw = config::LfoLaw{};
      // Delay: detected, forced zero, or the user's own value (clamped to the target's operand).
      int delayTicks = detection.constant ? 0 : detection.delayTicks;
      switch (options.choices.vibrato.delayMode) {
        case MidiVibratoChoice::DelayMode::Detected: break;
        case MidiVibratoChoice::DelayMode::Zero: delayTicks = 0; break;
        case MidiVibratoChoice::DelayMode::Custom:
          delayTicks = options.choices.vibrato.customDelay;
          break;
      }
      delayTicks = targetVibratoDelayTicks(delayTicks, caps->vibratoDelayMaxTicks);
      // Rate: only an actual oscillation has one; a depth-automation stream keeps the driver default (code
      // 1) and the report says "default" rather than inventing a tempo-dependent rate.
      int rateCode = 1;
      bool rateDerived = false;
      if (options.choices.vibrato.rateSource == MidiVibratoChoice::RateSource::Detected &&
          detection.rateHz > 0.0) {
        const int derived = targetVibratoRateCode(detection.rateHz, caps->vibrato, 6);
        if (derived > 0) {
          rateCode = derived;
          rateDerived = true;
        }
      }
      const int initialDepth =
          targetVibratoDepthOperand(detection.depthCents, emissionLaw);
      for (const int track : ch.tracks) {
        std::int32_t firstNoteTick = -1;
        std::vector<MidiNoteSpan> trackSpans;
        for (const Event& event : trackEvents[static_cast<std::size_t>(track)]) {
          if (event.category != Category::Note) continue;
          if (firstNoteTick < 0) firstNoteTick = event.tick;
          trackSpans.push_back(
              MidiNoteSpan{event.tick, event.tick + std::max<std::int32_t>(event.duration, 1)});
        }
        if (firstNoteTick < 0) continue;
        trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
            firstNoteTick, 0xB4, "Vibrato",
            {static_cast<std::uint8_t>(delayTicks & 0xFF), static_cast<std::uint8_t>(rateCode & 0xFF),
             6},
            delayTicks));
        ++armedLfos;
        if (!options.choices.vibrato.depthFollowsController) {
          trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
              firstNoteTick, 0xB5, "VibratoDepth",
              {static_cast<std::uint8_t>(initialDepth & 0xFF)}, initialDepth));
          ++depthEvents;
          continue;
        }
        // Depth follows CC 1 (the user's "let the controller set the depth"): the value IN FORCE at every
        // note onset (which covers a CC 1 set before the first note and a reset between notes) plus every
        // change while the track sounds, deduplicated on the operand (audit finding: the old loop dropped
        // pre-note values and between-note resets).
        int lastDepth = -1;
        auto depthForValue = [&](int cc1Value) {
          return targetVibratoDepthOperand(
              modulationCcToCents(cc1Value, ch.modulationDepthCents), emissionLaw);
        };
        auto activeValueAt = [&ch](std::int32_t tick) {
          int value = 0;
          for (const MidiCcPoint& point : ch.cc1) {
            if (point.tick > tick) break;
            value = point.value;
          }
          return value;
        };
        for (const MidiNoteSpan& span : trackSpans) {
          const int onsetDepth = depthForValue(activeValueAt(span.startTick));
          if (onsetDepth != lastDepth) {
            trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
                span.startTick, 0xB5, "VibratoDepth",
                {static_cast<std::uint8_t>(onsetDepth & 0xFF)}, onsetDepth));
            lastDepth = onsetDepth;
            ++depthEvents;
          }
          for (const MidiCcPoint& point : ch.cc1) {
            if (point.tick <= span.startTick) continue;
            if (point.tick >= span.endTick) break;
            const int depth = depthForValue(point.value);
            if (depth == lastDepth) continue;
            trackEvents[static_cast<std::size_t>(track)].push_back(makeControl(
                point.tick, 0xB5, "VibratoDepth", {static_cast<std::uint8_t>(depth & 0xFF)}, depth));
            lastDepth = depth;
            ++depthEvents;
          }
        }
      }
      ++mappedChannels;
      std::ostringstream line;
      line << "channel " << chIndex << ": CC 1 mapped to the target's vibrato (delay " << delayTicks
           << " tick(s), rate code " << rateCode << (rateDerived ? "" : " default") << ", depth "
           << (options.choices.vibrato.depthFollowsController ? "from the controller" : "fixed")
           << "); requested depth " << static_cast<int>(std::lround(detection.depthCents)) << " cents";
      out.report.push_back(line.str());
    }
    if (mappedChannels > 0) {
      out.applied.push_back("vibrato: driver vibrato on " + std::to_string(mappedChannels) +
                            " channel(s), " + std::to_string(armedLfos) + " arm(s), " +
                            std::to_string(depthEvents) + " depth event(s)");
    } else if (droppedForTarget > 0) {
      out.applied.push_back(
          "vibrato: generated but the target has no vibrato command (dropped, not approximated)");
    } else if (detectedChannels > 0) {
      out.applied.push_back("vibrato: modulation detected and left unmapped (choice: off)");
    }
  }


  // ---- tempo and time signature --------------------------------------------------------------
  // Collected first and attached to the first track that actually survives compaction: writing them into
  // trackEvents[0] unconditionally created a note-less Track 0 when Channel 0 was silent (audit finding).
  // The time signature is the model's `0xFD TimeSignature` event ({ticks per beat, beats per measure}, the
  // operand order the decoder and the encoder's initial-state cluster already use): H2's hub `meter_map` is
  // only honest if the import writes it (docs/156 §156.1/§156.6 item 1).
  std::vector<Event> tempoEvents;
  {
    std::uint16_t lastPeriod = 0;
    for (const TempoChange& tempo : parsed.tempos) {
      const double bpm = 60000000.0 / static_cast<double>(tempo.usPerBeat);
      const std::uint16_t period = bpmToAkaoPeriod(bpm, kPpqn);
      if (period == lastPeriod) continue;
      Event ev;
      ev.tick = tempo.tick;
      ev.opcode = 0xE8;
      ev.category = Category::Tempo;
      ev.mnemonic = "Tempo";
      ev.raw = {static_cast<std::uint8_t>(period & 0xFF),
                static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
      tempoEvents.push_back(ev);
      lastPeriod = period;
    }
    int lastTicksPerBeat = -1;
    int lastBeatsPerMeasure = -1;
    for (const detail::MeterChange& meter : parsed.meters) {
      const int denominator = std::max(1, meter.denominator);
      const int ticksPerBeat = std::max(1, (kPpqn * 4) / denominator);
      const int beatsPerMeasure = std::max(1, std::min(meter.numerator, 255));
      if (ticksPerBeat == lastTicksPerBeat && beatsPerMeasure == lastBeatsPerMeasure) continue;
      Event ev;
      ev.tick = meter.tick;
      ev.opcode = 0xFD;
      ev.category = Category::Meter;
      ev.mnemonic = "TimeSignature";
      ev.operandBytes = 2;
      ev.raw = {static_cast<std::uint8_t>(std::min(ticksPerBeat, 255)),
                static_cast<std::uint8_t>(beatsPerMeasure), 0};
      ev.operand = static_cast<std::int32_t>(ev.raw[0]) |
                   (static_cast<std::int32_t>(ev.raw[1]) << 8);
      tempoEvents.push_back(ev);
      lastTicksPerBeat = ticksPerBeat;
      lastBeatsPerMeasure = beatsPerMeasure;
    }
  }

  // ---- markers, cues, text and lyrics (docs/153 §153.3) --------------------------------------
  // The model carries these as editor markers; no target writer emits them, which is why they are a
  // choice rather than an always-on translation. Ticks are already in the model's 48-PPQN domain.
  int markersKept = 0;
  if (options.choices.importMarkers) {
    for (const detail::MidiMetaText& text : parsed.texts) {
      if (text.type != 0x01 && text.type != 0x05 && text.type != 0x06 && text.type != 0x07) continue;
      if (markersKept >= 256) break;
      if (text.text.empty()) continue;
      codec::akao::SequenceMarker marker;
      marker.tick = text.tick;
      marker.name = text.text;
      // The source meta type is recorded in the description so a reader can tell a cue from a lyric.
      marker.description = text.type == 0x06 ? "marker"
                           : text.type == 0x07 ? "cue"
                           : text.type == 0x05 ? "lyric"
                                               : "text";
      seq.markers.push_back(std::move(marker));
      ++markersKept;
    }
  }

  // ---- structure: the file's song loop, or repeated-bar folding (docs/153 §153.6) ------------
  //
  // The user's third example: a driver that can repeat a channel should be allowed to carry the repeats
  // instead of the notation being written out. The file's own loop markers win when present (a whole-song
  // 0xC8..0xCA pair on every track with music inside it, plus editor markers); otherwise repeated BAR blocks
  // fold to a counted 0xC8..0xC9 pair per track. Both are gated by the target's capability row, and every
  // fold is reported with its bar count and pass count.
  if (options.choices.repeats.how == MidiEffectChoice::Native) {
    const bool canSongLoop = supportsFamily(config::MidiEffectFamily::SongLoop);
    const bool canCountedLoop = supportsFamily(config::MidiEffectFamily::CountedLoop);
    auto makeLoopEvent = [](std::int32_t tick, std::uint8_t opcode, const char* mnemonic) {
      Event event;
      event.tick = tick;
      event.opcode = opcode;
      event.category = Category::Loop;
      event.mnemonic = mnemonic;
      return event;
    };
    const auto songLoop = detail::findSongLoop(parsed);
    bool wroteSongLoop = false;
    if (songLoop && options.choices.repeats.preferFileMarkers) {
      if (!canSongLoop) {
        out.report.push_back(
            "loop markers: the file declares a song loop at ticks " +
            std::to_string(songLoop->startTick) + ".." + std::to_string(songLoop->endTick) +
            ", but this target bakes/expands song loops; the music is written out");
        out.applied.push_back("loops: file loop markers not written (target has no song-loop command)");
      } else {
        for (int t = 0; t < totalTracks; ++t) {
          bool inside = false;
          for (const Event& event : trackEvents[static_cast<std::size_t>(t)]) {
            if (event.tick >= songLoop->startTick && event.tick < songLoop->endTick) inside = true;
          }
          if (!inside) continue;
          trackEvents[static_cast<std::size_t>(t)].push_back(
              makeLoopEvent(songLoop->startTick, 0xC8, "LoopStart"));
          trackEvents[static_cast<std::size_t>(t)].push_back(
              makeLoopEvent(songLoop->endTick, 0xCA, "LoopAgain"));
        }
        codec::akao::SequenceMarker startMarker;
        startMarker.tick = songLoop->startTick;
        startMarker.name = "Loop Start";
        startMarker.description = songLoop->kind;
        seq.markers.push_back(std::move(startMarker));
        codec::akao::SequenceMarker endMarker;
        endMarker.tick = songLoop->endTick;
        endMarker.name = "Loop End";
        endMarker.description = songLoop->kind;
        seq.markers.push_back(std::move(endMarker));
        ++stats.songLoops;
        wroteSongLoop = true;
        out.report.push_back("song loop: from the file's " + songLoop->kind + " at ticks " +
                             std::to_string(songLoop->startTick) + ".." +
                             std::to_string(songLoop->endTick) +
                             " written as 0xC8/0xCA on every track with music inside");
        out.applied.push_back("loops: the file's song loop was imported");
      }
    }
    if (!wroteSongLoop) {
      if (!canCountedLoop) {
        out.applied.push_back(
            "repeats: target expands counted loops; repeated bars stay written out");
      } else {
        std::vector<MidiMeterPoint> meterPoints;
        for (const detail::MeterChange& meter : parsed.meters) {
          meterPoints.push_back(MidiMeterPoint{meter.tick, meter.numerator, meter.denominator});
        }
        if (meterPoints.empty()) meterPoints.push_back(MidiMeterPoint{0, 4, 4});
        MidiRepeatOptions repeatOptions;
        repeatOptions.minPasses = options.choices.repeats.minPasses;
        repeatOptions.minBars = options.choices.repeats.minBars;
        repeatOptions.exactOnly = options.choices.repeats.exactOnly;
        for (int t = 0; t < totalTracks; ++t) {
          if (trackEvents[static_cast<std::size_t>(t)].empty()) continue;
          codec::akao::Sequence temp;
          temp.ppqn = kPpqn;
          codec::akao::Track tempTrack;
          tempTrack.events = trackEvents[static_cast<std::size_t>(t)];
          for (const Event& event : tempTrack.events) {
            tempTrack.endTick = std::max(
                tempTrack.endTick, event.category == Category::Note
                                       ? event.tick + event.duration
                                       : event.tick);
          }
          temp.tracks.push_back(std::move(tempTrack));
          const MidiRepeatReport repeatReport =
              foldRepeatedBars(temp, meterPoints, repeatOptions);
          if (repeatReport.folds > 0) {
            trackEvents[static_cast<std::size_t>(t)] = std::move(temp.tracks[0].events);
            stats.repeatFolds += repeatReport.folds;
            stats.repeatBarsFolded += repeatReport.barsFolded;
            stats.repeatEventsRemoved += repeatReport.eventsRemoved;
            for (const std::string& line : repeatReport.lines) out.report.push_back(line);
          }
        }
        if (stats.repeatFolds > 0) {
          out.report.push_back("repeats: " + std::to_string(stats.repeatFolds) +
                               " repeated block(s) folded into counted 0xC8/0xC9 loops (" +
                               std::to_string(stats.repeatEventsRemoved) + " duplicated event(s) removed)");
          out.applied.push_back("repeats: repeated bars folded into counted loops");
        } else {
          out.applied.push_back("repeats: no repeated bar blocks detected; notation kept as written");
        }
      }
    }
  }

  // ---- auto-slur: infer the driver's slur for the parts that are ONE legato voice -------------------
  //
  // THE USER'S REQUEST (docs/153 §153.11k, verbatim): "The strings / brass / winds should all be using
  // Slur, but the piano has chords and slurring wouldn't work for it ... and then the harp has overlapping
  // notes but should not be slurred as well". A MIDI file carries no slur state, so the planner
  // (midi_slur.h) infers it from the notes: a source track that is ONE sounding voice (chords and held
  // voices under a moving line refuse the whole track) becomes maximal runs of touching/overlapping
  // notes. Each run is framed by 0xCC at its first note's tick and 0xCD at its last note's end - the pair
  // the player's own slur path expects (player.cpp:1328-1358: the flag must be armed at every retuned
  // note's onset; :1483-1498: the retune and the release). The planner refuses piano/harp by structure and
  // says why in the report.
  if (canNativeLegato && options.choices.autoSlur == MidiAutoSlur::Auto) {
    std::vector<SlurNote> slurNotes;
    std::vector<int> slurNoteLane;
    std::vector<std::size_t> slurNoteEvent;
    // The lanes were already merged by the one-voice pass above, so a run's notes now normally share one
    // lane; the split path below remains for a part whose patch changed mid-phrase.
    collectSlurNotes(slurNotes, slurNoteLane, slurNoteEvent);
    if (!slurNotes.empty()) {
      SlurOptions slurOptions;
      // ONE MODEL TICK of tolerance, and the gap is then CLOSED: the Cloud Smiles parts were written at
      // 72 TPQ and rescaled to the model's 48, which leaves their legato notes one tick apart instead of
      // touching. Measured on the file: maxGapTicks = 0 yields 176 short runs over 586 of the 891 usable
      // notes, while 1 + closing the touched gap yields 73 long runs over 786 notes. One tick at 48 PPQN
      // is below the driver's own two-tick articulation cut, so this is legato, not a rest.
      slurOptions.maxGapTicks = 1;
      const SlurPlan plan = planSlurs(slurNotes, slurOptions);
      std::vector<bool> laneSlurred(kMaxModelTracks, false);
      int runsWritten = 0;
      int notesSlurred = 0;
      int gapCloses = 0;
      int splitFragments = 0;
      int lanesUsed = 0;
      for (const SlurRun& run : plan.runs) {
        // A run can cross lanes only when the part changed program mid-phrase; split it there and leave a
        // one-note fragment alone (a slur needs something to retune from).
        std::size_t begin = 0;
        while (begin < run.noteIndexes.size()) {
          const int lane = slurNoteLane[static_cast<std::size_t>(run.noteIndexes[begin])];
          std::size_t end = begin + 1;
          while (end < run.noteIndexes.size() &&
                 slurNoteLane[static_cast<std::size_t>(run.noteIndexes[end])] == lane) {
            ++end;
          }
          if (end - begin >= 2) {
            // Close the one-tick legato gaps inside the sub-run: the player only retunes when the previous
            // note is still sounding at the next onset (`prevNoteEnd >= tick`, player.cpp:1353).
            for (std::size_t i = begin; i + 1 < end; ++i) {
              const int a = run.noteIndexes[i];
              const int b = run.noteIndexes[i + 1];
              Event& event = trackEvents[static_cast<std::size_t>(lane)][slurNoteEvent[a]];
              const std::int32_t spanEnd =
                  event.tick + std::max<std::int32_t>(event.duration, 1);
              const std::int32_t nextTick = slurNotes[static_cast<std::size_t>(b)].tick;
              if (spanEnd < nextTick && nextTick - spanEnd <= slurOptions.maxGapTicks) {
                event.duration = nextTick - event.tick;
                event.deltaTime = event.duration;
                ++gapCloses;
              }
            }
            const int firstNote = run.noteIndexes[begin];
            const int lastNote = run.noteIndexes[end - 1];
            const std::int32_t onTick = slurNotes[static_cast<std::size_t>(firstNote)].tick;
            const std::int32_t offTick =
                slurNotes[static_cast<std::size_t>(lastNote)].tick +
                std::max<std::int32_t>(slurNotes[static_cast<std::size_t>(lastNote)].duration, 1);
            std::vector<Event>& events = trackEvents[static_cast<std::size_t>(lane)];
            events.push_back(makeControl(onTick, 0xCC, "SlurOn", {}));
            events.push_back(makeControl(offTick, 0xCD, "SlurOff", {}));
            ++runsWritten;
            notesSlurred += static_cast<int>(end - begin);
            if (!laneSlurred[static_cast<std::size_t>(lane)]) {
              laneSlurred[static_cast<std::size_t>(lane)] = true;
              ++lanesUsed;
            }
          } else {
            ++splitFragments;
          }
          begin = end;
        }
      }
      // The planner reports per source track; add the part name the file gave that track.
      for (std::string line : plan.lines) {
        const std::string marker = "source track ";
        const std::size_t at = line.find(marker);
        if (at != std::string::npos) {
          std::size_t digitsEnd = at + marker.size();
          while (digitsEnd < line.size() &&
                 std::isdigit(static_cast<unsigned char>(line[digitsEnd])) != 0) {
            ++digitsEnd;
          }
          const int sourceTrack = std::atoi(line.c_str() + static_cast<std::ptrdiff_t>(at + marker.size()));
          if (sourceTrack >= 0 && static_cast<std::size_t>(sourceTrack) < parsed.trackNames.size() &&
              !parsed.trackNames[static_cast<std::size_t>(sourceTrack)].empty()) {
            line.insert(digitsEnd, " \"" + parsed.trackNames[static_cast<std::size_t>(sourceTrack)] + "\"");
          }
        }
        out.report.push_back(std::move(line));
      }
      {
        std::ostringstream line;
        line << "slur: wrote " << runsWritten << " run(s), " << notesSlurred << " note(s) slurred on "
             << lanesUsed << " lane(s)";
        if (gapCloses > 0) {
          line << "; closed " << gapCloses
               << " one-tick legato gap(s) so the armed slur is a real retune, not just a cut suppression";
        }
        if (splitFragments > 0) {
          line << "; " << splitFragments
               << " run fragment(s) left unslurred (the part changed lane mid-run)";
        }
        out.report.push_back(line.str());
      }
      out.applied.push_back("slur: inferred " + std::to_string(runsWritten) + " run(s) on " +
                            std::to_string(lanesUsed) +
                            " part(s) that are one legato voice; chordal/overlapping parts refused "
                            "(each named in the report)");
    }
  } else if (canNativeLegato && options.choices.autoSlur == MidiAutoSlur::Off) {
    out.applied.push_back("slur: auto-inference off (only the file's own CC 68 legato maps)");
  } else if (!canNativeLegato) {
    out.applied.push_back(
        "slur: this target has no slur command, so no slur was inferred from the notes");
  }

  // ---- per-track finalization ---------------------------------------------------------------
  // Compact away empty tracks first, so the velocity table and the report never reference
  // indices that do not exist.
  std::vector<std::size_t> remap(static_cast<std::size_t>(totalTracks), SIZE_MAX);
  std::size_t kept = 0;
  for (int t = 0; t < totalTracks; ++t) {
    if (trackEvents[static_cast<std::size_t>(t)].empty()) continue;
    remap[static_cast<std::size_t>(t)] = kept++;
  }
  // The tempo map goes on the first track that survived: a silent Channel 0 must not force a note-less
  // Track 0 into the sequence. When nothing survives at all but the file has tempo, Track 0 carries it.
  if (!tempoEvents.empty()) {
    int targetTrack = -1;
    for (int t = 0; t < totalTracks; ++t) {
      if (remap[static_cast<std::size_t>(t)] != SIZE_MAX) {
        targetTrack = t;
        break;
      }
    }
    if (targetTrack < 0) {
      targetTrack = 0;
      remap[0] = 0;
      kept = 1;
    }
    for (Event& event : tempoEvents) {
      trackEvents[static_cast<std::size_t>(targetTrack)].push_back(std::move(event));
    }
  }
  seq.tracks.assign(kept, Track{});
  std::int32_t maxEnd = 0;
  std::size_t totalNotes = 0;
  for (int t = 0; t < totalTracks; ++t) {
    const std::size_t oldT = static_cast<std::size_t>(t);
    if (remap[oldT] == SIZE_MAX) continue;
    Track& track = seq.tracks[remap[oldT]];

    bool hasNotes = false;
    bool hasPc = false;
    for (const Event& e : trackEvents[oldT]) {
      if (e.category == Category::Note) hasNotes = true;
      if (e.category == Category::Control && e.opcode == 0xA1) hasPc = true;
    }
    if (hasNotes && !hasPc && trackChannel[oldT] >= 0) {
      const int program = channels[static_cast<std::size_t>(trackChannel[oldT])].program;
      trackEvents[oldT].push_back(makeControl(
          0, 0xA1, "ProgramChange", {static_cast<std::uint8_t>(program & 0xFF)}, program));
    }
    // The merged default keeps the old reverb stamp on note tracks that CC 91 never reached. A track whose
    // channel explicitly set CC 91 = 0 (reverb OFF) carries lastReverbDepth == 0 and must NOT get the default
    // stamp back (audit finding) — only -1 ("never set") takes the stamp.
    if (keepReverb && hasNotes && lastReverbDepth[oldT] < 0) {
      trackEvents[oldT].push_back(makeControl(0, 0xC2, "ReverbOn", {}));
      trackEvents[oldT].push_back(makeControl(0, 0xEA, "ReverbDepth", {0x00, 0x28, 0}, 10240));
      lastReverbDepth[oldT] = 10240;
    }

    std::stable_sort(trackEvents[oldT].begin(), trackEvents[oldT].end(),
                     [](const Event& a, const Event& b) {
                       if (a.tick != b.tick) return a.tick < b.tick;
                       return eventRank(a) < eventRank(b);
                     });
    for (std::size_t i = 0; i < trackEvents[oldT].size(); ++i) {
      trackEvents[oldT][i].offset = static_cast<std::uint32_t>(i);
    }

    if (target == "it") {
      const std::vector<int>& velocities = trackVelocities[oldT];
      std::size_t velocityIndex = 0;
      for (const Event& e : trackEvents[oldT]) {
        if (e.category != Category::Note) continue;
        if (velocityIndex >= velocities.size()) break;
        out.velocities.set(static_cast<std::uint8_t>(remap[oldT]), e.offset,
                           std::clamp(velocities[velocityIndex++], edit::NoteVelocities::kMin,
                                      edit::NoteVelocities::kMax));
      }
    }

    track.events = std::move(trackEvents[oldT]);
    std::int32_t tEnd = 0;
    for (const Event& e : track.events) {
      if (e.category == Category::Note) {
        tEnd = std::max(tEnd, e.tick + e.duration);
        ++totalNotes;
      } else {
        tEnd = std::max(tEnd, e.tick);
      }
    }
    track.endTick = tEnd;
    track.reachedEnd = true;
    maxEnd = std::max(maxEnd, tEnd);
  }
  seq.noteCount = static_cast<std::uint32_t>(totalNotes);
  // Sequence::length is the AKAO BYTE size (0x10 + body), or 0 for an image-less sequence; the tick duration
  // lives in the tracks' endTick. Storing the tick count here made exportSong skip layoutImageLessSequence and
  // fail its measure with "size field (0) implies a length of 16, but the sequence records ..." (audit
  // finding). The export path lays an image-less sequence out itself.
  seq.length = 0;
  if (!parsed.songName.empty()) out.songName = parsed.songName;
  for (const ChannelState& ch : channels) {
    if (ch.rpnUsed) ++stats.rpnChannels;
  }

  // ---- the report ----------------------------------------------------------------------------
  {
    int activeChannels = 0;
    for (const ChannelState& ch : channels) {
      if (!ch.tracks.empty()) ++activeChannels;
    }
    std::ostringstream line;
    line << "format " << parsed.format << ", " << parsed.division << " ticks per quarter, "
         << activeChannels << " channel(s), " << kept << " track(s) after import";
    out.report.push_back(line.str());
  }
  {
    std::ostringstream line;
    line << "notes: " << stats.notes << " (drum channel: " << stats.drumNotes << ")";
    if (stats.stolen > 0) line << ", " << stats.stolen << " voice-steal(s) at the track ceiling";
    out.report.push_back(line.str());
  }
  if (target == "ffx") {
    out.report.push_back("velocity: on each note event (the FF10 note byte), target ffx");
  } else if (target == "it") {
    out.report.push_back("velocity: in the per-note velocity table, target it");
  } else {
    out.report.push_back("velocity: baked into Expression at note onset, 127*(v/127)^2 "
                         "(merged default; aim the import at ffx or it to keep it per note)");
  }
  {
    std::ostringstream line;
    line << "levels: " << stats.sets << " set(s), " << stats.ramps << " ramp(s) (" << stats.fades
         << " fade segment(s)), " << stats.collapsed << " repeat(s) collapsed, "
         << stats.redundant << " redundant change(s) skipped";
    if (stats.volumeStepsOnly > 0) {
      line << "; volume ramps on " << stats.volumeStepsOnly
           << " channel(s) written as stepped level sets (no volume-fade command on the target)";
    }
    out.report.push_back(line.str());
  }
  {
    std::ostringstream line;
    line << "pitch bend: " << stats.bendsCarried
         << " gesture(s) carried (A4 step + D8 residual), " << stats.bendsDropped << " below "
         << static_cast<int>(kBendSkipCents) << " cents";
    if (stats.rpnChannels > 0) {
      line << ", sensitivity from RPN 0 on " << stats.rpnChannels << " channel(s)";
    }
    out.report.push_back(line.str());
  }
  if (stats.sustained > 0 || stats.flushed > 0) {
    std::ostringstream line;
    line << "holds: " << stats.sustained << " note(s) held by the sustain pedal, "
         << stats.flushed << " never closed by the file";
    out.report.push_back(line.str());
  }
  if (stats.drumMisses > 0 || stats.ignoredDrumPCs > 0) {
    std::ostringstream line;
    line << "drum channel: " << stats.drumMisses
         << " note(s) matched no drum-kind instrument (played melodic), " << stats.ignoredDrumPCs
         << " program change(s) ignored";
    out.report.push_back(line.str());
  }
  {
    int dropped = 0;
    for (int cc = 0; cc < 128; ++cc) dropped += stats.droppedCC[cc];
    if (dropped > 0) {
      std::ostringstream line;
      line << "controllers with no AKAO correspondence, dropped and counted:";
      for (int cc = 0; cc < 128; ++cc) {
        if (stats.droppedCC[cc] > 0) line << " CC " << cc << " x" << stats.droppedCC[cc];
      }
      out.report.push_back(line.str());
    }
  }
  if (stats.aftertouch > 0) {
    std::ostringstream line;
    line << "aftertouch: " << stats.aftertouch
         << " channel/poly pressure event(s) carried by the file and dropped (no AKAO representation)";
    out.report.push_back(line.str());
  }
  // ---- the lane report -----------------------------------------------------------------------
  // The user's question is "which part got which track", so the report says the parts keep their own
  // lane pools and how many lanes a Program Change forced. A zero count is still printed: it is the
  // evidence that a change did not re-voice anything.
  {
    int parts = 0;
    int lanes = 0;
    for (const ChannelState& ch : channels) {
      for (const auto& entry : ch.sourceTracks) {
        if (entry.second.lanes.empty()) continue;
        ++parts;
        lanes += static_cast<int>(entry.second.lanes.size());
      }
    }
    std::ostringstream line;
    line << "track layout: " << parts << " source part(s) keep their own lane pool (" << lanes
         << " lane(s)); a used lane never changes program, so a Program Change with notes after it "
            "creates a new lane (" << stats.programForcedLanes << " forced)";
    out.report.push_back(line.str());
  }
  {
    // PER-CHANGE PATCH REPORT (docs/153 §153.11k, docs/160). "patches: 22 of 22 resolved" named nothing, so
    // the user's "patches don't match their configured driver patches" could not be audited. One line per
    // source track says WHICH part, WHICH GM bank/patch, WHICH catalogue program and WHICH instrument, and
    // says when a late change re-voiced nothing (the Cloud Smiles trumpet track's bank-1 change sits after
    // its last note).
    //
    // THE REPORT IS CATALOGUE-AGNOSTIC (docs/160). The importer is handed a RESOLVED model and cannot tell
    // the output driver's own catalogue from a SoundFont or the standard GM numbering, so the caller names
    // the catalogue in force through `options.choices.patches.catalogLabel`; the header and the applied
    // line quote that name. With no name the report says so instead of claiming the FF7 definitions were
    // consulted, which is what the bare-launch defect looked like: an empty model, the raw GM number
    // written as the program, and a report that still said "resolved".
    std::map<int, std::vector<const PatchResolution*>> byTrack;
    for (const PatchResolution& record : patchResolutions) byTrack[record.sourceTrack].push_back(&record);
    const std::string& catalogLabel = options.choices.patches.catalogLabel;
    out.applied.push_back(catalogLabel.empty() ? "patches: catalogue not named"
                                               : "patches: catalogue = " + catalogLabel);
    std::ostringstream head;
    head << "patches: " << stats.patchTotal << " program change(s) on " << byTrack.size()
         << " source track(s), " << stats.patchMatches << " resolved through ";
    if (catalogLabel.empty()) {
      head << "the instrument definitions' GM settings (catalogue not named)";
    } else {
      head << catalogLabel;
    }
    out.report.push_back(head.str());
    // THE UNRESOLVED SUMMARY. A count of resolved changes alone hides WHY the others did not match: the
    // bare-launch importer resolved none of them and wrote the file's GM numbers unchanged. Naming the
    // count and pointing at the per-change lines makes that visible without reading every line.
    if (stats.patchMatches < stats.patchTotal) {
      out.report.push_back(
          "patches: " + std::to_string(stats.patchTotal - stats.patchMatches) +
          " program change(s) found no instrument for their GM patch; the GM number was written as the "
          "program (each is named below)");
    }

    for (const auto& entry : byTrack) {
      const int sourceTrack = entry.first;
      std::int32_t lastNoteTick = -1;
      for (const ChannelState& ch : channels) {
        const auto found = ch.sourceTracks.find(sourceTrack);
        if (found != ch.sourceTracks.end()) lastNoteTick = std::max(lastNoteTick, found->second.lastNoteTick);
      }
      std::ostringstream line;
      line << "patch: source track " << sourceTrack;
      if (sourceTrack >= 0 && static_cast<std::size_t>(sourceTrack) < parsed.trackNames.size() &&
          !parsed.trackNames[static_cast<std::size_t>(sourceTrack)].empty()) {
        line << " \"" << parsed.trackNames[static_cast<std::size_t>(sourceTrack)] << "\"";
      }
      line << ':';
      bool first = true;
      std::string previousKey;
      for (const PatchResolution* record : entry.second) {
        // A DAW often writes the same change twice; one line per distinct change is enough.
        const std::string key = std::to_string(record->gmBank) + "/" + std::to_string(record->gmPatch);
        if (!first && key == previousKey) continue;
        previousKey = key;
        line << (first ? " " : "; ");
        first = false;
        line << "GM " << record->gmPatch << " bank " << record->gmBank << " -> ";
        if (record->resolved) {
          line << "program " << record->program << " \"" << model.labelForProgram(record->program)
               << "\"";
        } else {
          line << "no instrument declares this GM patch (the GM number is used as the program)";
        }
        if (record->exactClaimants > 1) {
          line << " [AMBIGUOUS: " << record->exactClaimants << " instruments claim this exact bank+patch]";
        }
        if (lastNoteTick >= 0 && record->tick > lastNoteTick) {
          line << " (after the part's last note at tick " << lastNoteTick << ": re-voiced nothing)";
        }
      }
      out.report.push_back(line.str());
    }

    // N-WAY AMBIGUITY, ONCE PER PATCH: GM 48 has six FF7 claimants in the FF7 instrument definitions
    // (banks 0..5), so a file that selects bank 0 silently gets the first one. The report names all of
    // them so the user can see exactly which choice the resolution made instead of guessing.
    std::set<std::pair<int, int>> reported;
    for (const PatchResolution& record : patchResolutions) {
      if (record.patchClaimants <= 1) continue;
      if (!reported.insert(std::make_pair(record.gmBank, record.gmPatch)).second) continue;
      ++stats.patchAmbiguousPatches;
      // OUR OWN API NAMES EVERY CLAIMANT (`InstrumentModel::describeGmResolution`, docs/153 §153.11k):
      // the GM pair, the FF7 program the lookup actually chose, and every instrument that claims the
      // patch with its bank. The FF7 catalogue's six GM 48 strings are why this line exists.
      out.report.push_back("patch ambiguity: " + model.describeGmResolution(record.gmBank, record.gmPatch));
    }
    if (stats.patchAmbiguousPatches > 0) {
      // CATALOGUE-NEUTRAL since docs/160: the model may be the FF7 catalogue (six GM-48 strings, the
      // measured case) or an imported SoundFont whose presets repeat a GM patch across banks.
      out.applied.push_back("patches: " + std::to_string(stats.patchAmbiguousPatches) +
                            " GM patch number(s) are claimed by several instruments in the catalogue; "
                            "each is named in the report");
    }
  }
  // ---- what the target can actually hold ------------------------------------------------------
  // THE FF7 PLAYER OWNS 24 TRACKS. This import is deliberately part-per-lane (the user asked each
  // single-patch source track to keep its own lane), so a 20-part song with polyphonic piano/harp parts can
  // exceed the target's ceiling; the extra lanes then do not sound on play until the export/consolidate
  // step merges them. The old importer was over the budget too (35 lanes) and said nothing. This line is
  // the honest count, not a new merge: merging across parts here would undo the per-part lanes.
  {
    const config::TargetVoiceBudget budget = config::targetVoiceBudget(target);
    if (budget.maxTracks > 0 && static_cast<int>(seq.tracks.size()) > budget.maxTracks) {
      std::ostringstream line;
      line << "track layout: " << seq.tracks.size() << " lane(s) exceed the " << target << " target's "
           << budget.maxTracks << "-track format ceiling; " << (static_cast<int>(seq.tracks.size()) - budget.maxTracks)
           << " lane(s) will not sound on play until the export/consolidate step merges them";
      out.report.push_back(line.str());
      out.applied.push_back("layout: " + std::to_string(seq.tracks.size()) +
                            " lane(s) imported, target " + std::to_string(budget.maxTracks) +
                            " tracks; consolidation is an export-time decision");
    }
  }
  {
    // THE DRUM ROUTING SENTENCE. Channel 10 is the only drum channel; when a file has no note there the
    // report says so, and names the channel that carries the most notes instead - the Cloud Smiles file's
    // 695-note part is on MIDI channel 16 (GM channel numbering) and is melodic, so it is NOT a kit.
    if (stats.drumNotes == 0) {
      std::ostringstream line;
      line << "drum routing: no note is on MIDI channel 10, so nothing is routed as drums";
      int busiestChannel = -1;
      int busiestNotes = 0;
      for (int channelIndex = 0; channelIndex < 16; ++channelIndex) {
        if (stats.channelNotes[channelIndex] > busiestNotes) {
          busiestNotes = stats.channelNotes[channelIndex];
          busiestChannel = channelIndex;
        }
      }
      if (busiestChannel >= 0) {
        line << " (MIDI channel " << (busiestChannel + 1) << " carries " << busiestNotes
             << " melodic note(s))";
      }
      out.report.push_back(line.str());
    }
  }
  // WHAT IS STILL NOT CONVERTED, named rather than silently absent (AGENTS §1: every loss gets a report line).
  // The meter events ARE written now (0xFD above); GM2 NRPN envelope/LFO values have no converter path yet, so
  // they stay in the report.
  if (!parsed.meters.empty()) {
    out.report.push_back("meter: " + std::to_string(parsed.meters.size()) +
                         " time-signature change(s) written as 0xFD TimeSignature events "
                         "(ticks/beat, beats/measure)");
  }
  {
    int nrpnSelectors = 0;
    for (const RawEvent& event : parsed.events) {
      if (event.kind == EvKind::Control && (event.a == 98 || event.a == 99)) ++nrpnSelectors;
    }
    if (nrpnSelectors > 0) {
      out.report.push_back("NRPN: " + std::to_string(nrpnSelectors) +
                           " selector event(s); the analysis reports the GM2 vibrato/envelope values but "
                           "the import writes no NRPN-derived envelope or LFO yet");
    }
  }
  if (stats.slidesEmitted > 0 || stats.slidesChained > 0) {
    std::ostringstream line;
    line << "pitch slide: " << stats.slidesEmitted
         << " gesture(s) written as one length-carrying 0xA4, " << stats.slideEventsFolded
         << " bend event(s) folded, " << stats.bendsCarried << " instant bend step(s)";
    if (stats.slidesChained > 0) {
      line << "; " << stats.slidesChained << " gesture(s) longer than the 255-tick length chained into segments";
    }
    out.report.push_back(line.str());
  }

  // ---- what the chosen policies actually did (docs/153 §153.2) ------------------------------
  // The modal shows these next to the report so a user can tell "the import did what I chose" from "the
  // file had nothing to apply". One line per family that is wired so far; unwired families are absent
  // rather than claiming an effect that did not happen.
  out.applied.push_back(std::string("levels: ") +
                        (options.choices.levels.law == MidiLevelChoice::Law::RampDetector
                             ? "ramp detector (gestures become fades)"
                             : "every controller change as its own value"));
  if (nativeVelocity) {
    out.applied.push_back("velocity: kept per note (the target's own velocity law)");
  } else {
    out.applied.push_back("velocity: baked into Expression at each note onset");
  }
  out.applied.push_back(std::string("reverb: ") +
                        (options.choices.reverb == MidiEffectChoice::Off
                             ? "off (no C2/EA pair; CC 91 dropped)"
                             : "from the file / target default depth"));
  out.applied.push_back("markers: " + std::to_string(markersKept) + " kept");
  if (canNativeSlide) {
    out.applied.push_back("pitch: " + std::to_string(stats.slidesEmitted) +
                          " slide gesture(s) as one 0xA4 each, " +
                          std::to_string(stats.bendsCarried) + " instant bend step(s)");
  } else if (options.choices.pitch.how == MidiEffectChoice::Native) {
    out.applied.push_back(
        "pitch: driver slide requested but this target has no pitch-slide command; instant bend steps "
        "written instead");
  } else {
    out.applied.push_back("pitch: instant bend steps (one 0xA4 + 0xD8 per gesture)");
  }
  if (stats.tuningEvents > 0) {
    out.report.push_back("tuning: " + std::to_string(stats.tuningEvents) +
                         " RPN 1/2 change(s) written as 0xC0 transpose + 0xD8 residual");
    out.applied.push_back("tuning: channel tuning from RPN 1/2 applied to every track of the channel");
  }
  if (stats.resetEvents > 0) {
    out.report.push_back("reset SysEx: " + std::to_string(stats.resetEvents) +
                         " GM/GS/XG reset(s) honoured (bend, RPN, pedal, slur and bank state returned to "
                         "defaults)");
  }
  if (stats.pedalEvents > 0) {
    out.report.push_back("sustain: " + std::to_string(stats.pedalEvents) +
                         " 0xFB pedal event(s) written; note lengths stay baked because the AKAO writers "
                         "drop 0xFB by design");
    out.applied.push_back("sustain: pedal events written for the target; baked note lengths kept as well");
  } else if (options.choices.sustainPedal == MidiEffectChoice::Native && !canNativeSustain) {
    out.applied.push_back(
        "sustain: pedal events requested but this target bakes pedal-held lengths only");
  }
  if (stats.aftertouchMapped > 0) {
    out.report.push_back("aftertouch: " + std::to_string(stats.aftertouchMapped) +
                         " channel-pressure event(s) mapped to expression");
    out.applied.push_back("aftertouch: channel pressure mapped to expression");
  }
  if (stats.legatoMapped > 0) {
    out.report.push_back("legato: " + std::to_string(stats.legatoMapped) +
                         " CC 68 event(s) mapped to 0xCC/0xCD slur commands");
    out.applied.push_back("legato: CC 68 mapped to slur on/off");
  } else if (stats.legatoEvents > 0 &&
             options.choices.legato == MidiEffectChoice::Native && !canNativeLegato) {
    out.applied.push_back("legato: slur requested but this target bakes it into note lengths");
  }

  return true;
}

}  // namespace akseq::midi
