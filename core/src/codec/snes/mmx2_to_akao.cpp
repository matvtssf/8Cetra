// Akao Sequencer -- Mega Man X2 (Capcom SNES "V3") -> AKAO-shaped playback bridge.
//
// The landed model carries the driver's OWN bytes (SourceDriver::CapcomSnes); this bridge
// converts them onto the AKAO SNES vocabulary the S-DSP engine already plays (0xA1 program,
// 0xA3 volume, 0xAA pan, 0xC2/0xC1 echo on/off, 0xC8/0xC9 loop, 0xE8 tempo), the same route
// ninspc/suzuki/lufia take. Receipts: docs/237 §237.7/§237.10.

#include "akseq/codec/snes/mmx2_to_akao.h"

#include "akseq/codec/snes/akao_snes_v1.h"          // kBpmPerPeriod
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6SplitNoteLength / ff6Ff7NoteOpcode

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// THE MMX2 VOLUME CURVE -> the AKAO SNES 0xA3 operand. The driver's 17-point curve is
// byte-verbatim at `$0C6C` (docs/237 §237.6); its output is the DSP VxVOL register value
// 0..255, which is exactly what the AKAO SNES volume operand writes — the FF5/FF6 driver's
// own volume command has the same register semantics, so the curve is applied here and the
// engine's register path is untouched. DEFINED once at namespace scope (mmx2VolumeScalarFor)
// because the hub projection reads the same function.

[[nodiscard]] constexpr std::uint8_t tieOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(0x84 + lengthIndex);
}

[[nodiscard]] constexpr std::uint8_t restOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(13 * 11 + lengthIndex);
}

// THE NOTE SPAN SPLITTER, the lufia bridge's own helper shape (ff6SplitNoteLength): one
// AKAO event per piece of the length table, ties carry the tail, rests carry gaps. No
// octave event is emitted — notes carry absolute keys.
void pushSplitSpan(Track& dst, std::int32_t& tick, int ticks, std::uint8_t baseNote,
                   bool isRest, bool isTie, std::uint32_t sourceBinding) {
  if (ticks <= 0) return;
  int rem = ticks;
  bool first = true;
  while (rem > 0) {
    const Ff6LengthSplit split = ff6SplitNoteLength(rem);
    if (split.parts <= 0) break;
    for (int p = 0; p < split.parts; ++p) {
      const int dur = split.ticks[p];
      const int lenIdx = split.index[p];
      Event ev;
      ev.tick = tick;
      ev.duration = dur;
      ev.deltaTime = dur;
      if (isRest) {
        ev.opcode = restOpcode(lenIdx);
        ev.category = Category::Rest;
        ev.mnemonic = "rest";
      } else if (isTie || !first) {
        ev.opcode = tieOpcode(lenIdx);
        ev.category = Category::Tie;
        ev.mnemonic = "tie";
      } else {
        ev.opcode = ff6Ff7NoteOpcode(static_cast<std::uint8_t>(baseNote % 12), lenIdx);
        ev.key = baseNote;
        ev.category = Category::Note;
        ev.mnemonic = "note";
        ev.target = sourceBinding;
        ev.velocity = 127;
      }
      dst.events.push_back(std::move(ev));
      tick += dur;
      rem -= dur;
      first = false;
    }
  }
}

void pushControl(Track& dst, std::int32_t tick, std::uint8_t opcode, std::uint8_t value,
                 const char* mnemonic) {
  Event c;
  c.tick = tick;
  c.opcode = opcode;
  c.operandBytes = 1;
  c.raw = {value, 0, 0};
  c.operand = value;
  c.category = Category::Control;
  c.mnemonic = mnemonic;
  dst.events.push_back(std::move(c));
}

void emitTempo(Track& dst, std::int32_t tick, std::uint16_t period) {
  if (period == 0) return;
  Event ev;
  ev.tick = tick;
  ev.opcode = 0xE8;
  ev.operandBytes = 2;
  ev.raw = {static_cast<std::uint8_t>(period & 0xFF),
            static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
  ev.operand = period;
  ev.category = Category::Tempo;
  ev.mnemonic = "tempo";
  dst.events.push_back(std::move(ev));
}

}  // namespace

int mmx2VolumeScalarFor(std::uint8_t sourceVolume) noexcept {
  static constexpr int kVolTable[17] = {0x00, 0x0C, 0x19, 0x26, 0x33, 0x40, 0x4C, 0x59,
                                        0x66, 0x73, 0x80, 0x8C, 0x99, 0xB3, 0xCC, 0xE6, 0xFF};
  if (sourceVolume >= 0x80) return kVolTable[16];
  const int index = sourceVolume >> 3;
  const int frac = ((sourceVolume & 0x07) << 5) | 0x1F;
  return kVolTable[index] + ((kVolTable[index + 1] - kVolTable[index]) * frac >> 8);
}

std::uint16_t mmx2TempoPeriodFor(std::uint16_t tempoField) noexcept {
  const double bpm = mmx2BpmFor(tempoField);
  if (bpm <= 0.0) return 0;
  const long raw = std::lround(bpm / kBpmPerPeriod);
  return static_cast<std::uint16_t>(std::clamp<long>(raw, 1, 65535));
}

Mmx2TargetSong mmx2ToAkao(const akao::Sequence& landed, const Mmx2TargetOptions& options) {
  Mmx2TargetSong out;
  if (landed.driver != akao::SourceDriver::CapcomSnes) {
    out.tally.push_back("refused: sequence driver is not SourceDriver::CapcomSnes");
    return out;
  }

  out.sequence.driver = akao::SourceDriver::Akao;
  out.sequence.ppqn = landed.ppqn;
  out.sequence.offset = landed.offset;
  out.sequence.trackBits = landed.trackBits;
  out.sequence.snesEcho = landed.snesEcho;
  out.sequence.tracks.resize(landed.tracks.size());

  const bool hasLoop = (options.loopStartTick >= 0 && options.loopEndTick > options.loopStartTick);
  std::size_t notesEmitted = 0;
  std::size_t tiesEmitted = 0;
  std::size_t restsEmitted = 0;
  int skippedPrograms = 0;

  for (std::size_t tr = 0; tr < landed.tracks.size(); ++tr) {
    const Track& src = landed.tracks[tr];
    Track& dst = out.sequence.tracks[tr];
    dst.offset = src.offset;
    if (src.events.empty()) continue;

    // THIS TRACK'S OWN LOOP WINDOW. The Capcom V3 driver keeps one PC per voice, so each
    // track's `$16` back-edge is its own loop point (docs/237; measured: Panzer's track 3
    // closes at 4608 while the others close at 3840). The per-track ticks are what the
    // decoder recorded; the older callers that pass only the song-level pair still work
    // for the tracks that carry a Capcom LoopPoint event.
    std::int32_t trackLoopStart = -1;
    std::int32_t trackLoopEnd = -1;
    if (tr < options.trackLoopStartTicks.size() && tr < options.trackLoopEndTicks.size()) {
      trackLoopStart = options.trackLoopStartTicks[tr];
      trackLoopEnd = options.trackLoopEndTicks[tr];
    } else if (hasLoop) {
      const bool carriesLoopPoint =
          std::any_of(src.events.begin(), src.events.end(), [](const Event& e) {
            return e.category == Category::Loop && e.mnemonic != nullptr &&
                   std::string(e.mnemonic) == "LoopPoint";
          });
      if (carriesLoopPoint) {
        trackLoopStart = options.loopStartTick;
        trackLoopEnd = options.loopEndTick;
      }
    }
    const bool trackLoops = trackLoopStart >= 0 && trackLoopEnd > trackLoopStart;

    std::int32_t tick = 0;
    bool loopStartEmitted = false;
    bool loopEndEmitted = false;
    int prevKey = -1;
    bool prevSlurred = false;
    bool prevTiedOut = false;

    if (tr == 0 && options.headTempoPeriod > 0) {
      emitTempo(dst, 0, options.headTempoPeriod);
    }

    for (std::size_t sourceIndex = 0; sourceIndex < src.events.size(); ++sourceIndex) {
      const Event& ev = src.events[sourceIndex];
      const std::uint32_t sourceBinding = static_cast<std::uint32_t>(sourceIndex) + 1;

      if (trackLoops && !loopStartEmitted && ev.tick >= trackLoopStart) {
        Event ls;
        ls.tick = tick;
        ls.opcode = 0xC8;
        ls.category = Category::Loop;
        ls.mnemonic = "LoopStart";
        dst.events.push_back(std::move(ls));
        loopStartEmitted = true;
      }
      if (trackLoops && !loopEndEmitted && ev.tick >= trackLoopEnd) {
        Event le;
        le.tick = tick;
        le.opcode = 0xC9;
        le.operandBytes = 1;
        // ONE PASS IN THE EXPANDED TIMELINE. 0xC9 operand 0 is AKAO's "256 passes", NOT
        // "forever" — this bridge used to write 0 and the Player unrolled every MMX2 loop
        // body 256 times (Zero's Rebirth showed ~394k ticks against a 2,208-tick song).
        // The loop REGION repeats it; the model carries one pass.
        le.raw = {1, 0, 0};
        le.operand = 1;
        le.category = Category::Loop;
        le.mnemonic = "LoopUntil";
        dst.events.push_back(std::move(le));
        loopEndEmitted = true;
      }

      switch (ev.category) {
        case Category::Note: {
          // THE GATE LAW (docs/237 §237.4): gate = len * durationRate >> 8; slurred notes
          // take the full length; rate 0 = full length (the engine's "already released"
          // reading of the corpus). A slurred note on the SAME key as the previous slurred
          // note is a TIE (VGMTrans's CapcomSnesTrack law).
          const int len = ev.duration;
          const std::uint8_t rate = ev.raw[0];
          const bool slurred = ev.raw[1] != 0;
          const int gate = slurred || rate == 0 ? len : (len * rate) >> 8;
          const int key = ev.key;
          if (key < 0) break;
          const std::uint8_t noteByte = static_cast<std::uint8_t>(key);
          if (gate <= 0) {
            pushSplitSpan(dst, tick, len, noteByte, true, false, 0);
            ++restsEmitted;
            prevTiedOut = false;
            prevKey = -1;
          } else if (prevTiedOut && prevSlurred && prevKey == key) {
            pushSplitSpan(dst, tick, len, noteByte, false, true, 0);
            ++tiesEmitted;
            prevTiedOut = true;
          } else {
            const int activeDur = std::clamp(gate, 0, len);
            pushSplitSpan(dst, tick, activeDur, noteByte, false, false, sourceBinding);
            ++notesEmitted;
            if (activeDur < len) {
              pushSplitSpan(dst, tick, len - activeDur, noteByte, true, false, 0);
              ++restsEmitted;
              prevTiedOut = false;
              prevKey = -1;
            } else {
              prevTiedOut = true;
              prevKey = key;
            }
          }
          prevSlurred = slurred;
          break;
        }
        case Category::Rest: {
          pushSplitSpan(dst, tick, ev.duration, 0, true, false, 0);
          ++restsEmitted;
          prevTiedOut = false;
          prevKey = -1;
          break;
        }
        case Category::Tempo: {
          if (ev.opcode == 0x05 && ev.operandBytes >= 2) {
            emitTempo(dst, tick,
                      mmx2TempoPeriodFor(static_cast<std::uint16_t>(ev.operand)));
          }
          break;
        }
        case Category::Control: {
          switch (ev.opcode) {
            case 0x07:  // volume through the driver's own curve
              pushControl(dst, tick, 0xA3,
                          static_cast<std::uint8_t>(
                              std::clamp(mmx2VolumeScalarFor(ev.raw[0]), 0, 255)),
                          "vol");
              break;
            case 0x08: {  // program change -> the bank row
              const int prog = ev.raw[0];
              const int row = (prog >= 0 &&
                               prog < static_cast<int>(options.programMap.size()))
                                  ? options.programMap[static_cast<std::size_t>(prog)]
                                  : -1;
              if (row < 0) {
                ++skippedPrograms;
                break;
              }
              pushControl(dst, tick, 0xA1, static_cast<std::uint8_t>(row), "program");
              break;
            }
            case 0x18: {  // pan: SIGNED byte -> 0..127, centre 0 -> 64 (docs/237 §237.7)
              // THE OPERAND IS SIGNED (VGMTrans: `readByte() + 0x80; // signed -> unsigned`).
              // Treating the uint8 as unsigned put every negative operand above 0x80 and clamped
              // it to 127: every track the game panned left of centre exported HARD RIGHT in the
              // IT module ("everything seems to be playing panned in the right speaker").
              const int sourcePan = static_cast<int>(static_cast<std::int8_t>(ev.raw[0]));
              pushControl(dst, tick, 0xAA,
                          static_cast<std::uint8_t>(
                              std::clamp((sourcePan + 128) >> 1, 0, 127)),
                          "pan");
              break;
            }
            case 0x19:  // master volume: rare; not projected
              out.tally.push_back("master volume ($19) not projected: no AKAO mapping");
              break;
            case 0x1C:  // echo on/off
              pushControl(dst, tick, (ev.raw[0] & 1) ? 0xC2 : 0xC1, 0,
                          (ev.raw[0] & 1) ? "EchoOn" : "EchoOff");
              break;
            case 0x1D:  // release rate: the GAIN override; not projected
              out.tally.push_back("release rate ($1D) not projected: GAIN override");
              break;
            case 0x1A:  // LFO depths/rate: unit law unmeasured (docs/237 §237.9)
              out.tally.push_back("LFO ($1A) not projected: modulation unit law unmeasured");
              break;
            default:
              // $00-$04/$09/$0A/$0B/$0C are baked into keys or consumed at decode; $0D
              // portamento and $1B echo presets are named refusals at the decode. Anything
              // else falls through silently only because the decode never produces it.
              break;
          }
          break;
        }
        default:
          break;
      }
    }

    // A looping track whose last event sits before its closing tick still gets its closer.
    if (trackLoops && loopStartEmitted && !loopEndEmitted) {
      Event le;
      le.tick = tick;
      le.opcode = 0xC9;
      le.operandBytes = 1;
      le.raw = {1, 0, 0};
      le.operand = 1;
      le.category = Category::Loop;
      le.mnemonic = "LoopUntil";
      dst.events.push_back(std::move(le));
      loopEndEmitted = true;
    }
    // THE BRIDGED STREAM'S OFFSETS ARE EVENT INDICES (the Player pairs through them), and
    // the loop fields come from the pair that was actually inserted — the shape the Lufia
    // and N-SPC bridges use.
    for (std::size_t i = 0; i < dst.events.size(); ++i) {
      dst.events[i].offset = static_cast<std::uint32_t>(i);
    }
    if (trackLoops && loopStartEmitted && loopEndEmitted) {
      for (std::size_t i = 0; i < dst.events.size(); ++i) {
        if (dst.events[i].opcode == 0xC8) dst.loopPoint = static_cast<std::uint32_t>(i + 1);
        if (dst.events[i].opcode == 0xC9) dst.loopEnd = static_cast<std::uint32_t>(i);
      }
      dst.loops = true;
    }
  }

  out.tally.push_back("notes " + std::to_string(notesEmitted) + ", ties " +
                      std::to_string(tiesEmitted) + ", rests " + std::to_string(restsEmitted));
  if (skippedPrograms > 0) {
    out.tally.push_back("program changes with no playable bank row: " +
                        std::to_string(skippedPrograms));
  }
  return out;
}

}  // namespace akseq::codec::snes
