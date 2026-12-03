#include "akseq/codec/snes/lufia_to_akao.h"

#include "akseq/chip/psx_reverb.h"
#include "akseq/codec/snes/akao_snes_v1.h"          // kBpmPerPeriod
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // kFf5*: the S-DSP -> SPU field laws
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

[[nodiscard]] constexpr std::uint8_t tieOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(0x84 + lengthIndex);
}

[[nodiscard]] constexpr std::uint8_t restOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(13 * 11 + lengthIndex);
}

// `sourceBinding` IS THE LANDED MODEL EVENT THIS SPAN CAME FROM, 1-BASED (0 = unset), and it is stamped on the
// one event that is a NOTE. The piano roll draws the PLAYER timeline, which for this family is the bridge's
// own conversion - re-timed, with a $C2 reverb command inserted at the head of a track and a note's tail split
// into rests and ties - so a note's index in the roll is not its index in the model. `MainWindow::
// resolveModelEventIndex` resolves a grabbed note through this binding (the same one ninspc_to_akao.cpp and
// suzuki_to_akao.cpp stamp), and the expanded timeline copies it through loop repetition. Without it the
// resolver's last resort is "the same index": MEASURED on Lufia 1 "01 Departure", the roll's first note
// (key 52) resolved to model event 7 - the song's SECOND note (key 55) - which is the owner's "I tried
// transposing a single note up from the piano roll and the second note moved".
void pushSplitSpan(Track& dst, std::int32_t& tick, int ticks, std::uint8_t baseNote,
                   bool isRest, bool isTie, int& currentOctave, std::uint32_t sourceBinding,
                   std::uint8_t noteVelocity = 0) {
  if (ticks <= 0) return;
  // NO OCTAVE EVENT IS EMITTED. Each note event carries its absolute `key` and the Player reads that key
  // directly; the former 0xA4 "octave" event was, to the Player, a PitchSlide (length = octave, 0 semitones)
  // that dirtied every track's slide state and made the octave appear to be "missed" after loops/bends.
  (void)currentOctave;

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
        ev.opcode = ff6Ff7NoteOpcode(baseNote % 12, lenIdx);
        ev.key = baseNote;
        ev.category = Category::Note;
        ev.mnemonic = "note";
        ev.target = sourceBinding;  // the landed model event, for the note tools (0 = none)
        if (noteVelocity > 0) ev.velocity = noteVelocity;
      }
      dst.events.push_back(std::move(ev));
      tick += dur;
      rem -= dur;
      first = false;
    }
  }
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

std::uint16_t lufiaTempoPeriodFor(std::uint8_t timer0Reload) noexcept {
  if (timer0Reload == 0) return 0;
  const double bpm = 10000.0 / static_cast<double>(timer0Reload);
  const long raw = std::lround(bpm / kBpmPerPeriod);
  return static_cast<std::uint16_t>(std::clamp<long>(raw, 1, 65535));
}

LufiaTargetSong lufiaToAkao(const akao::Sequence& landed,
                            const LufiaTargetOptions& options) {
  LufiaTargetSong out;
  if (landed.driver != akao::SourceDriver::LufiaSnes) {
    out.tally.push_back("refused: sequence driver is not SourceDriver::LufiaSnes");
    return out;
  }

  out.sequence.driver = akao::SourceDriver::Akao;
  out.sequence.ppqn = landed.ppqn;
  out.sequence.offset = landed.offset;
  out.sequence.trackBits = landed.trackBits;
  out.sequence.snesEcho = landed.snesEcho;
  out.sequence.tracks.resize(landed.tracks.size());

  const bool isL2 = (options.version == LufiaVersion::Lufia2);
  // THE DRIVER'S EVOL L/R SHADOWS AS THE STREAM MOVES THEM. The model carries ONE echo volume, but both
  // Neverland drivers keep separate L/R EVOL shadows and the stream's $FF 0F/10/16 (L1) or $FF 0D/0E/0F (L2)
  // write them independently; the hardware plays `max(L, R)` here because the two channels differ by a single
  // unit at most in the corpus (they are written together). Lufia 2's $FF 0D operand is NOT the register value:
  // its handler ($39D6 -> $3A0A) computes `arg * MVOL * 2 / 256`, so the model must scale it by the decoded MVOL.
  std::uint8_t echoVolL = landed.snesEcho.volume;
  std::uint8_t echoVolR = landed.snesEcho.volume;
  const int echoMainVolume = landed.snesEcho.mainVolume;
  std::size_t notesEmitted = 0;
  std::size_t tiesEmitted = 0;
  std::size_t restsEmitted = 0;

  for (std::size_t tr = 0; tr < landed.tracks.size(); ++tr) {
    const Track& src = landed.tracks[tr];
    Track& dst = out.sequence.tracks[tr];
    dst.offset = src.offset;
    if (src.events.empty()) continue;

    std::int32_t tick = 0;
    int currentOctave = -1;
    int detuneSemitones = 0;
    bool loopStartEmitted = false;
    bool loopEndEmitted = false;
    const bool hasLoop =
        (options.loopStartTick >= 0 && options.loopEndTick > options.loopStartTick);
    std::uint8_t prevDur = 24;
    std::uint8_t prevGate = 24;
    std::uint8_t prevVel = 0x7F;
    std::int16_t prevNote = -1;
    bool prevTiedOut = false;

    const auto pushControl = [&](std::uint8_t opcode, std::uint8_t value,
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
    };

    const auto advanceControlDur = [&](std::uint8_t dur) {
      if (dur == 0) return;
      if (prevTiedOut && prevNote >= 0) {
        pushSplitSpan(dst, tick, dur, static_cast<std::uint8_t>(prevNote), false, true,
                      currentOctave, 0);
        ++tiesEmitted;
      } else {
        pushSplitSpan(dst, tick, dur, 0, true, false, currentOctave, 0);
        ++restsEmitted;
      }
    };

    if (tr == 0 && options.headTempoPeriod > 0) {
      emitTempo(dst, 0, options.headTempoPeriod);
    }
    if (landed.snesEcho.present && landed.snesEcho.enabled &&
        ((landed.snesEcho.routingMask >> tr) & 1u) != 0) {
      Event rev;
      rev.tick = 0;
      rev.opcode = 0xC2;
      rev.category = Category::Control;
      rev.mnemonic = "ReverbOn";
      dst.events.push_back(std::move(rev));
    }

    // THE WALK IS INDEXED so each converted note can name the model event it came from. The loop reads the
    // model's own list once, so `sourceIndex` is the index `resolveModelEventIndex` needs, and the binding is
    // `sourceIndex + 1` (0 = unset) - the convention the other source-byte bridges use.
    for (std::size_t sourceIndex = 0; sourceIndex < src.events.size(); ++sourceIndex) {
      const Event& ev = src.events[sourceIndex];
      const std::uint32_t sourceBinding = static_cast<std::uint32_t>(sourceIndex) + 1;
      if (hasLoop && !loopStartEmitted && ev.tick >= options.loopStartTick) {
        Event ls;
        ls.tick = tick;
        ls.opcode = 0xC8;
        ls.category = Category::Loop;
        ls.mnemonic = "LoopStart";
        dst.events.push_back(std::move(ls));
        loopStartEmitted = true;
        // THE PLAYER KEEPS A TRACK'S TRANSPOSE ACROSS THE LOOP JUMP, so the body must re-assert the pitch state
        // it was entered with; otherwise a bend made late in the body leaks into the next pass.
        if (src.voiceKind != akao::VoiceKind::Percussion) {
          const int whole = (detuneSemitones >= 0) ? detuneSemitones / 16
                                                   : -((-detuneSemitones + 15) / 16);
          Event tp;
          tp.tick = tick;
          tp.opcode = 0xC0;
          tp.operandBytes = 2;
          const std::uint8_t s8 = static_cast<std::uint8_t>(static_cast<std::int8_t>(whole));
          tp.raw = {s8, static_cast<std::uint8_t>(detuneSemitones - whole * 16), 0};
          tp.operand = s8;
          tp.category = Category::Control;
          tp.mnemonic = "Transpose";
          dst.events.push_back(std::move(tp));
        }
      }

      const std::uint8_t op = ev.opcode;
      if (op < 0xF0) {
        std::uint8_t note = 0;
        std::uint8_t dur = prevDur;
        std::uint8_t gate = prevGate;
        std::uint8_t vel = prevVel;
        if (op < 0x80 && ev.operandBytes >= 2) {
          note = op;
          dur = ev.raw[0];
          gate = ev.raw[1];
          prevDur = dur;
          prevGate = gate;
        } else {
          note = static_cast<std::uint8_t>(op & 0x7F);
        }
        if (ev.operandBytes >= 3) {
          vel = ev.raw[2];
          if (op < 0x80) prevVel = vel;
        }

        const bool isPerc = (src.voiceKind == akao::VoiceKind::Percussion);

        if (gate == 0) {
          pushSplitSpan(dst, tick, dur, note, true, false, currentOctave, 0);
          ++restsEmitted;
          prevTiedOut = false;
          prevNote = -1;
        } else if (prevTiedOut && prevNote == static_cast<std::int16_t>(note)) {
          const int activeDur = (gate >= dur) ? dur : gate;
          pushSplitSpan(dst, tick, activeDur, note, false, true, currentOctave, 0);
          ++tiesEmitted;
          if (gate < dur) {
            pushSplitSpan(dst, tick, dur - gate, note, true, false, currentOctave, 0);
            ++restsEmitted;
          }
          prevTiedOut = (gate > dur);
        } else {
          // ---- A PERCUSSION TRACK'S NOTE IS EITHER A TABLE ENTRY OR (LUFIA 1) SILENCE -------------------
          //
          // The driver's Lufia 1 percussion handler ($1995-$19BE) searches $1F62 and, when the note is not
          // found, RETs from $19A2 BEFORE the KON mask is set: the note is SILENT for its whole duration.
          // The old bridge played the unmatched note with the last melodic program instead, so Journey's
          // End's 0x3C notes (no table entry) sounded as a random instrument where the hardware is silent -
          // the user's "wrong samples are playing on some crash cymbal samples". Lufia 2's handler ($3721)
          // requests KON before the scan, so its miss is NOT silence; that case keeps the note (the corpus has
          // no unmatched L2 percussion note, so nothing audible is guessed - docs/183 section 8 item 2).
          bool percSilent = false;
          bool percMatched = false;
          if (isPerc && options.percussion != nullptr && options.percRow != nullptr) {
            for (std::size_t k = 0;
                 k < options.percussion->size() && k < options.percRow->size(); ++k) {
              const auto& p = (*options.percussion)[k];
              if (p.note != note || (*options.percRow)[k] < 0) continue;
              Event pc;
              pc.tick = tick;
              pc.opcode = 0xA1;
              pc.operandBytes = 1;
              const std::uint8_t row = static_cast<std::uint8_t>(
                  std::clamp<std::int32_t>((*options.percRow)[k], 0, 255));
              pc.raw = {row, 0, 0};
              pc.operand = row;
              pc.category = Category::Control;
              pc.mnemonic = "program";
              dst.events.push_back(std::move(pc));

              Event panEv;
              panEv.tick = tick;
              panEv.opcode = 0xAA;
              panEv.operandBytes = 1;
              panEv.raw = {p.pan, 0, 0};
              panEv.operand = p.pan;
              panEv.category = Category::Control;
              panEv.mnemonic = "pan";
              dst.events.push_back(std::move(panEv));
              percMatched = true;
              break;
            }
          }
          percSilent = isPerc && !isL2 && !percMatched;
          if (percSilent) {
            pushSplitSpan(dst, tick, dur, note, true, false, currentOctave, 0);
            ++restsEmitted;
            prevTiedOut = false;
            prevNote = -1;
            continue;
          }
          const int activeDur = (gate >= dur) ? dur : gate;
          const std::uint8_t noteVelocity =
              (isPerc && !isL2)
                  ? static_cast<std::uint8_t>(127)
                  : static_cast<std::uint8_t>(std::clamp<int>(vel & 0x7F, 1, 127));
          pushSplitSpan(dst, tick, activeDur, note, false, false, currentOctave, sourceBinding,
                        noteVelocity);
          ++notesEmitted;
          if (gate < dur) {
            pushSplitSpan(dst, tick, dur - gate, note, true, false, currentOctave, 0);
            ++restsEmitted;
          }
          prevTiedOut = (gate > dur);
          prevNote = note;
        }
        continue;
      }

      switch (op) {
        case 0xF0: {
          if (isL2 && ev.operandBytes >= 2) {
            const std::uint8_t dur = ev.raw[0];
            const std::uint8_t depth = ev.raw[1];
            Event vib;
            vib.tick = tick;
            if (depth == 0) {
              vib.opcode = 0xB6;
              vib.category = Category::Control;
              vib.mnemonic = "VibratoOff";
            } else {
              vib.opcode = 0xB4;
              vib.operandBytes = 3;
              vib.raw = {0, 24, depth};
              vib.operand = depth;
              vib.category = Category::Control;
              vib.mnemonic = "Vibrato";
            }
            dst.events.push_back(std::move(vib));
            advanceControlDur(dur);
          } else if (!isL2 && ev.operandBytes >= 1 && ev.raw[0] > 0) {
            pushSplitSpan(dst, tick, ev.raw[0], 0, true, false, currentOctave, 0);
            ++restsEmitted;
          }
          break;
        }
        case 0xF1: {
          if (ev.operandBytes >= 2) {
            const std::uint8_t dur = ev.raw[0];
            std::uint8_t vol = ev.raw[1];
            if (!isL2 && vol == 0x7F) vol = 0x7E;
            Event v;
            v.tick = tick;
            v.opcode = 0xA8;
            v.operandBytes = 1;
            v.raw = {vol, 0, 0};
            v.operand = vol;
            v.category = Category::Control;
            v.mnemonic = "volume";
            dst.events.push_back(std::move(v));
            advanceControlDur(dur);
          }
          break;
        }
        case 0xF2: {
          if (ev.operandBytes >= 2) {
            const std::uint8_t dur = ev.raw[0];
            const std::uint8_t pan = ev.raw[1];
            Event p;
            p.tick = tick;
            p.opcode = 0xAA;
            p.operandBytes = 1;
            p.raw = {pan, 0, 0};
            p.operand = pan;
            p.category = Category::Control;
            p.mnemonic = "pan";
            dst.events.push_back(std::move(p));
            advanceControlDur(dur);
          }
          break;
        }
        case 0xF3: {
          if (isL2 && ev.operandBytes >= 1 && ev.raw[0] > 0) {
            pushSplitSpan(dst, tick, ev.raw[0], 0, true, false, currentOctave, 0);
            ++restsEmitted;
          }
          break;
        }
        case 0xF4: {
          if (isL2 && ev.operandBytes >= 2) {
            const std::uint8_t dur = ev.raw[0];
            const std::uint16_t period = lufiaTempoPeriodFor(ev.raw[1]);
            emitTempo(dst, tick, period);
            advanceControlDur(dur);
          }
          break;
        }
        case 0xF6: {
          if (ev.operandBytes >= 2) {
            const std::uint8_t dur = ev.raw[0];
            const std::uint8_t det = ev.raw[1];
            int nextDetune = 0;  // sixteenths of a semitone
            if (det == 0x80) {
              nextDetune = 0;
            } else if (det == 0x00) {
              nextDetune = 12 * 16;
            } else {
              nextDetune = static_cast<int>(
                  std::lround(16.0 * 12.0 * std::log2(static_cast<double>(det) / 128.0)));
            }
            nextDetune = std::clamp(nextDetune, -127 * 16, 127 * 16);
            if (nextDetune != detuneSemitones && src.voiceKind != akao::VoiceKind::Percussion) {
              detuneSemitones = nextDetune;
              const int whole = (nextDetune >= 0) ? nextDetune / 16 : -((-nextDetune + 15) / 16);
              const int frac = nextDetune - whole * 16;  // 0..15
              Event tp;
              tp.tick = tick;
              tp.opcode = 0xC0;
              tp.operandBytes = 2;
              const std::uint8_t s8 = static_cast<std::uint8_t>(static_cast<std::int8_t>(whole));
              tp.raw = {s8, static_cast<std::uint8_t>(frac), 0};
              tp.operand = s8;
              tp.category = Category::Control;
              tp.mnemonic = "Transpose";
              dst.events.push_back(std::move(tp));
            }
            advanceControlDur(dur);
          }
          break;
        }
        case 0xF7: {
          if (ev.operandBytes >= 2) {
            // Stream operands are `[dur, prog]` in BOTH L1 ($1A3E) and L2 ($37BA): raw[0] is the wait counter
            // ($30+X / $1D+X), raw[1] & 0x3F is the 64-entry instrument/SRCN index.
            const std::uint8_t dur = ev.raw[0];
            const std::uint8_t prog = static_cast<std::uint8_t>(ev.raw[1] & 0x3F);
            std::int32_t mapped = prog;
            if (options.programMap != nullptr && prog < options.programMap->size() &&
                (*options.programMap)[prog] >= 0) {
              mapped = (*options.programMap)[prog];
            }
            const std::uint8_t m =
                static_cast<std::uint8_t>(std::clamp<std::int32_t>(mapped, 0, 255));
            Event pc;
            pc.tick = tick;
            pc.opcode = 0xA1;
            pc.operandBytes = 1;
            pc.raw = {m, 0, 0};
            pc.operand = m;
            pc.category = Category::Control;
            pc.mnemonic = "program";
            dst.events.push_back(std::move(pc));
            advanceControlDur(dur);
          }
          break;
        }
        case 0xFF: {
          if (ev.operandBytes >= 2) {
            const std::uint8_t sub = ev.raw[0];
            const std::uint8_t arg = ev.raw[1];
            if (sub == 0x00) {
              out.sequence.snesEcho.present = true;
              out.sequence.snesEcho.delay = static_cast<std::uint8_t>(arg & 0x0Fu);
            } else if (sub == 0x01) {
              out.sequence.snesEcho.present = true;
              out.sequence.snesEcho.feedback = arg;
            } else if (sub == 0x02) {
              out.sequence.snesEcho.present = true;
              static constexpr std::array<std::array<std::uint8_t, 8>, 4> kL2FirPresets = {{
                  {0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
                  {0x0C, 0x21, 0x2B, 0x2B, 0x13, 0xFE, 0xF3, 0xF9},
                  {0x58, 0xBF, 0xDB, 0xF0, 0xFE, 0x07, 0x0C, 0x0C},
                  {0x34, 0x33, 0x00, 0xD9, 0xE5, 0x01, 0xFC, 0xEB},
              }};
              out.sequence.snesEcho.fir = kL2FirPresets[arg & 0x03u];
            } else if (sub == 0x03 || sub == 0x04) {
              Event rev;
              rev.tick = tick;
              rev.opcode = (sub == 0x03) ? 0xC2 : 0xC3;
              rev.category = Category::Control;
              rev.mnemonic = (sub == 0x03) ? "ReverbOn" : "ReverbOff";
              dst.events.push_back(std::move(rev));
              out.sequence.snesEcho.present = true;
              if (sub == 0x03) {
                out.sequence.snesEcho.enabled = true;
                out.sequence.snesEcho.routingMask |= static_cast<std::uint8_t>(1u << tr);
              } else {
                out.sequence.snesEcho.routingMask &= static_cast<std::uint8_t>(~(1u << tr));
              }
            } else if (isL2 && sub == 0x08) {
              // Lufia 2 $FF 08 adsr_ar: the S-DSP attack-rate nibble.
              const std::uint8_t ar = static_cast<std::uint8_t>(arg & 0x0F);
              pushControl(0xAD, kFf5AttackRateToFf7Exp[static_cast<std::size_t>(ar)],
                          "AdsrAttackRate");
              pushControl(0xB7,
                          ar == 15 ? kFf5AttackModeLinear : kFf5AttackModeExponential,
                          "AdsrAttackMode");
            } else if (isL2 && sub == 0x09) {
              // Lufia 2 $FF 09 adsr_dr.
              pushControl(0xAE, kFf5DecayRateToFf7[static_cast<std::size_t>(arg & 0x07)],
                          "AdsrDecayRate");
            } else if (isL2 && sub == 0x0A) {
              // Lufia 2 $FF 0A adsr_sl.
              pushControl(0xAF, static_cast<std::uint8_t>(((arg & 0x07) * 2) + 1),
                          "AdsrSustainLevel");
            } else if (isL2 && sub == 0x0B) {
              // Lufia 2 $FF 0B adsr_sr: mode plus rate, as the S-DSP holds on SR 0.
              const std::uint8_t sr = static_cast<std::uint8_t>(arg & 0x1F);
              pushControl(0xBB,
                          sr == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease,
                          "AdsrSustainMode");
              pushControl(0xB1, kFf5SustainRateToFf7[static_cast<std::size_t>(sr)],
                          "AdsrSustainRate");
            } else if (!isL2 && sub == 0x0B) {
              // Lufia 1 $FF 0B adsr_ar.
              const std::uint8_t ar = static_cast<std::uint8_t>(arg & 0x0F);
              pushControl(0xAD, kFf5AttackRateToFf7Exp[static_cast<std::size_t>(ar)],
                          "AdsrAttackRate");
              pushControl(0xB7,
                          ar == 15 ? kFf5AttackModeLinear : kFf5AttackModeExponential,
                          "AdsrAttackMode");
            } else if (!isL2 && sub == 0x0C) {
              // Lufia 1 $FF 0C adsr_dr. ($0D/$0E are the driver's buggy handlers, left skipped.)
              pushControl(0xAE, kFf5DecayRateToFf7[static_cast<std::size_t>(arg & 0x07)],
                          "AdsrDecayRate");
            } else if (isL2 ? (sub == 0x0D || sub == 0x0E || sub == 0x0F)
                            : (sub == 0x0F || sub == 0x10 || sub == 0x16)) {
              out.sequence.snesEcho.present = true;
              if (isL2) {
                // $3A0A: (arg * MVOL * 2) >> 8, i.e. `arg * MVOL / 128` (MVOL 0x70 in the corpus).
                const std::uint8_t scaled = static_cast<std::uint8_t>(
                    (static_cast<int>(arg & 0x7Fu) * echoMainVolume) >> 7);
                if (sub == 0x0D) {
                  echoVolL = scaled;
                  echoVolR = scaled;
                } else if (sub == 0x0E) {
                  echoVolL = scaled;
                } else {
                  echoVolR = scaled;
                }
              } else if (sub == 0x16) {
                echoVolL = static_cast<std::uint8_t>(arg & 0x7Fu);
                echoVolR = echoVolL;
              } else if (sub == 0x0F) {
                echoVolL = static_cast<std::uint8_t>(arg & 0x7Fu);
              } else {
                echoVolR = static_cast<std::uint8_t>(arg & 0x7Fu);
              }
            }
          }
          break;
        }
        case 0xFE: {
          if (hasLoop && loopStartEmitted && !loopEndEmitted) {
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
          Event endEv;
          endEv.tick = tick;
          endEv.opcode = 0xCD;
          endEv.category = Category::End;
          endEv.mnemonic = "end";
          dst.events.push_back(std::move(endEv));
          dst.reachedEnd = true;
          break;
        }
        default:
          break;
      }
    }

    if (hasLoop && loopStartEmitted && !loopEndEmitted) {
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
    if (dst.events.empty() || dst.events.back().category != Category::End) {
      Event endEv;
      endEv.tick = tick;
      endEv.opcode = 0xCD;
      endEv.category = Category::End;
      endEv.mnemonic = "end";
      dst.events.push_back(std::move(endEv));
    }
    for (std::size_t i = 0; i < dst.events.size(); ++i) {
      dst.events[i].offset = static_cast<std::uint32_t>(i);
    }
    if (hasLoop && loopStartEmitted && loopEndEmitted) {
      for (std::size_t i = 0; i < dst.events.size(); ++i) {
        if (dst.events[i].opcode == 0xC8) dst.loopPoint = static_cast<std::uint32_t>(i + 1);
        if (dst.events[i].opcode == 0xC9) dst.loopEnd = static_cast<std::uint32_t>(i);
      }
      dst.loops = true;
    }
    dst.voiceKind = src.voiceKind;
    dst.endTick = tick;
  }

  if (out.sequence.snesEcho.present) {
    out.sequence.snesEcho.volume = std::max(echoVolL, echoVolR);
  }
  if (out.sequence.snesEcho.present && out.sequence.snesEcho.enabled) {
    if (out.sequence.snesEcho.delay > 0) {
      const chip::PsxReverbChoice choice =
          chip::psxReverbFromEchoDelay(0, static_cast<double>(out.sequence.snesEcho.delay) * 16.0);
      out.sequence.reverbType = static_cast<std::uint16_t>(choice.reverbType);
    }
  }

  out.tally.push_back("lufiaToAkao: notes=" + std::to_string(notesEmitted) +
                      " ties=" + std::to_string(tiesEmitted) +
                      " rests=" + std::to_string(restsEmitted));
  return out;
}

}  // namespace akseq::codec::snes
