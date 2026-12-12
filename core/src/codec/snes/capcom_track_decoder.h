// Akao Sequencer -- the shared Capcom SNES "V3" track decoder.
//
// ONE decoder for every Capcom V3 cartridge the reader supports (Mega Man X2, Mega Man X1).
// The two drivers are sibling builds of the same SPC700 engine: the byte tables and the
// note/command laws below were measured on the running driver and are byte-identical in
// both images (docs/237 §237.4, docs/238 §238.3). Only the addresses the engine keeps its
// song header, instrument table and sample directory at differ, and those live in each
// codec's own probe.
//
// The caller owns the ARAM image and passes a destination Track; the laws are:
//   * notes $20-$FF: keyIndex = b&$1F (0 = rest), length from the driver's own tables,
//     dotted/triplet/slur attributes, key = keyIndex + kKeyOffset[attr&$0F] + transpose;
//   * commands $00-$1F with the operand widths and jump semantics of the driver's
//     dispatcher ($0E-$15 repeats, $16 goto, $17 end);
//   * a goto back to already-decoded bytes is THE SONG LOOP POINT; all repeats inside
//     the song are unfolded, the outer loop is not.
//
// This header is internal to core/src/codec/snes (included by mmx2_spc.cpp and
// mmx1_spc.cpp); it is not part of the public codec API.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace akseq::codec::snes::detail {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// OPERAND WIDTHS are decoded inline in the track decoder's switch so the operand
// semantics and the byte advance stay in one place (the dispatcher's uniform
// one-operand read at $08C2 is what the widths encode).

constexpr int kPpqn = 48;
constexpr std::uint16_t kDefaultTempoField = 0x0200;  // 156.25 BPM, the corpus norm

[[nodiscard]] inline std::uint16_t rd16be(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

// NOTE LENGTH LAWS, the driver's OWN tables (read out of the image at $08A4 / $089D / $08AB;
// docs/237 §237.4, receipt = the handler disassembly + whole-corpus decode). Plain,
// triplet ($00 / attributes $20), dotted ($02 / attributes $10 — the dotted bit is
// CONSUMED by the note and wins when both are set, the driver's own $07AC-$07C4 order).
constexpr int kPlainLength[8] = {0, 3, 6, 12, 24, 48, 96, 192};
constexpr int kTripletLength[8] = {0, 2, 4, 8, 16, 32, 64, 128};
constexpr int kDottedLength[8] = {0, 0, 9, 18, 36, 72, 144, 0};

// THE KEY-OFFSET TABLE at driver `$08B2`, indexed by the attribute word's low nibble
// (octave field | octave-up << 3): key = keyIndex + table[nibble] + transposes.
//
// THE `-1` IS GONE, AND THE LIVE DSP REGISTERS ARE THE RECEIPT (2026-12-09, the owner's
// "global pitch is like 2 semitones down"). The Title Screen snapshot is captured at tick
// 24; its DSP block carries voice 6 (track 1, key 61/row 36 pitch $07A8) at P=$1200 and
// voice 5 (track 2, key 33/row 42 pitch $1E00) at P=$0DF0. With the old (keyIndex-1) law
// the same rows compute $1051 and $0CA6 - 181c and 168c flat, i.e. exactly the two
// semitones the owner heard. With keyIndex the law gives $122A and $0DD2: 16c and 15c
// from the registers. The `DEC Y` at $0CE6 indexes the pitch table, not the sounding key.
constexpr int kKeyOffset[16] = {0, 12, 24, 36, 48, 60, 72, 84,
                                24, 36, 48, 60, 72, 84, 96, 108};

// COVER-ONCE-PLUS-REPEATS TRACK DECODER. The driver FOLLOWS its jumps: repeat-until
// arms/decrements a per-slot counter and jumps while it is non-zero, repeat-break
// exits on counter==1, and `$16` goto is unconditional. The reader unfolds the same
// flow. A jump whose destination was already decoded is THE SONG LOOP POINT — the
// driver would replay it forever, so the reader stops there (all repeats INSIDE the
// song are already unfolded; only the outer loop is not).
//
// THE SPIN GUARD: two repeat-until commands sharing a slot can re-arm each other
// forever ("15 Dust Devil" t5, "21 Base of Operations" t2 — the driver escapes only
// because its note path shares those cells with legato bookkeeping). The reader
// detects a repeated (PC, counters, attributes) state — a state the driver can never
// leave — truncates the track at that state's first visit and reports it.
struct CapcomTrackDecoder {
  std::span<const std::uint8_t> aram;
  Track* dst = nullptr;
  std::map<std::uint16_t, std::int32_t> tickAt;  // byte address -> first-visit tick
  std::int32_t loopStartTick = -1;               // tick of the loop destination
  std::int32_t loopEndTick = -1;                 // tick of the jump that closes the loop
  bool reachedEnd = false;
  bool reachedLoop = false;
  bool hitCycle = false;                         // the spin guard fired
  // THE EVENT GUARD: a stream that neither ends nor repeats a recorded state (an SFX that
  // jumps around its blob) is bounded here and REPORTED, never unbounded. The caller accepts
  // it as a terminated track (bounded), the same contract the spin guard has.
  bool hitGuard = false;
  std::int32_t cycleTick = -1;                   // where the spin was cut
  std::uint16_t cyclePc = 0;                     // the state that repeated (diagnostics)
  std::uint8_t cycleCounters[4] = {0, 0, 0, 0};
  std::uint8_t cycleAttrs = 0;

  // RUNNING STATE THAT SHAPES NOTES (the driver's own cells; docs/237 §237.4):
  // the attribute word at dp$10+X is ONE byte: bits 0-2 octave field, $08 octave-up,
  // $10 dotted (consumed by the note), $20 triplet, $40 slur, $80 previous-note-slurred.
  std::uint8_t attrs = 0;
  std::uint8_t durationRate = 0;   // `$06`: gate = len * rate >> 8 (rate 0 = full)
  int transpose = 0;               // `$0B`, per track
  int globalTranspose = 0;         // `$0A`, song-wide
  std::uint8_t counters[4] = {0, 0, 0, 0};  // the repeat slots, dp$30/$38/$40/$48
};

namespace {

// The deterministic-control-flow state: PC + counters + attributes. A repeat of
// this state means the driver replays the same future forever.
[[nodiscard]] std::array<std::uint8_t, 8> cycleKey(std::uint16_t pc,
                                                   const CapcomTrackDecoder& d) noexcept {
  return {static_cast<std::uint8_t>(pc & 0xFF), static_cast<std::uint8_t>(pc >> 8),
          d.counters[0], d.counters[1], d.counters[2], d.counters[3], d.attrs,
          static_cast<std::uint8_t>(d.durationRate)};
}

}  // namespace

inline void decodeCapcomTrack(CapcomTrackDecoder& d) {
  Track& out = *d.dst;
  const std::int32_t n = static_cast<std::int32_t>(d.aram.size());
  std::int32_t cur = d.dst->offset;
  std::int32_t tick = 0;
  int guard = 0;
  const int kGuardMax = 400000;
  std::set<std::array<std::uint8_t, 8>> seenStates;
  std::map<std::array<std::uint8_t, 8>, std::int32_t> stateFirstTick;
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // std::getenv: the trace flag is read once, never written
#endif
  const bool kTrace = std::getenv("CAPCOM_TRACE") != nullptr;
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

  // One event: returns the next PC, or -1 when the stream closed (end / loop / cycle).
  // Emits the event; commands take no grid time.
  while (guard++ < kGuardMax) {
    if (guard == kGuardMax) d.hitGuard = true;
    if (cur < 0 || cur >= n) {
      d.reachedEnd = true;  // ran off the image: the caller refuses by name
      break;
    }
    const std::uint16_t curAddr = static_cast<std::uint16_t>(cur);
    // EVERY event start (commands too — the song loop's goto lands on the prologue's
    // first command) is recorded, so a goto back to decoded bytes is recognised as
    // the loop point wherever it lands.
    d.tickAt.emplace(curAddr, tick);
    const std::uint8_t b = d.aram[static_cast<std::size_t>(cur)];

    // ---- A NOTE OR A REST ($20-$FF) ----
    if (b >= 0x20) {
      const std::array<std::uint8_t, 8> stateKey = cycleKey(curAddr, d);
      const auto seen = seenStates.insert(stateKey);
      if (!seen.second) {
        // The state repeats: the driver replays this forever. Truncate at the
        // state's first visit — everything before it is real music.
        if (kTrace) {
          std::fprintf(stderr, "  CYCLE pc=$%04X tick=%d first=%d cnt=%u/%u/%u/%u attrs=$%02X\n",
                       curAddr, tick, stateFirstTick[stateKey], d.counters[0], d.counters[1],
                       d.counters[2], d.counters[3], d.attrs);
        }
        d.hitCycle = true;
        d.cycleTick = stateFirstTick[stateKey];
        d.cyclePc = curAddr;
        std::copy(std::begin(d.counters), std::end(d.counters), std::begin(d.cycleCounters));
        d.cycleAttrs = d.attrs;
        break;
      }
      stateFirstTick.emplace(stateKey, tick);
      ++cur;
      const std::uint8_t keyIndex = static_cast<std::uint8_t>(b & 0x1F);
      const int lenIndex = b >> 5;
      int len = 0;
      if ((d.attrs & 0x30) == 0) {
        len = kPlainLength[lenIndex];
      } else if ((d.attrs & 0x10) != 0) {
        len = kDottedLength[lenIndex];
        d.attrs = static_cast<std::uint8_t>(d.attrs & ~0x10);  // consumed by the note
      } else {
        len = kTripletLength[lenIndex];
      }
      // THE SLUR/TIE BOOKKEEPING (the driver's $080 bit): a slurred note marks the
      // word; the note path's legato cells decide ties, which the bridge re-derives
      // from (key, slurred, previous) — the model carries the two inputs it needs.
      const bool slurred = (d.attrs & 0x40) != 0;
      const bool continuation = (d.attrs & 0x80) != 0;
      Event ev;
      ev.offset = static_cast<std::uint32_t>(out.events.size());
      ev.opcode = b;
      ev.tick = tick;
      ev.raw = {d.durationRate, static_cast<std::uint8_t>(slurred ? 1 : 0),
                static_cast<std::uint8_t>(continuation ? 1 : 0)};

      if (keyIndex == 0) {
        ev.category = Category::Rest;
        ev.mnemonic = "rest";
        ev.duration = len;
        ev.deltaTime = len;
        out.events.push_back(std::move(ev));
        tick += len;
        continue;
      }

      int key = keyIndex + kKeyOffset[d.attrs & 0x0F];
      key += d.transpose;

      ev.category = Category::Note;
      ev.mnemonic = "note";
      ev.key = key;
      ev.velocity = 127;  // the driver has no velocity events (docs/237 §237.4)
      ev.duration = len;
      ev.deltaTime = len;
      out.events.push_back(std::move(ev));
      tick += len;
      d.attrs = static_cast<std::uint8_t>((d.attrs & 0x7F) | (slurred ? 0x80 : 0));
      continue;
    }

    // ---- A COMMAND ($00-$1F) ----
    // The dispatcher ($08C2) reads one operand byte for every command >= $04;
    // $00-$03 take none. Structured shapes (tempo / repeats / goto / LFO) decode
    // their operands inline; the byte advance stays in one place.
    const std::uint8_t slotCommand = b;
    Event ev;
    ev.offset = static_cast<std::uint32_t>(out.events.size());
    ev.opcode = b;
    ev.tick = tick;
    ev.category = Category::Control;
    std::int32_t after = cur + 1;
    const std::uint8_t op1 = (after < n) ? d.aram[static_cast<std::size_t>(after)] : 0;
    const std::uint8_t op2 = (after + 1 < n) ? d.aram[static_cast<std::size_t>(after + 1)] : 0;
    const std::uint8_t op3 = (after + 2 < n) ? d.aram[static_cast<std::size_t>(after + 2)] : 0;

    switch (b) {
      case 0x00: d.attrs ^= 0x20; after = cur + 1; ev.mnemonic = "TripletToggle"; break;
      case 0x01: d.attrs ^= 0x40; after = cur + 1; ev.mnemonic = "SlurToggle"; break;
      case 0x02: d.attrs |= 0x10; after = cur + 1; ev.mnemonic = "DottedFlag"; break;
      case 0x03: d.attrs ^= 0x08; after = cur + 1; ev.mnemonic = "OctaveUpToggle"; break;
      case 0x04:  // attrs = (attrs & $97) | operand — the driver's $0A1F; the octave
                  // field and the dotted bit are written here, the $08/$20/$40 bits
                  // are ORed over whatever the toggles left.
        d.attrs = static_cast<std::uint8_t>((d.attrs & 0x97) | op1);
        after = cur + 2;
        ev.mnemonic = "NoteAttributes";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x05: {  // tempo, u16 BE
        ev.category = Category::Tempo;
        ev.mnemonic = "Tempo";
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = static_cast<std::uint16_t>((op1 << 8) | op2);
        after = cur + 3;
        break;
      }
      case 0x06:
        d.durationRate = op1;
        after = cur + 2;
        ev.mnemonic = "Duration";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x07:
        after = cur + 2;
        ev.mnemonic = "Volume";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x08:
        after = cur + 2;
        ev.mnemonic = "ProgramChange";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x09:
        d.attrs = static_cast<std::uint8_t>((d.attrs & 0xF8) | (op1 & 0x07));
        after = cur + 2;
        ev.mnemonic = "Octave";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0A:
        after = cur + 2;
        ev.mnemonic = "GlobalTranspose";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0B:
        d.transpose = static_cast<std::int8_t>(op1);
        after = cur + 2;
        ev.mnemonic = "Transpose";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0C:
        after = cur + 2;
        ev.mnemonic = "Tuning";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0D:
        after = cur + 2;
        ev.mnemonic = "PortamentoTime";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0E:
      case 0x0F:
      case 0x10:
      case 0x11: {  // repeat until: times + u16 BE destination
        const int slot = b - 0x0E;
        const std::uint16_t dest = static_cast<std::uint16_t>((op2 << 8) | op3);
        after = cur + 4;
        ev.category = Category::Loop;
        ev.mnemonic = slotCommand == 0x0E ? "RepeatUntil1" : "RepeatUntil";
        ev.operandBytes = 3;
        ev.raw = {op1, op2, op3};
        ev.operand = op1;
        // THE DRIVER'S LAW ($09E9-$0A13): first hit arms (counter = times, jump);
        // later hits decrement and jump while non-zero; exhausted falls through.
        // NOTE: the repeat body sits BEFORE the command in the stream, so these
        // jumps always revisit decoded bytes — that is the mechanism working, not
        // the song loop. Only a `$16` goto marks the loop point.
        if (d.counters[slot] == 0) {
          d.counters[slot] = op1;
          cur = dest;
        } else {
          d.counters[slot] -= 1;
          if (d.counters[slot] != 0) {
            cur = dest;
          } else {
            cur = after;
          }
        }
        out.events.push_back(std::move(ev));
        continue;
      }
      case 0x12:
      case 0x13:
      case 0x14:
      case 0x15: {  // repeat break: attributes + u16 BE destination
        const int slot = b - 0x12;
        const std::uint16_t dest = static_cast<std::uint16_t>((op2 << 8) | op3);
        after = cur + 4;
        ev.category = Category::Loop;
        ev.mnemonic = "RepeatBreak";
        ev.operandBytes = 3;
        ev.raw = {op1, op2, op3};
        ev.operand = op1;
        // THE DRIVER'S LAW ($09FA-$0A06): counter==1 exits the slot, applies the
        // attribute operand ($0A1F) and jumps.
        if (d.counters[slot] == 1) {
          d.counters[slot] = 0;
          d.attrs = static_cast<std::uint8_t>((d.attrs & 0x97) | op1);
          cur = dest;
        } else {
          cur = after;
        }
        out.events.push_back(std::move(ev));
        continue;
      }
      case 0x16: {  // goto: unconditional BE jump ($0A0D)
        const std::uint16_t dest = static_cast<std::uint16_t>((op1 << 8) | op2);
        after = cur + 3;
        if (kTrace) std::fprintf(stderr, "  GOTO $%04X -> $%04X tick=%d\n", curAddr, dest, tick);
        ev.category = Category::Loop;
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = dest;
        cur = dest;
        if (d.tickAt.count(dest) != 0 && d.tickAt[dest] <= tick) {
          ev.mnemonic = "LoopPoint";
          d.reachedLoop = true;
          d.loopStartTick = d.tickAt[dest];
          d.loopEndTick = tick;
          out.events.push_back(std::move(ev));
          return;
        }
        ev.mnemonic = "Goto";
        out.events.push_back(std::move(ev));
        continue;
      }
      case 0x17:  // end
        ev.category = Category::End;
        ev.mnemonic = "End";
        out.events.push_back(std::move(ev));
        d.reachedEnd = true;
        return;
      case 0x18:
        after = cur + 2;
        ev.mnemonic = "Pan";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x19:
        after = cur + 2;
        ev.mnemonic = "MasterVolume";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x1A:  // LFO: type + amount
        after = cur + 3;
        ev.mnemonic = "Lfo";
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = op1;
        break;
      case 0x1B:
        after = cur + 3;
        ev.mnemonic = "EchoParam";
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = op1;
        break;
      case 0x1C:
        after = cur + 2;
        ev.mnemonic = "EchoOnOff";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x1D:
        after = cur + 2;
        ev.mnemonic = "ReleaseRate";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x1E:
      case 0x1F:  // the dispatcher reads one operand byte ($08C2's uniform read)
        after = cur + 2;
        ev.mnemonic = "Nop";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      default:
        ev.mnemonic = "Unknown";
        after = cur + 1;
        break;
    }
    out.events.push_back(std::move(ev));
    cur = after;  // commands take no grid time
  }
}
}  // namespace akseq::codec::snes::detail
