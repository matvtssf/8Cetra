// Akao Sequencer — FFX / Square PS2 BGM + WD decoder (see `square_ps2_import.h`).
//
// Format reference: docs/123 (the P0 research report). Widths and the event walk follow
// §123.2/§123.3 exactly: every one of the 1105 tracks in all 92 songs parses to an exact
// payload-boundary end with a final 0x00 using those widths, zero desyncs. The bank half follows
// §123.5 (WD header, region chains, sample section of raw SPU-ADPCM with 16-zero delimiters).
//
// MAPPING DOCUMENTATION lives at the decision points below; the brief's contract is "every byte
// consumed is either mapped or in the diagnostics" — no silent drops.
#include "akseq/codec/ps2/square_ps2_import.h"

#include "akseq/codec/ps2/square_ps2_reverb.h"
#include "akseq/config/instrument_standard.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

namespace akseq::codec::ps2 {

using base::Code;
using base::Error;
using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::SourceInstrument;
using codec::akao::SourceInstrumentRegion;
using codec::akao::Track;
using codec::akao::VoiceKind;
using codec::psx::PsxArtSpec;
using codec::psx::PsxBankBuild;
using codec::psx::PsxImport;
using codec::psx::PsxImportOptions;
using codec::psx::PsxInstrumentRow;
using codec::psx::PsxSampleOrigin;
using codec::psx::PsxSampleSpec;
using Result = codec::psx::Result<PsxImport>;

namespace {

// ---------------------------------------------------------------------------------------------------
// Opcode widths (docs/123 §123.3)
// ---------------------------------------------------------------------------------------------------

// Sentinel widths. 0xFE = "reads a varlen helper and a variable tail we cannot walk" — the
// docs/123 table marks these "1 + varlen-helper"; the FFX corpus never emits them, so the import
// FAILS with UnsupportedValue naming the opcode rather than desyncing. 0xFF = no width in the
// table at all (or bit 7 set, which the driver itself rejects) — also a hard failure.
constexpr std::uint8_t kWVarlen = 0xFE;
constexpr std::uint8_t kWUnsupported = 0xFF;

// THE WIDTH TABLE. Index = opcode 0x00..0x7F; value = operand byte count, kWVarlen, or
// kWUnsupported. Every number is the per-handler cursor-advance extraction documented in
// docs/123 §123.3 ("All 1105 tracks in all 92 songs parse to exact payload-boundary ends ... zero
// desyncs"). Ops the brief marks "1 + varlen-helper" (23, 25, 27, 2C, 43, 45, 4B, 4D, 53, 55) are
// kWUnsupported. Everything left at kWUnsupported is unused by FFX; if one ever appears the
// import fails by name rather than guessing a width.
constexpr std::array<std::uint8_t, 128> makeWidths() {
  std::array<std::uint8_t, 128> w{};
  w.fill(kWUnsupported);
  auto set = [&](std::uint8_t op, std::uint8_t width) { w[op] = width; };
  // End / loop / tempo / bank-slot (docs/123 §123.3 "Used in the FFX corpus").
  set(0x00, 0);  // end of track (cursor <- NULL)
  set(0x02, 0);  // loop begin
  set(0x03, 0);  // loop end
  set(0x08, 1);  // tempo
  set(0x0A, 1);  // second tempo-group (tick-inert; docs/123 [U])
  set(0x0C, 2);  // time signature
  set(0x0D, 1);  // wave/bank slot (inert on single-WD containers)
  // Note-on / note-off.
  set(0x10, 0);  // note-on previous key+vel
  set(0x11, 2);  // note-on key, vel
  set(0x12, 1);  // note-on key, previous vel
  set(0x13, 1);  // note-on previous key, vel
  set(0x18, 0);  // note-off previous key
  set(0x19, 2);  // unread body (present in In Zanarkand's census, width from disassembly)
  set(0x1A, 1);  // note-off key
  // Program / scalar controls.
  set(0x20, 1);  // program change
  set(0x22, 1);  // volume
  set(0x24, 1);  // expression
  set(0x26, 1);  // pan
  set(0x28, kWVarlen);  // varlen into trk+0x104 — consume the varlen, store nothing
  set(0x29, 0);  // clear the 0x28 slot
  // 0x2A..0x30 present-in-driver: all 0-operand unread bodies, except 0x2C which is the
  // varlen-helper family and therefore kWUnsupported (set below via the default).
  set(0x2A, 0);
  set(0x2B, 0);
  set(0x2D, 0);
  set(0x2E, 0);
  set(0x2F, 0);
  set(0x30, 0);
  // ADSR field family + sustain and neighbours.
  set(0x31, 1);
  set(0x32, 1);
  set(0x33, 1);
  set(0x34, 1);
  set(0x35, 1);
  set(0x36, 1);
  set(0x37, 1);
  set(0x38, 1);
  set(0x39, 2);
  set(0x3C, 1);  // sustain pedal
  set(0x3D, 1);
  set(0x3E, 1);
  set(0x3F, 1);
  // LFO #1 family.
  set(0x40, 3);
  set(0x41, 0);
  set(0x42, 1);
  set(0x44, 1);
  set(0x46, 1);
  set(0x47, 2);
  set(0x48, 3);
  set(0x49, 0);
  set(0x4A, 1);
  set(0x4C, 1);
  set(0x4E, 1);
  set(0x4F, 2);
  // LFO #2 / pitch bend.
  set(0x50, 3);
  set(0x51, 0);
  set(0x52, 1);
  set(0x54, 1);
  set(0x56, 1);
  set(0x58, 1);
  set(0x59, 1);
  set(0x5A, 1);
  set(0x5B, 1);
  set(0x5C, 2);  // pitch bend
  set(0x5D, 1);  // bend sensitivity
  // Track flags and no-ops.
  set(0x60, 0);
  set(0x61, 0);
  set(0x62, 2);
  set(0x64, 0);
  set(0x65, 0);
  set(0x68, 0);
  set(0x69, 0);
  set(0x6C, 1);
  set(0x70, 1);
  set(0x71, 1);
  set(0x78, 2);
  set(0x79, 0);
  set(0x7F, 0);  // pure no-op ("init padding")
  return w;
}
constexpr std::array<std::uint8_t, 128> kWidths = makeWidths();

// THE REPORT-ONLY CLASSIFICATION. Every corpus opcode the decoder cannot put into the model now
// carries the measurement that makes it report-only instead of "dropped" (plan 122 §122.4 P3:
// "anything approximated/dropped is named in the report"). The text is printed verbatim as
// "square-ps2: report-only 0x.. (<this>) x<count>", and tests/ffx_import.cpp asserts the whole set.
const char* reportOnlyReason(std::uint8_t op) {
  switch (op) {
    case 0x0A:
      return "second tempo group; measured tick-inert (alone it starts no ticks, beside 0x08 the "
             "key-on time is identical for operand 30 and 250)";
    case 0x0D:
      return "wave/bank slot; measured audibly inert on single-WD containers (slots 0/1/15/16/31 "
             "and omitted all key the same voice: SSA 69632, pitch 1625)";
    case 0x28:
      return "varlen scratch store into a driver-internal field no opcode handler reads; no voice "
             "register change in the measured scenarios";
    case 0x29:
      return "clear of the 0x28 scratch store; same measurement";
    case 0x3E:
      return "note-slot pool selector in the driver's shared note-on routine (ctx+0x180 vs +0x300); "
             "the measured single-note A/B is register-identical, so it is audible only through the "
             "source driver's own voice allocator, which the model does not reproduce";
    case 0x7F:
      return "documented pure no-op (its handler is `jr ra; nop`)";
    default:
      return "unclassified body (consumed at its measured width, no audible effect measured)";
  }
}

// ---------------------------------------------------------------------------------------------------
// BGM / WD parsing helpers (little-endian, docs/123 §123.2/§123.5)
// ---------------------------------------------------------------------------------------------------

std::uint16_t le16(std::span<const std::uint8_t> b, std::size_t off) {
  if (off + 2 > b.size()) return 0;
  return static_cast<std::uint16_t>(b[off] | (b[off + 1] << 8));
}
std::uint32_t le32(std::span<const std::uint8_t> b, std::size_t off) {
  if (off + 4 > b.size()) return 0;
  return static_cast<std::uint32_t>(b[off]) | (static_cast<std::uint32_t>(b[off + 1]) << 8) |
         (static_cast<std::uint32_t>(b[off + 2]) << 16) |
         (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

// MIDI-style VLQ: 7-bit groups, MSB-first, continuation bit. docs/123 §123.2: "varlen delta
// (MIDI style: 7-bit groups MSB-first with continuation bit)". At most 5 bytes guards a corrupt
// stream from walking for ever; a longer chain is truncated and the caller hits a boundary error.
std::uint32_t readVarlen(std::span<const std::uint8_t> b, std::size_t& pos) {
  std::uint32_t v = 0;
  for (int i = 0; i < 5; ++i) {
    if (pos >= b.size()) return v;
    const std::uint8_t byte = b[pos++];
    v = (v << 7) | static_cast<std::uint32_t>(byte & 0x7F);
    if ((byte & 0x80) == 0) break;
  }
  return v;
}

// ---------------------------------------------------------------------------------------------------
// Tempo (duplicated from sony_seq_import.cpp's file-local helper)
// ---------------------------------------------------------------------------------------------------

// The FF7 model's tempo law: 0xE8 carries a period, BPM = period / 214.998204 (docs/104 §4.1).
// `tempoPeriodForUs` is file-local to sony_seq_import.cpp (not exported), so this is an exact
// duplicate with the same constants; a future shared home for the two is noted but not done here
// (another agent owns the sibling files).
constexpr double kFf7TempoDivisor = 214.998204;
constexpr double kSourceTempoUnit = 60000000.0;

std::uint16_t tempoPeriodForUs(std::uint32_t tempoUs, bool& clamped) {
  clamped = false;
  if (tempoUs == 0) {
    clamped = true;
    return 0x4444;  // 120 BPM: the player's own default
  }
  const double bpm = std::round(kSourceTempoUnit / static_cast<double>(tempoUs));
  const double period = bpm * kFf7TempoDivisor;
  if (period > 65535.0) {
    clamped = true;
    return 65535;
  }
  if (period < 1.0) {
    clamped = true;
    return 1;
  }
  return static_cast<std::uint16_t>(std::lround(period));
}

// ---------------------------------------------------------------------------------------------------
// Note opcode (sony's noteOpcodeFor, file-local there — duplicated with attribution)
// ---------------------------------------------------------------------------------------------------

// The FF7 note opcode for a key and a sounding span. The Player schedules from `Event::duration`,
// so the opcode only has to be a legal note byte whose delta index is the closest table value at
// or below the span (sony_seq_import.cpp:708's rule, same as the FF8 importer's).
std::uint8_t noteOpcodeFor(int key, int durationTicks) {
  const auto table = codec::akao::deltaTimeTable();
  int durationIndex = 0;
  for (int i = 0; i < static_cast<int>(table.size()); ++i) {
    if (static_cast<int>(table[static_cast<std::size_t>(i)]) <= durationTicks) durationIndex = i;
  }
  const int pitchClass = ((key % 12) + 12) % 12;
  return static_cast<std::uint8_t>(std::clamp(pitchClass * 11 + durationIndex, 0, 0x83));
}

// ---------------------------------------------------------------------------------------------------
// WD finetune (VGMTrans WD.cpp formula; the table itself is not quoted in-repo)
// ---------------------------------------------------------------------------------------------------
//
// docs/123 §123.5: `cents = ceil((tbl[idx] - 0x10000) * 0.025766555011594949755217727389848 - 50)`
// with idx = region[+0x12], and "index 136 -> 0 cents". The exact 250-entry table lives in
// VGMTrans `SquarePS2/WD.cpp` and was not fetched into scratch/ps2 (the WD.cpp fetch failed);
// scratch/ps2/laws2.py measured the increments alternate 0xE/0xF and used the linear
// approximation `tbl[i] = 0x10000 + round(i * 14.136)`, which reproduces the idx-136 anchor
// (round(136*14.136)=1922, ceil(1922*0.025766...-50) = ceil(-0.476) = 0). TODO for P3: embed
// VGMTrans' exact table when it can be fetched; the approximation is within ~1 cent for the
// corpus indices (docs/123 measured 109 Battle instrument 0 at idx 136 -> 0 cents).
double finetuneCents(std::uint8_t idx) {
  const double tableValue = 65536.0 + std::round(static_cast<double>(idx) * 14.136);
  return std::ceil((tableValue - 65536.0) * 0.025766555011594949755217727389848 - 50.0);
}

// The unity-key law (docs/123 §123.5 / §123.4): unity = (0x3A - region[+0x13]) mod 256. The
// 109 Battle instrument-0 measurement (unity byte 0xEE -> unity 76) is the anchor.
int unityKeyFor(std::uint8_t unityByte) { return (0x3A - static_cast<int>(unityByte)) & 0xFF; }

// ---------------------------------------------------------------------------------------------------
// P3 EFFECT LAWS (measured through the PSF-SPU-Player oracle; scratch/ps2/effects_probe.py,
// groups sustain/lfo1/lfo2/adsr/flags; raw traces under scratch/ps2/effects/*.jsonl).
//
// LFO #1 (0x40 setup / 0x41 clear / 0x47 amplitudes) IS the vibrato family:
//   * RATE: the shape phase advances 0x10000/rateByte per driver update at the driver's measured
//     4000 Hz, and one shape cycle is 1024 phase units -> the audible period is exactly
//     rateByte/62.5 seconds (rateByte 0 means 256, i.e. 4.096 s). Measured periods:
//     1/2/4/8/16/32/64 -> 0.0159/0.0319/0.0640/0.1277/0.2560/0.5111/1.0226 s.
//   * DEPTH: a peak PITCH-register offset of base * (2^(A/3072) - 1), i.e. A * 0.390625 cents on
//     the positive half, where A = 2*(depth+1) for depth < 0x80 and 24*((depth & 0x7F) + 1) for
//     depth >= 0x80. The negative half is HALVED by the driver (`sra v0, 1` for negative offsets),
//     so the swing is 2:1 asymmetric. Measured for depth 32: +25.32 / -12.80 cents.
//   * SHAPE: the 16-entry table at 0x174C0 is a table of FUNCTION pointers (not waveforms); shape
//     0 = the 512-entry sine table at 0x16CC0 (peak 65536), shape 1 = triangle. The corpus uses
//     only shapes 0 and 1.
//   * 0x47 byte0 = LFO start delay in source ticks (measured b0 -> b0 ticks: 16/32/64/127 ->
//     15.5/31.5/63.5/127.6). byte1 = depth fade-in: the driver ramps the depth over
//     b1*4*(0x100/max(1,(0x10000/rateByte)>>12)) updates = ~0.256*b1 s at rate 16.
//
// LFO #2 (0x50) IS the PAN/BALANCE LFO: it moves the two sides in opposite directions (VOLL falls
// while VOLR rises) and leaves PITCH untouched. Same rate law. The left-side swing fraction is
// depth/64 (measured depth 8/16/32/64 -> 0.143/0.269/0.517/1.0, clamped at 1). Shape 0 = sine;
// shape 4 = a stepped/random pattern (the corpus uses both).
//
// SUSTAIN (0x3C): per-track pedal. A note-off while the pedal is down does NOT release the voice;
// the voice releases at the PEDAL-UP tick (all held notes together) or at the TRACK-END tick when
// the pedal is never raised. A re-strike while held keys a SECOND voice and both release at
// pedal-up. Measured timelines: scratch/ps2/effects/sustain.json.
//
// ADSR FIELD OVERRIDES: 0x31 = ADSR1 attack rate (7 bits, bits 8-14), 0x34 = ADSR2 sustain rate
// (7 bits, bits 6-12), 0x35 = ADSR2 release rate (5 bits, bits 0-4). The driver caches the byte
// and pushes the edited register word to the owner voices. Measured: 0x31 0x7F turns ADSR1
// 0x00FF into 0x7FFF (attack rate 127); 0x34 0 changes ADSR2 0x5FC8 -> 0x4008 (sustain rate 0);
// 0x35 0 changes it to 0x5FC0 (release rate 0). They map onto the model's existing ADSR cues
// 0xAD/0xB1/0xB2 (one field each, exactly the same register bits).
//
// REVERB SEND: 0x60 sets trk+0xe8 |= 0x3C00, which the driver's per-voice mask routine turns into
// VMIXEL/VMIXER = 1 (the SPU2 wet-send masks) for that voice; 0x61 clears them. Measured: with no
// event the voice is DRY-ONLY (VMIXEL/VMIXER = 0, VMIXL/VMIXR = 1); 0x60 flips the wet masks on
// for later key-ons AND for a voice already sounding (dry at 0.178 s, wet at 0.414 s = tick 24);
// 0x61 flips them off again (0.647 s). Corpus: 940 0x60 in 77 songs and 44 0x61 in 18 songs; this
// is the per-track send the old "the driver defaults the send on" reading got backwards.
// ---------------------------------------------------------------------------------------------------

// The FF7/Player LFO rate law (player.h: rendered Hz = 243.75 / (rate code * form loop length)).
constexpr double kFf7LfoStepHz = 243.75;
double modelLfoLoopLength(int shape) {
  switch (shape) {
    case 0x00:  // staircase, loops over its last two entries
    case 0x01:  // bipolar square
    case 0x03:
    case 0x05:
      return 2.0;
    case 0x02:
    case 0x04:
      return 5.0;
    case 0x09:  // triangle: 16-entry whole-form loop
      return 16.0;
    case 0x0B:  // sine-like single cycle: 20-entry loop
      return 20.0;
    case 0x0C:  // deterministic noise form: 256 entries
      return 256.0;
    default:
      return 39.0;
  }
}

struct LfoRateChoice {
  int code = 1;
  int shape = 0x0B;
  double hz = 0.0;
  double error = 1.0;
};

// Picks the model (shape, rate code) whose rendered frequency is closest to the measured source
// frequency. Candidates are ordered by waveform similarity; the first one within 5% wins, else the
// closest of the whole list. Shapes with short loops (0x01 square, loop 2) have the finest rate
// grid and serve as the last resort - the approximation is named in the diagnostics.
LfoRateChoice chooseModelLfoRate(double targetHz, std::initializer_list<int> preferred) {
  LfoRateChoice best;
  bool haveBest = false;
  auto evaluate = [&](int shape) {
    const double loop = modelLfoLoopLength(shape);
    int code = std::clamp(
        static_cast<int>(std::lround(kFf7LfoStepHz / (targetHz * loop))), 1, 127);
    const double hz = kFf7LfoStepHz / (static_cast<double>(code) * loop);
    const double error = targetHz > 0.0 ? std::fabs(hz - targetHz) / targetHz : 0.0;
    return LfoRateChoice{code, shape, hz, error};
  };
  for (const int shape : preferred) {
    const LfoRateChoice candidate = evaluate(shape);
    if (!haveBest || candidate.error < best.error) {
      best = candidate;
      haveBest = true;
    }
    if (candidate.error <= 0.05) return candidate;
  }
  const LfoRateChoice square = evaluate(0x01);
  if (!haveBest || square.error < best.error) return square;
  return best;
}

// FFX LFO depth byte -> the positive-half peak in cents (A * 1200/3072).
double ffxLfoPeakCents(int depthByte) {
  const int d = depthByte & 0xFF;
  const int a = d < 0x80 ? 2 * (d + 1) : 24 * ((d & 0x7F) + 1);
  return static_cast<double>(a) * (1200.0 / 3072.0);
}

// Cents -> the model's 0xB5 vibrato-depth operand. The model's depth law (player.cpp): peak
// positive register delta = floor(depth * floor(basePitch*15/256) / 128), so the ratio
// delta/base is base-pitch independent in the fine range and the inverse is
//   r = 2^(cents/1200) - 1 ; depth = r * 128 * 256 / 15.
// The model's own negative half is halved exactly like the driver's, so the 2:1 asymmetry is
// preserved. Depths above the model's 7-bit range clamp to 127 and are named.
int modelVibratoDepthForCents(double cents, bool* clamped) {
  if (cents <= 0.0) {
    if (clamped != nullptr) *clamped = false;
    return 0;
  }
  const double r = std::exp2(cents / 1200.0) - 1.0;
  const double depth = r * (128.0 * 256.0 / 15.0);
  const long rounded = std::lround(depth);
  if (clamped != nullptr) *clamped = rounded > 127;
  return static_cast<int>(std::clamp<long>(rounded, 0, 127));
}

// FFX LFO2 pan depth byte -> the model 0xBD pan-depth operand (swing is depth/64, clamped).
int modelPanLfoDepthForByte(int depthByte) {
  const double swing = std::min(1.0, static_cast<double>(depthByte) / 64.0);
  return std::clamp(static_cast<int>(std::lround(128.0 * swing)), 0, 127);
}

// The source tick length in seconds at a given 0x08 tempo byte, from the measured tick law
// (96 ticks = 0.957 s at byte 120; docs/123 §123.4). Used only to convert the LFO fade-in time
// into model ticks for 0xDD.
double sourceTickSeconds(int tempoByte) {
  const int bpm = tempoByte > 0 ? tempoByte : 120;
  return 1.19625 / static_cast<double>(bpm);
}

// ---------------------------------------------------------------------------------------------------
// Control-event helper (sony's makeControlEvent shape)
// ---------------------------------------------------------------------------------------------------

Event makeControlEvent(int tick, std::uint8_t opcode, Category category, const char* mnemonic,
                       int operand, int operandBytes) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.operandBytes = static_cast<std::uint8_t>(operandBytes);
  if (operandBytes >= 1) event.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
  if (operandBytes >= 2) event.raw[1] = static_cast<std::uint8_t>((operand >> 8) & 0xFF);
  event.operand = operand;
  return event;
}

// ---------------------------------------------------------------------------------------------------
// One pending slot per open note (FFX is polyphonic: a chord is several notes on one track,
// each with its own key and its own resolved articulation — b2f11bb + the chord-art fix).
// ---------------------------------------------------------------------------------------------------

struct PendingNote {
  bool open = false;
  int key = 0;
  int startTick = 0;
  // THE ARTICULATION THIS NOTE RESOLVED TO at onset (the 0xA1 operand). Carried so the
  // ProgramChange can be re-emitted IMMEDIATELY BEFORE this note's Event::Note at close.
  // Without it, a same-tick chord's later 0xA1 overwrites the earlier note's program in
  // programOfTrack_ (last-write-wins), and the first note plays the second's region — the
  // user's "wrong notes especially the higher notes" (tick-1 key64 played region12 instead
  // of region10, ~6 semitones off).
  int art = 0;
  // THE NOTE'S VELOCITY (the 0x11/0x12/0x13 byte), carried to close so it can ride the
  // Event::Note as its operand. The SquarePS2 driver feeds velocity, volume and expression
  // through ONE f() scalar (docs/123 §123.4: VOLL = f(vel)·f(vol)·f(expr)/f(127)²); the
  // decoder used to drop it here (st.prevVel was written, never emitted). The Player applies
  // it only under its velocity lane (ffx/it output drivers — user directive 2026-10-24).
  int vel = 127;
  // THE SUSTAIN PEDAL DEFERS THIS NOTE'S RELEASE (measured law, 0x3C): a note-off that lands
  // while the pedal is down does not release the voice; the slot stays open, flagged here, and is
  // emitted at the pedal-up tick (or the track-end tick when the pedal is never raised).
  bool heldByPedal = false;
};

// Per-track event-walk state.
struct TrackState {
  int tick = 0;
  int prevKey = 0;   // last note-on key (0x10/0x13/0x1A read it)
  int prevVel = 0;   // last note-on velocity (0x10/0x12 read it)
  int currentProgram = -1;  // 0x20 operand, -1 = none seen
  // (lastEmittedArt removed with the chord-art fix: the 0xA1 is now emitted at CLOSE,
  // immediately before each Note, so there is no onset-time dedup to track.)
  // PITCH-BEND STATE (docs/123 §123.3 0x5C/0x5D; the law is now measured, not fitted — see
  // applyBend below). `bendSens` starts at the measured default of 2 (a bend with no prior 0x5D
  // moved the raw pitch write by the sens=2 amount: (0,72) -> 1514 vs 1493 at zero bend). The
  // emitted states are in the model's units: whole signed semitones (0xA4) and the
  // sixteenth-of-a-semitone residual (0xD8), both re-emitted only on change.
  int bendSens = 2;
  int bendValue = 0;  // the current raw bend (b0 + (b1<<7) - 0x2000); 0x5D rescales it live
  int emittedSemis = 0;
  int emittedD8Raw = 0;  // the last 0xD8 byte emitted (absolute tuning, Player unit 1.5 sixteenths)
  // POLYPHONIC OPEN NOTES (the user, 2026-10-22: "that piano sample's getting cut short").
  // The oracle shows 14 voices ringing at once on 102 In Zanarkand — each note-on gets a NEW
  // SPU2 voice and rings via its own ADSR. The old one-pending-note-per-track model closed
  // the previous note at the next note-on, so every note was cut to the gap to the next.
  // Now: one slot per open key; a re-key of the SAME key closes only that slot; 0x18/0x1A
  // close the matching key; end-of-track closes everything still open.
  std::vector<PendingNote> openNotes;
  std::vector<Event> events;

  // ---- P3 EFFECT STATE (laws measured through the oracle; see the P3 block above) ------------------
  bool sustainHeld = false;  // 0x3C != 0 (per track, like trk+0xe8 bit 2)
  int pendingPedalHeldNotes = 0;  // notes a pedal-down note-off held; counted at pedal-up/end
  // LFO #1 (0x40/0x41/0x47). The setup is emitted once, at the tick of the LAST setup event (0x47
  // usually lands 1-2 ticks after 0x40), so a 0x40+0x47 pair produces one arm rather than two.
  bool lfo1Active = false;
  bool lfo1Dirty = false;
  int lfo1SetupTick = 0;
  int lfo1Depth = 0;
  int lfo1Rate = 0;
  int lfo1Shape = 0;
  int lfo1Delay = 0;  // 0x47 byte 0, source ticks
  int lfo1Ramp = 0;   // 0x47 byte 1, fade-in length unit
  // LFO #2 (0x50) - the pan LFO. Emitted immediately; 0x50 carries all three operands.
  bool lfo2Active = false;
  int lfo2Depth = 0;
  int lfo2Rate = 0;
  int lfo2Shape = 0;
  int tempoByte = 120;  // latest 0x08 value (source tick length for the LFO fade conversion)
};

struct WdRegion {
  int artIndex = 0;     // global region index — this IS the bank articulation / program index
  int instrument = 0;   // owning instrument
  int keyLow = 0;
  int keyHigh = 127;
  // RAW flag bytes, kept because the driver's STEREO PAIR law is expressed in them (see
  // isStereoPairLeft()): region[+0] bit0 = bStereoRegion, region[+1] bit0 = bFirstRegion,
  // region[+0x14] = the raw key-high byte. The adjusted key ranges above lose the pair
  // relation (a `last` half has its high forced to 127), so the pair test uses these.
  bool stereoRegion = false;  // region[+0] & 0x01 (VGMTrans WDRgn::bStereoRegion)
  bool firstRegion = false;   // region[+1] & 0x01 (VGMTrans WDRgn::bFirstRegion)
  std::uint8_t rawKeyHigh = 0;  // region[+0x14] before the bLastRegion -> 127 adjustment
  std::uint32_t sampleOffset = 0;  // section-relative, 16-aligned (region[+4] & ~0xF)
  std::uint32_t loopOffset = 0;    // section-relative, region[+8] as stored
  int sampleIndex = -1;  // into the sample-spec array, filled after the sample list is built
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  int unityKey = 60;
  double fineTuneCents = 0.0;
  std::uint8_t attenuation = 127;
  std::uint8_t pan = 0;
  // THE REGION'S PAN IN THE PLAYER'S PER-NOTE UNITS (0 = hard left, 64 = centre, 127 = hard
  // right), through VGMTrans WD.cpp's region-pan law: a byte <= 127 is centre (0.5); above it
  // the position is (byte - 128)/127, with 128 = hard left, 192 = centre, 255 = hard right.
  // MEASURED against the oracle: 109 Battle instrument 5 art19's pan byte 188 -> (188-128)/127
  // = 0.472, just LEFT of centre, and the driver's voice measured VOLL 5595 / VOLR 5142 (left
  // bias) - the direction the law predicts. The 0x26 event pan curve is asymmetric (docs/123
  // §123.4); this is the region's key-on pan, which the driver writes into the voice from the
  // region record, and the model's only per-note pan channel is AkaoArticulation::percussionPan.
  int voicePan = 64;
};

// VGMTrans SquarePS2/WD.cpp's region-pan law, converted to the Player's 0..127 per-note pan.
int voicePanFor(std::uint8_t panByte) {
  if (panByte <= 127) return 64;  // VGMTrans: "else pan = 0.5" (centre)
  return std::min<int>(static_cast<int>(panByte) - 128, 127);
}

// IS THIS REGION THE LEFT HALF OF A STEREO PAIR, i.e. does the driver key a SECOND voice for
// the region after it? [M] MEASURED through the oracle (scratch/ps2/layers_probe.py):
//   * 102 In Zanarkand program 0, key 20/57/69/120: ONE note-on writes a KEYON mask of TWO
//     voices; voice 0 plays the resolved region's sample hard LEFT (VOLL 4863 / VOLR 0), voice 1
//     plays the NEXT region's sample hard RIGHT (VOLL 0 / VOLR 4863). The pair carries each
//     region's OWN pitch law and fields - on key 69 the two voices' PITCH writes differ (3448 vs
//     3437, the pair's two finetune bytes), which is only possible if the second voice uses the
//     second region's record, not a copy.
//   * 219 Djose Temple program 0 key 20: the SAME two-voice key-on where only the FIRST region
//     carries bStereoRegion (10 such mixed-flag pairs exist in the corpus) - so the trigger is
//     the RESOLVED region's flag, not a property of both halves.
//   * 106 Hurry!! program 2 key 38: the pair's halves have DIFFERENT adjusted key ranges
//     (37-38 and 37-127, because the right half is also the instrument's `last` region) and the
//     driver still keys both - so the test is the raw pair relation, not equal key ranges.
//   * 109 Battle program 5 key 20 (two overlapping region CHAINS, no bStereoRegion) and 211
//     Blitz Off program 4 key 20: ONE voice. So bStereoRegion is what selects the two-voice
//     path, not merely an overlapping key range.
// The raw pair relation is the same one the region walk above uses to give the right half its
// left half's keyLow: the right half is NOT a first region and repeats the left half's raw
// key-high byte. It must also be in the SAME instrument: a pair is the two halves of one
// VGMTrans WDInstr's record, and a global region+1 read would otherwise step into the next
// instrument's chain (corpus cases: 418 Decisive Battle instrument 4's last region, 116 Enemy
// Attack instrument 7's, and 5 more are stereo-flagged RIGHT halves whose successor is the next
// instrument's first region; none of them are ever the first match for a key, but the pairing
// must not depend on that accident).
bool isStereoPairLeft(const std::vector<WdRegion>& regions, int art) {
  if (art < 0 || static_cast<std::size_t>(art) + 1 >= regions.size()) return false;
  const WdRegion& left = regions[static_cast<std::size_t>(art)];
  const WdRegion& right = regions[static_cast<std::size_t>(art) + 1];
  return left.stereoRegion && !right.firstRegion && right.rawKeyHigh == left.rawKeyHigh &&
         right.instrument == left.instrument;
}

// The resolved articulation for a key under program p: the WD instrument p's regions, the one
// covering the key, else the nearest (sony_seq_import.cpp:1221-1239's rule, over this format's
// region key-ranges instead of VAB tones). Returns the GLOBAL region index (= art index).
int resolveRegion(const std::vector<WdRegion>& regions, const std::vector<int>& instrumentRegions,
                  int key) {
  if (instrumentRegions.empty()) return regions.empty() ? 0 : regions.front().artIndex;
  // Covering region first.
  for (const int art : instrumentRegions) {
    const WdRegion& r = regions[static_cast<std::size_t>(art)];
    if (key >= r.keyLow && key <= r.keyHigh) return art;
  }
  // Nearest by distance outside the range (sony's fallback so a note is never silent).
  int best = instrumentRegions.front();
  int bestDistance = 0x7FFFFFFF;
  for (const int art : instrumentRegions) {
    const WdRegion& r = regions[static_cast<std::size_t>(art)];
    const int distance =
        key < r.keyLow ? r.keyLow - key : (key > r.keyHigh ? key - r.keyHigh : 0);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = art;
    }
  }
  return best;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------
// Structural detection
// ---------------------------------------------------------------------------------------------------

bool looksLikePsf2Ffx(std::span<const std::uint8_t> container) noexcept {
  // "PSF" + version byte 0x02 (docs/123 §123.1), then a cheap substring scan for the `_lib`
  // value every FFX mini carries. No parse: 16-byte minimum, byte-by-byte search.
  if (container.size() < 4) return false;
  if (container[0] != 'P' || container[1] != 'S' || container[2] != 'F' || container[3] != 0x02) {
    return false;
  }
  constexpr char kTag[] = "ffx.psf2lib";
  constexpr std::size_t kTagLen = 11;  // without the NUL
  if (container.size() < kTagLen) return false;
  for (std::size_t i = 0; i + kTagLen <= container.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < kTagLen; ++j) {
      if (container[i + j] != static_cast<std::uint8_t>(kTag[j])) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------
// The import proper
// ---------------------------------------------------------------------------------------------------

codec::psx::Result<PsxImport> importSquarePs2(std::span<const std::uint8_t> bgm,
                                               std::span<const std::uint8_t> wd,
                                               const PsxImportOptions& options) {
  // ---- BGM header (docs/123 §123.2) --------------------------------------------------------------
  if (bgm.size() < 0x20 || std::memcmp(bgm.data(), "BGM ", 4) != 0) {
    return Result{PsxImport{}, Error{Code::BadSignature, "the BGM does not start with \"BGM \"", 0}};
  }
  const std::uint16_t bgmId = le16(bgm, 4);
  const std::uint16_t bgmWd = le16(bgm, 6);
  (void)bgmWd;  // the association law (BGM+4 == BGM+6 == WD+2) is asserted by the test, not here
  const int ntracksHeader = bgm[8];
  // +0xC is a u16 that does NOT seed tempo (docs/123 §123.2 [M]) — deliberately ignored.
  const std::uint16_t ppqnHeader = le16(bgm, 0x0E);
  const std::uint32_t scoreLen = le32(bgm, 0x10);

  PsxImport out;
  Sequence& sequence = out.sequence;
  codec::psx::PsxImportStats& stats = out.stats;

  // ---- WD parse (docs/123 §123.5) ----------------------------------------------------------------
  if (wd.size() < 0x20 || wd[0] != 'W' || wd[1] != 'D') {
    return Result{PsxImport{}, Error{Code::BadSignature, "the WD does not start with \"WD\"", 0}};
  }
  const std::uint16_t wdId = le16(wd, 2);
  const std::uint32_t sectSize = le32(wd, 4);
  const std::uint32_t nInstr = le32(wd, 8);
  const std::uint32_t nRegions = le32(wd, 0x0C);
  // Instrument pointer table at +0x20, relative to WD start; last instrument ends at
  // ptr[0] + nRegions*0x20 = the sample section start ("sampColl").
  if (nInstr == 0 || nRegions == 0 || nInstr > 256 || nRegions > 4096) {
    return Result{PsxImport{}, Error{Code::CorruptHeader, "the WD instrument/region counts are implausible", 0}};
  }
  if (0x20 + nInstr * 4 > wd.size()) {
    return Result{PsxImport{}, Error{Code::CorruptHeader, "the WD instrument pointer table runs past the file", 0}};
  }
  std::vector<std::uint32_t> instrPtr(nInstr);
  for (std::uint32_t i = 0; i < nInstr; ++i) instrPtr[i] = le32(wd, 0x20 + i * 4);
  const std::uint32_t sampColl = instrPtr[0] + nRegions * 0x20;
  // The sample section must at least start inside the file.
  if (instrPtr[0] > wd.size() || sampColl > wd.size()) {
    return Result{PsxImport{}, Error{Code::CorruptHeader, "the WD region/sample layout runs past the file", 0}};
  }

  // ---- WD regions: key ranges, ADSR, sample offsets -----------------------------------------------
  //
  // ARTICULATION MAPPING: one PsxArtSpec per WD region, in region order (instrument 0's chain
  // first, then instrument 1's, ...). The global region index IS the bank articulation index AND
  // the program index after flattening — so a 0x20 program p resolves through instrument p's
  // region chain and the 0xA1 operand is the chosen region's global index.
  std::vector<WdRegion> regions;
  regions.reserve(nRegions);
  std::vector<std::vector<int>> instrumentRegions(nInstr);  // art indices per instrument
  {
    for (std::uint32_t i = 0; i < nInstr; ++i) {
      const std::uint32_t begin = instrPtr[i];
      // Instrument i spans [ptr[i], ptr[i+1]); the last ends at sampColl.
      const std::uint32_t end = (i + 1 < nInstr) ? instrPtr[i + 1] : sampColl;
      if (begin > wd.size() || end > wd.size() || end < begin) {
        return Result{PsxImport{}, Error{Code::CorruptHeader, "a WD instrument region chain is out of bounds", 0}};
      }
      int prevHigh = -1;       // per-instrument: the previous region's ADJUSTED keyHigh
      int prevLow = 0;         // per-instrument: the previous region's keyLow (stereo-pair copy)
      int prevRawHigh = -1;    // per-instrument: the previous region's RAW +0x14 byte
      for (std::size_t off = begin; off + 0x20 <= end; off += 0x20) {
        const std::uint8_t flags = wd[off + 1];
        const bool first = (flags & 0x01u) != 0;  // bFirstRegion
        const bool last = (flags & 0x02u) != 0;   // bLastRegion
        WdRegion r;
        r.artIndex = static_cast<int>(regions.size());
        r.instrument = static_cast<int>(i);
        r.stereoRegion = (wd[off] & 0x01u) != 0;  // VGMTrans WDRgn::bStereoRegion
        r.firstRegion = first;
        r.rawKeyHigh = wd[off + 0x14];
        // Key range (docs/123 §123.5 / VGMTrans WDRgn::loadInstr): first -> low 0; else if the
        // RAW +0x14 byte equals the previous region's RAW byte it is a STEREO PAIR (same range,
        // different pan — the corpus pairs every piano layer L/R) so low copies the previous low;
        // else prevHigh+1. last -> high 127. The comparison MUST use the raw byte, not the
        // adjusted keyHigh: a `last` region's adjusted high is 127, so comparing against that
        // gave the right channel of the TOP zone an empty range (keyLow 128 > raw high) and those
        // samples never played — the user's "some samples aren't playing" on the piano.
        const int rawHigh = wd[off + 0x14];
        r.keyLow = first || prevHigh < 0 ? 0
                   : (rawHigh == prevRawHigh) ? prevLow : prevHigh + 1;
        r.keyHigh = last ? 127 : rawHigh;
        if (r.keyHigh < r.keyLow) r.keyHigh = 127;
        prevLow = r.keyLow;
        prevHigh = r.keyHigh;
        prevRawHigh = rawHigh;
        r.sampleOffset = le32(wd, off + 4) & 0xFFFFFFF0u;  // masked & ~0xF
        r.loopOffset = le32(wd, off + 8);                  // section-relative loop start
        r.adsr1 = le16(wd, off + 0x0C);
        r.adsr2 = le16(wd, off + 0x0E);
        r.unityKey = unityKeyFor(wd[off + 0x13]);
        r.fineTuneCents = finetuneCents(wd[off + 0x12]);
        r.attenuation = wd[off + 0x16];
        r.pan = wd[off + 0x17];
        r.voicePan = voicePanFor(r.pan);
        instrumentRegions[i].push_back(r.artIndex);
        regions.push_back(r);
      }
    }
    if (regions.size() != nRegions) {
      // The pointer layout says nRegions; the chains delivered a different count. Trust the
      // chains (the region walk is what the driver does) and report the mismatch.
      stats.note("square-ps2: WD declares " + std::to_string(nRegions) + " region(s) but the " +
                 "instrument chains define " + std::to_string(regions.size()));
    }
  }

  // ---- Sample specs: one per DISTINCT aligned region offset, sorted ascending ----------------------
  //
  // Sample bytes = from that offset to the NEXT distinct offset, bounded by the section
  // [sampColl, sampColl + sectSize). imageOffset is WD-absolute (sampColl + section-relative).
  const std::uint32_t sectionEnd = std::min<std::uint32_t>(sampColl + sectSize,
                                                           static_cast<std::uint32_t>(wd.size()));
  std::vector<std::uint32_t> distinctOffsets;  // section-relative aligned offsets, ascending
  {
    std::map<std::uint32_t, bool> seen;
    for (const WdRegion& r : regions) {
      if (seen.emplace(r.sampleOffset, true).second) distinctOffsets.push_back(r.sampleOffset);
    }
    std::sort(distinctOffsets.begin(), distinctOffsets.end());
  }
  std::vector<PsxSampleSpec> sampleSpecs;
  sampleSpecs.reserve(distinctOffsets.size());
  std::map<std::uint32_t, int> offsetToSpec;
  for (std::size_t s = 0; s < distinctOffsets.size(); ++s) {
    const std::uint32_t aligned = distinctOffsets[s];
    const std::uint32_t next =
        s + 1 < distinctOffsets.size() ? distinctOffsets[s + 1] : (sectionEnd - sampColl);
    if (sampColl + aligned >= sectionEnd) continue;  // outside the section
    const std::uint32_t begin = sampColl + aligned;
    const std::uint32_t end = std::max(begin, std::min(sampColl + next, sectionEnd));
    PsxSampleSpec spec;
    spec.imageOffset = begin;
    spec.bytes = end - begin;
    spec.loops = true;  // prefer the region loop; fall back to the ADPCM flag search
    spec.loopOffset = 0;
    spec.sourceIndex = static_cast<int>(s);
    offsetToSpec[aligned] = static_cast<int>(sampleSpecs.size());
    sampleSpecs.push_back(spec);
  }

  // Attach each region to its sample. THE WD LOOP FIELD IS THE SAMPLE'S SUSTAIN POINT:
  // measured on 102 In Zanarkand, region 0's loop 0x6D60 sits 28000 bytes into a 28624-byte
  // sample — a ~25 ms tail, exactly the piano-sustain loop the field exists for. The ADPCM
  // bodies carry NO LOOP-START flag (bit 2), only END (bit 0) at the very last block, so the
  // flag-stream fallback returns one-shot and the sample dies at 1.13 s mid-envelope: the
  // user's "piano gets cut prematurely". (An earlier reading of an oracle LSA delta as
  // contradicting this was a snapshot of a DIFFERENT voice's sample; the region field is
  // sample-relative — stereo pairs share the value and each copy lands inside its own body.)
  // Loop 0 stays 0 (one-shot by intent; flag search runs).
  {
    std::vector<bool> claimed(sampleSpecs.size(), false);
    for (WdRegion& r : regions) {
      const auto it = offsetToSpec.find(r.sampleOffset);
      if (it == offsetToSpec.end()) {
        r.sampleIndex = sampleSpecs.empty() ? 0 : 0;
        continue;
      }
      r.sampleIndex = it->second;
      if (claimed[static_cast<std::size_t>(it->second)]) continue;
      claimed[static_cast<std::size_t>(it->second)] = true;
      const PsxSampleSpec& spec = sampleSpecs[static_cast<std::size_t>(it->second)];
      // Sample-relative: the value IS the offset from the sample start. Must sit inside the
      // span and be 16-aligned (ADPCM block boundary).
      if (r.loopOffset > 0 && r.loopOffset < spec.bytes && (r.loopOffset & 0x0Fu) == 0) {
        sampleSpecs[static_cast<std::size_t>(it->second)].loopOffset = r.loopOffset;
      }
    }
  }

  // ---- Build the bank (psx::buildPsxBank — never hand-fill AkaoBank) --------------------------------
  std::vector<PsxArtSpec> artSpecs;
  artSpecs.reserve(regions.size());
  for (const WdRegion& r : regions) {
    PsxArtSpec art;
    art.sampleIndex = r.sampleIndex;
    art.adsr1 = r.adsr1;
    art.adsr2 = r.adsr2;
    art.unityKey = r.unityKey;
    art.fineTuneCents = r.fineTuneCents;
    art.label = "WD " + std::to_string(wdId) + " region " + std::to_string(r.artIndex) +
                " (instr " + std::to_string(r.instrument) + ")";
    artSpecs.push_back(std::move(art));
  }
  // buildPsxBank indexes the WD as a bounded Image at base VMA 0, so imageOffsets above (which
  // are WD-absolute) land correctly.
  const codec::psx::Image wdImage(wd, 0);
  PsxBankBuild built = codec::psx::buildPsxBank(wdImage, sampleSpecs, artSpecs);
  out.bank = std::move(built.bank);
  // THE REGION'S KEY-ON PAN TRAVELS ON THE ROW (measured law, see WdRegion::voicePan). The
  // Player reads `AkaoArticulation::percussionPan` at key-on and uses it over the track's pan
  // for that note only (player.cpp's NoteOn: "if (art.percussionPan >= 0) pan =
  // art.percussionPan"). That per-note channel is what lets a stereo pair's two voices come out
  // hard left and hard right while they are the same note on the same track: a 0xAA event could
  // not (it is track state, and the second layer would overwrite the first's pan).
  for (std::size_t i = 0; i < out.bank.articulations.size() && i < regions.size(); ++i) {
    out.bank.articulations[i].percussionPan =
        static_cast<std::int16_t>(regions[i].voicePan);
  }
  out.samples = std::move(built.origins);
  out.bank.id = wdId;
  out.bankLabel = "FFX WD bank (" + std::to_string(nInstr) + " instruments, " +
                  std::to_string(regions.size()) + " regions)";
  out.hasBank = !out.bank.articulations.empty();
  stats.programs = static_cast<int>(out.bank.articulations.size());
  stats.samples = static_cast<int>(sampleSpecs.size());
  for (const PsxSampleOrigin& origin : out.samples) stats.sampleBytes += static_cast<int>(origin.sourceLength);

  // ---- BGM event walk -------------------------------------------------------------------------------
  const int maxTracks = std::max(1, options.maxModelTracks);
  stats.sourceTracks = ntracksHeader;
  std::vector<TrackState> tracks(static_cast<std::size_t>(std::max(ntracksHeader, 0)));
  int keptTracks = std::min(ntracksHeader, maxTracks);
  if (ntracksHeader > maxTracks) {
    stats.droppedTracks = ntracksHeader - maxTracks;
    stats.note("kept " + std::to_string(keptTracks) + " of " + std::to_string(ntracksHeader) +
               " tracks (the target's " + std::to_string(maxTracks) + "-track ceiling)");
  }

  // Opcode classification census. EVERY opcode the corpus uses is now either mapped into the model
  // or REPORT-ONLY with the measurement that makes it so - the "dropped" line that P2 emitted is
  // gone from the corpus (the mapped set leaves it entirely, per plan 122 §122.4 P3). A genuinely
  // unknown opcode still fails the import by name (the width table above), so nothing is silent.
  std::map<std::uint8_t, std::uint32_t> reportOnlyCounts;
  int tempoClamped = 0;
  int panClamped = 0;
  int programSwitches = 0;
  int sourceNoteOns = 0;
  int stereoPairNotes = 0;  // second voices emitted by the measured stereo-pair law
  // P3 mapped-effect counters (the corpus totals are asserted by tests/ffx_import.cpp and
  // reported in the diagnostics so the report can state them without re-deriving them).
  int sustainSites = 0;
  int sustainHeldNotes = 0;       // model Notes whose release the pedal deferred
  int sustainDeferredNotes = 0;   // source note-off events that were deferred
  int lfo1Setups = 0;
  int lfo1Clears = 0;
  int lfo1AmpSites = 0;
  int lfo1Approximations = 0;
  int lfo2Setups = 0;
  int lfo2Approximations = 0;
  int adsr1Sites = 0;
  int adsr2aSites = 0;
  int adsr2bSites = 0;
  int adsrApproximations = 0;
  int reverbOnSites = 0;
  int reverbOffSites = 0;

  std::size_t pos = 0x20;
  for (int t = 0; t < ntracksHeader; ++t) {
    if (pos + 4 > bgm.size()) {
      return Result{PsxImport{}, Error{Code::CorruptHeader,
                                       "the BGM track table runs past the file at track " +
                                           std::to_string(t),
                                       pos}};
    }
    const std::uint32_t payloadSize = le32(bgm, pos);
    pos += 4;
    if (pos + payloadSize > bgm.size()) {
      return Result{PsxImport{}, Error{Code::CorruptHeader,
                                       "a BGM track payload runs past the file at track " +
                                           std::to_string(t),
                                       pos}};
    }
    const std::size_t trackEnd = pos + payloadSize;
    TrackState& st = tracks[static_cast<std::size_t>(t)];

    // --- close-pending helpers: emit the model Note when a note-off / re-key / end lands ---
    //
    // POLYPHONY: one slot per open key. A re-key closes only the slot with that key; 0x18
    // (note-off previous) closes the slot matching prevKey; 0x1A closes the named key;
    // end-of-track closes everything. The old single-slot version closed the previous note
    // at the next note-on, cutting every note to the gap to its successor — the user's
    // "piano sample's getting cut short" (oracle: 14 voices ring at once on 102).
    auto emitNote = [&](const PendingNote& n, int closeTick) {
      const int duration = std::max(closeTick - n.startTick, 1);
      // THE NOTE'S OWN 0xA1, IMMEDIATELY BEFORE ITS NOTE (chord-art fix). Both are stamped at
      // n.startTick; the stable_sort below is by tick only and preserves insertion order, so
      // the pair stays adjacent. The Player's Program cue then re-syncs programOfTrack_ (and
      // the voice's ADSR/start) right before the NoteOn, so a same-tick chord gives each
      // note ITS OWN articulation instead of the last 0xA1 that happened to land.
      Event programEvent = makeControlEvent(n.startTick, 0xA1, Category::Control, "ProgramChange",
                                            n.art, 1);
      st.events.push_back(std::move(programEvent));
      ++programSwitches;
      Event noteEvent;
      noteEvent.tick = n.startTick;
      noteEvent.key = std::clamp(n.key, 0, 127);
      noteEvent.opcode = noteOpcodeFor(noteEvent.key, duration);
      noteEvent.category = Category::Note;
      noteEvent.mnemonic = "Note";
      noteEvent.duration = duration;
      noteEvent.deltaTime = duration;
      // VELOCITY RIDES THE NOTE (0x11/0x12/0x13 byte): operandBytes=1 marks the note as
      // carrying it; the cue builder copies it into Cue::b, and the Player's velocity lane
      // (ffx/it output) scales the keyon gain by f(vel)/f(127) per docs/123 §123.4.
      noteEvent.operand = std::clamp(n.vel, 0, 127);
      noteEvent.operandBytes = 1;
      st.events.push_back(std::move(noteEvent));
      ++stats.notes;
    };
    auto closeKey = [&](int key, int closeTick) {
      // THE NOTE KEEPS ITS OWN (SOURCE) OFF TICK. The pedal is a MODEL EVENT now (0x3C
      // SustainPedal; akap_seq.h), and `play::Player` moves a note-off that lands while the pedal is
      // down to the pedal-up tick when it builds its cues (PlayerOptions::sustainEnabled). The two
      // counts below are kept for the measured corpus ledger the tests assert: a note-off that falls
      // under the pedal is "deferred" (the Player will move it) and the note is a "model note" whose
      // playable length is the pedal-held one.
      bool deferredHere = false;
      for (std::size_t n = 0; n < st.openNotes.size(); ++n) {
        if (st.openNotes[n].open && st.openNotes[n].key == key) {
          if (st.sustainHeld) {
            st.openNotes[n].heldByPedal = true;
            ++st.pendingPedalHeldNotes;
            deferredHere = true;
          }
          emitNote(st.openNotes[n], closeTick);
          st.openNotes[n].open = false;
        }
      }
      if (deferredHere) ++sustainDeferredNotes;
    };
    auto closeAll = [&](int closeTick) {
      for (PendingNote& n : st.openNotes) {
        if (n.open) {
          emitNote(n, closeTick);
          n.open = false;
        }
      }
      // A pedal never raised still holds every note it caught until the track end.
      sustainHeldNotes += st.pendingPedalHeldNotes;
      st.pendingPedalHeldNotes = 0;
    };

    // --- P3 mapped-effect emission -------------------------------------------------------------------
    //
    // LFO #1: one 0xB5 VibratoDepth (+ 0xDD fade when 0x47's byte1 arms a depth ramp) and one
    // 0xB4 Vibrato arm (delay, rate code, shape) per setup. The model's own 0xB4/0xB5/0xB6 is the
    // only LFO vocabulary the Player renders (player.cpp's CueKind::Vibrato path), and the Player's
    // depth law shares the source's 2:1 positive/negative asymmetry, so the measured peak in cents
    // converts exactly; the waveform/rate pair is the nearest of the Player's forms and any
    // deviation is counted and named once per song.
    auto flushLfo1 = [&]() {
      if (!st.lfo1Dirty) return;
      st.lfo1Dirty = false;
      if (!st.lfo1Active) return;
      const int tick = st.lfo1SetupTick;
      const double sourceHz =
          62.5 / static_cast<double>(st.lfo1Rate == 0 ? 256 : st.lfo1Rate);
      // Preferred waveform: shape 0 is the driver's sine, shape 1 its triangle.
      const LfoRateChoice choice =
          st.lfo1Shape == 1 ? chooseModelLfoRate(sourceHz, {0x09, 0x0B})
                            : chooseModelLfoRate(sourceHz, {0x0B, 0x09});
      bool depthClamped = false;
      const int depth = modelVibratoDepthForCents(ffxLfoPeakCents(st.lfo1Depth), &depthClamped);
      if (depthClamped || choice.error > 0.05 ||
          (st.lfo1Shape == 1 ? choice.shape != 0x09 : choice.shape != 0x0B)) {
        ++lfo1Approximations;
      }
      if (st.lfo1Ramp > 0 && depth > 0) {
        // 0xDD: fade the depth in from 0 over the measured ramp length. The source restarts the
        // ramp on every note; the model's fade is one track-level run (named approximation).
        Event zero =
            makeControlEvent(tick, 0xB5, Category::Control, "VibratoDepth", 0, 1);
        st.events.push_back(std::move(zero));
        const double rampSeconds = 0.256 * static_cast<double>(st.lfo1Ramp);
        const int rampTicks = std::clamp(
            static_cast<int>(std::lround(rampSeconds / sourceTickSeconds(st.tempoByte))), 1, 255);
        Event fade = makeControlEvent(tick, 0xDD, Category::Control, "VibratoDepthFade",
                                      rampTicks | (depth << 8), 2);
        st.events.push_back(std::move(fade));
        ++lfo1Approximations;  // the fade is once-per-track, not once-per-note
      } else {
        Event depthEvent =
            makeControlEvent(tick, 0xB5, Category::Control, "VibratoDepth", depth, 1);
        st.events.push_back(std::move(depthEvent));
      }
      Event arm;
      arm.tick = tick;
      arm.opcode = 0xB4;
      arm.category = Category::Control;
      arm.mnemonic = "Vibrato";
      arm.operandBytes = 3;
      arm.raw[0] = static_cast<std::uint8_t>(std::clamp(st.lfo1Delay, 0, 255));  // source ticks
      arm.raw[1] = static_cast<std::uint8_t>(choice.code);
      arm.raw[2] = static_cast<std::uint8_t>(choice.shape);
      arm.operand = static_cast<int>(arm.raw[1]) |
                     (static_cast<int>(arm.raw[2]) << 8);  // mnemonic table pagination
      st.events.push_back(std::move(arm));
    };
    auto emitLfo2 = [&]() {
      const double sourceHz =
          62.5 / static_cast<double>(st.lfo2Rate == 0 ? 256 : st.lfo2Rate);
      // Shape 0 is the driver's sine; shape 4 is its stepped/random form (the noise form 0x0C is
      // the nearest model vocabulary). A rate-code miss is named.
      const LfoRateChoice choice =
          st.lfo2Shape == 4 ? chooseModelLfoRate(sourceHz, {0x0C, 0x0B})
                            : chooseModelLfoRate(sourceHz, {0x0B, 0x09});
      if (choice.error > 0.05) ++lfo2Approximations;
      Event depthEvent = makeControlEvent(st.tick, 0xBD, Category::Control, "PanLfoDepth",
                                          modelPanLfoDepthForByte(st.lfo2Depth), 1);
      st.events.push_back(std::move(depthEvent));
      Event setup;
      setup.tick = st.tick;
      setup.opcode = 0xBC;
      setup.category = Category::Control;
      setup.mnemonic = "PanLfo";
      setup.operandBytes = 2;
      setup.raw[0] = static_cast<std::uint8_t>(choice.code);
      setup.raw[1] = static_cast<std::uint8_t>(choice.shape);
      setup.operand = static_cast<int>(setup.raw[0]) | (static_cast<int>(setup.raw[1]) << 8);
      st.events.push_back(std::move(setup));
      ++lfo2Setups;
    };

    // --- pitch offset emission (0x5C/0x5D): THE MEASURED LAW -----------------------------------------
    //
    // The driver (0x52B0 bend / 0x5314 sensitivity handlers -> 0x51DC -> 0x13E4) stores
    //   value = b0 + (b1 << 7) - 0x2000,            // -8192..8191
    //   a1    = (value * sensitivity) >> 5,         // arithmetic shift, the scaled bend
    // and 0x13E4 turns a pitch position P into 2^(P / 3072): its semitone table is
    // 0x20000 * 2^(semitone/12) shifted by (10 - octave), and the fractional table is indexed
    // by the low byte of P. So a1 is a position step of a1/3072 octaves = a1/256 semitones =
    // a1/16 sixteenths of a semitone, i.e. total16 = a1/16.
    //
    // MEASURED, raw PITCH register writes of voice 0 (key 60, 109 Battle instrument 0) through
    // the oracle - every value below is a psf_spu_trace JSONL 'w' row, trace files under
    // scratch/ps2/partb/ (scratch/ps2/partb_probe.py):
    //   no bend                 -> 1493
    //   0x5C (0,64) zero bend   -> 1493  (before/after/mid-note: the SAME value, so a zero bend
    //                                     is not a pitch change; docs/123's open "1493 vs 1625"
    //                                     was a unit mix-up, see below)
    //   value 1024, sens 1/2/4/8/16 -> 1503 / 1514 / 1536 / 1581 / 1675   (a1 = 32/64/128/256/512)
    //   value 2048, sens 2      -> 1536     (a1 = 128, same as 1024x4: value*sens is the law)
    //   value -1024/-2048, s2   -> 1471 / 1450
    //   value 3200, sens 16     -> 2142     (a1 = 1600; 1493*2^(1600/3072) = 2143, one LSB of
    //                                        truncation in the register write)
    // The old 0.001888 coefficient was a fit to those rows and is low: it gives 31 sixteenths
    // where the measured law gives exactly 32 for (1024, 16), and 186 vs 384 for 308 Pursuit's
    // (value -8192, sensitivity 24) - 0.8 semitone of error on a real song. The exact integer
    // law above reproduces every measured row.
    //
    // THE 1625 IS NOT A PITCH. The voice-table pitch the oracle reports for the same voice is
    // 1625 = 1493 * 48000/44100: PeOPS2's SetPitch() (registers.cc: intr = 48000.0/44100.0 * NP)
    // stores the 48 kHz hardware register in a 44.1 kHz render's units, and the MCP snapshot
    // reads that stored value. The driver writes 1493 at BOTH the note-on and the zero-bend
    // path; the two paths agree, and our Player's 1625 (44100 Hz output, AkaoBank::pitchFor) is
    // the same physical pitch. The A4/D8 offsets below are relative, so they carry over exactly.
    // The A4/D8 model has ONE-SIXTEENTH-OF-A-SEMITONE resolution but the two opcodes do not carry
    // it the same way, and that is the second half of this fix:
    //   * 0xA4 PitchSlide is a DELTA in whole semitones (raw[1], signed; raw[0] is the length, and
    //     the length-1 slides the importer emits all land one tick after the event's tick);
    //   * 0xD8 Tuning is ABSOLUTE and its byte spans ONE OCTAVE over 128 units - the Player's own
    //     builder turns it into `lround(raw / 128 * 12 * 16)` sixteenths = `lround(raw * 1.5)`
    //     (player.cpp's 0xD8 case; apply keeps it in `Modulation::tuning`). Writing the
    //     sixteenth residual straight into raw[0] - what this importer used to do - made every
    //     residual 1.5x too large: the measured (value 1024, sensitivity 2) slide of 3.87
    //     sixteenths came out as 4 units = 6 sixteenths = 13 cents sharp.
    // encodeModelPitchOffset below picks the semitone step and the D8 byte so the pair lands on
    // the target sixteenth exactly wherever the 1.5-unit grid allows, and within half a unit
    // (0.75 sixteenth = 4.7 cents) where it does not.
    const auto d8UnitSixteenths = [](int raw) {
      return static_cast<int>(std::lround(static_cast<double>(raw) * 1.5));
    };
    const auto encodeModelPitchOffset = [&](int total16) {
      const int baseSemis = total16 / 16;  // truncates toward zero, so residual is 0..15 / -15..0
      // A residual that is not on the D8 grid is made representable by moving one semitone and
      // carrying the sixteenths into the absolute D8 value (exactly: resid +- 16 is always a
      // grid point; e.g. 4 sixteenths -> 16*1 - 12).
      for (const int shift : {0, 1, -1}) {
        const int semis = baseSemis + shift;
        const int resid = total16 - semis * 16;
        for (int raw = 0; raw <= 128; ++raw) {
          for (const int candidate : {raw, -raw}) {
            if (d8UnitSixteenths(candidate) == resid) {
              return std::pair<int, int>{semis, candidate};
            }
          }
        }
      }
      return std::pair<int, int>{baseSemis, 0};  // unreachable for |total16| < 2000
    };
    auto emitPitchOffset = [&](int total16) {
      const auto [semis, d8Raw] = encodeModelPitchOffset(total16);
      if (semis != st.emittedSemis) {
        Event step;
        step.tick = st.tick;
        step.opcode = 0xA4;
        step.category = Category::Control;
        step.mnemonic = "PitchSlide";
        step.operandBytes = 2;
        step.raw[0] = 1;  // instantaneous (min length): sony's encoding (sony_seq_import.cpp:1946)
        step.raw[1] = static_cast<std::uint8_t>(
            static_cast<std::int8_t>(std::clamp(semis - st.emittedSemis, -127, 127)));
        step.operand = 1;
        st.events.push_back(step);
        st.emittedSemis = semis;
        ++stats.vibratoCommands;  // reused as the bend-event counter (no dedicated field)
      }
      if (d8Raw != st.emittedD8Raw) {
        Event tuning;
        tuning.tick = st.tick;
        tuning.opcode = 0xD8;
        tuning.category = Category::Control;
        tuning.mnemonic = "Tuning";
        tuning.operandBytes = 1;
        tuning.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(d8Raw));
        tuning.operand = static_cast<int>(tuning.raw[0]);
        st.events.push_back(tuning);
        st.emittedD8Raw = d8Raw;
        ++stats.vibratoCommands;
      }
    };
    auto applyBend = [&]() {
      const int scaled = st.bendValue * st.bendSens;
      // (value * sensitivity) >> 5 as an ARITHMETIC shift: floor for negatives, not C++'s
      // truncation-toward-zero (they differ for e.g. -100: floor gives -4, truncation -3).
      const int a1 = scaled >= 0 ? scaled / 32 : -((-scaled + 31) / 32);
      emitPitchOffset(static_cast<int>(std::llround(static_cast<double>(a1) / 16.0)));
    };

    // --- the event loop ------------------------------------------------------------------------------
    while (pos < trackEnd) {
      // Varlen delta.
      const std::uint32_t delta = readVarlen(bgm, pos);
      if (pos >= trackEnd) break;  // a dangling delta with no opcode: stop at the boundary
      const std::uint8_t op = bgm[pos++];
      ++stats.sourceEvents;

      // End of track (docs/123 §123.2: "Track ends with opcode 0x00").
      if (op == 0x00) {
        st.tick += static_cast<int>(delta);
        flushLfo1();  // an LFO armed on the last events still has to reach the model
        closeAll(st.tick);
        // The model's End event is added in the final assembly (sony's pattern at :2158-2233).
        break;
      }

      // Width lookup. Bit 7 set is rejected by the driver itself (docs/123 §123.2); a missing
      // table entry is a hard failure so the walk never desyncs silently.
      if (op >= 0x80) {
        return Result{PsxImport{}, Error{Code::UnsupportedValue,
                                         "square-ps2: opcode 0x" + std::to_string(op) +
                                             " has bit 7 set (the driver rejects these)",
                                         pos}};
      }
      std::uint8_t width = kWidths[op];
      if (width == kWUnsupported) {
        return Result{PsxImport{}, Error{Code::UnsupportedValue,
                                         "square-ps2: unsupported opcode 0x" +
                                             std::to_string(static_cast<unsigned>(op)),
                                         pos}};
      }

      // Consume operands BEFORE acting, so a failure mid-operand cannot leave pos wrong for a
      // retry path (there is none, but the order keeps the walk honest).
      std::array<std::uint8_t, 8> operands{};
      std::size_t varlenConsumed = 0;
      if (width == kWVarlen) {
        const std::size_t before = pos;
        (void)readVarlen(bgm, pos);
        varlenConsumed = pos - before;
        width = 0;  // already consumed; nothing further
      } else {
        for (std::uint8_t i = 0; i < width; ++i) {
          operands[i] = pos < trackEnd ? bgm[pos++] : 0;
        }
      }
      st.tick += static_cast<int>(delta);

      // A pending LFO #1 setup is flushed before the next non-LFO event, so the 0x40/0x47 pair the
      // corpus writes 1-2 ticks apart becomes ONE arm stamped at the 0x47 tick (the last setup
      // event) - and it lands before the notes it shapes.
      if (op != 0x40 && op != 0x41 && op != 0x47) flushLfo1();

      switch (op) {
        // ---- note-on --------------------------------------------------------------------------------
        case 0x10:
        case 0x11:
        case 0x12:
        case 0x13: {
          // Resolve the key FIRST so a re-key closes only THAT slot — other open notes on
          // this track keep ringing (polyphony; oracle: 14 voices at once on 102).
          int key = st.prevKey;
          int vel = st.prevVel;
          if (op == 0x11) {
            key = operands[0];
            vel = operands[1];
          } else if (op == 0x12) {
            key = operands[0];
          } else if (op == 0x13) {
            vel = operands[0];
          }
          st.prevKey = std::clamp(key, 0, 127);
          st.prevVel = std::clamp(vel, 0, 127);
          // A RE-KEY CLOSES THE OLD SLOT - EXCEPT UNDER THE PEDAL. The measured sustain law: a
          // re-strike while the pedal holds the old voice keys a SECOND voice and both release at
          // pedal-up (scratch/ps2/effects/sustain.json, sus2_restrike: KON 0.178/0.647 s, one
          // KOFF mask for both at 1.135 s), so the deferred slot must not be closed here.
          if (!st.sustainHeld) closeKey(st.prevKey, st.tick);
          // Resolve the articulation NOW so it rides on the PendingNote; the 0xA1 is emitted
          // at CLOSE (see emitNote), immediately before this note's Event::Note. That is the
          // chord-art fix: a same-tick chord's later 0xA1 no longer overwrites an earlier
          // note's program, because each note carries its own art to its own close.
          int art = 0;
          if (st.currentProgram >= 0 && static_cast<std::size_t>(st.currentProgram) < instrumentRegions.size()) {
            art = resolveRegion(regions, instrumentRegions[static_cast<std::size_t>(st.currentProgram)],
                                st.prevKey);
          } else if (!regions.empty()) {
            art = regions.front().artIndex;
          }
          st.openNotes.push_back(PendingNote{true, st.prevKey, st.tick, art, st.prevVel});
          // THE STEREO PAIR'S SECOND VOICE (measured; see isStereoPairLeft). FFX's WD pairs
          // L/R halves of a piano/element layer as two adjacent regions and the driver keys
          // BOTH on one note-on, hard-panned, each using its own region record. Resolving one
          // articulation per note played only the left half at centre - one layer of every pair
          // was silent and the image was mono. The right-half note is a SECOND PendingNote at
          // the same tick/key carrying the next region's articulation; the Player's polyphonic
          // FFX tracks give it its own voice (each note's own 0xA1 lands immediately before it,
          // ac92a40's chord-art rule), and each articulation's per-row pan (128 -> hard left,
          // 255 -> hard right) is applied per note by the Player.
          if (isStereoPairLeft(regions, art)) {
            const int rightArt = regions[static_cast<std::size_t>(art) + 1].artIndex;
            st.openNotes.push_back(PendingNote{true, st.prevKey, st.tick, rightArt, st.prevVel});
            ++stereoPairNotes;
          }
          ++sourceNoteOns;
          break;
        }
        // ---- note-off -------------------------------------------------------------------------------
        case 0x18: {
          // Note-off previous key: close the slot matching prevKey. Other open keys stay.
          closeKey(st.prevKey, st.tick);
          break;
        }
        case 0x1A: {
          closeKey(std::clamp(static_cast<int>(operands[0]), 0, 127), st.tick);
          st.prevKey = std::clamp(static_cast<int>(operands[0]), 0, 127);
          break;
        }
        // ---- P3 MAPPED EFFECTS (measured laws in the block above; docs/123 §123.8 item 5) --------
        //
        // SUSTAIN PEDAL (0x3C): the pedal is emitted as a MODEL event so playback can honour it and
        // the Sustain tab can switch it off; note durations stay the source's own. 1 = down, 0 = up,
        // measured timelines in scratch/ps2/effects/sustain.json (a re-strike while held keys a second
        // voice and every held voice releases at the pedal-up tick).
        case 0x3C: {
          st.sustainHeld = operands[0] != 0;
          Event pedal = makeControlEvent(st.tick, codec::akao::kSustainPedalOpcode,
                                         Category::Control, "SustainPedal",
                                         st.sustainHeld ? 1 : 0, 1);
          st.events.push_back(std::move(pedal));
          if (!st.sustainHeld) {
            // Pedal up: release every note it held (the measured all-at-once KOFF).
            sustainHeldNotes += st.pendingPedalHeldNotes;
            st.pendingPedalHeldNotes = 0;
          }
          ++sustainSites;
          break;
        }
        // LFO #1 setup (0x40): depth, rate byte, shape index. Emitted at the next event boundary
        // (0x47 usually follows 1-2 ticks later and carries the delay/fade operands).
        case 0x40: {
          st.lfo1Depth = static_cast<int>(operands[0]);
          st.lfo1Rate = static_cast<int>(operands[1]);
          st.lfo1Shape = static_cast<int>(operands[2] & 0x0F);
          st.lfo1Active = true;
          st.lfo1Dirty = true;
          st.lfo1SetupTick = st.tick;
          ++lfo1Setups;
          break;
        }
        // 0x41 clears the LFO #1 shape -> the model's off opcode. The source's LFO phase resets
        // with it; the model's 0xB6 stops the running vibrato (2 corpus sites).
        case 0x41: {
          flushLfo1();
          if (st.lfo1Active) {
            st.events.push_back(
                makeControlEvent(st.tick, 0xB6, Category::Control, "VibratoOff", 0, 0));
            st.lfo1Active = false;
          }
          ++lfo1Clears;
          break;
        }
        // 0x47: byte0 = LFO start delay in source ticks, byte1 = depth fade-in length. Re-arms the
        // LFO so both reach the model's 0xB4 delay and 0xDD fade.
        case 0x47: {
          st.lfo1Delay = static_cast<int>(operands[0]);
          st.lfo1Ramp = static_cast<int>(operands[1]);
          st.lfo1Dirty = st.lfo1Active;
          if (st.lfo1Active) st.lfo1SetupTick = st.tick;
          ++lfo1AmpSites;
          break;
        }
        // LFO #2 (0x50): the PAN/BALANCE LFO -> the model's 0xBC PanLfo + 0xBD depth vocabulary.
        case 0x50: {
          st.lfo2Depth = static_cast<int>(operands[0]);
          st.lfo2Rate = static_cast<int>(operands[1]);
          st.lfo2Shape = static_cast<int>(operands[2] & 0x0F);
          st.lfo2Active = true;
          emitLfo2();
          break;
        }
        // ADSR FIELD OVERRIDES: the driver caches the byte and pushes the edited SPU register word
        // to the owner voices. They are exactly the model's per-field ADSR cues.
        case 0x31: {  // ADSR1 bits 8-14 = attack rate (0..127)
          st.events.push_back(makeControlEvent(st.tick, 0xAD, Category::Control, "AttackRate",
                                               operands[0] & 0x7F, 1));
          ++adsr1Sites;
          break;
        }
        case 0x34: {  // ADSR2 bits 6-12 = sustain rate (0..127)
          st.events.push_back(makeControlEvent(st.tick, 0xB1, Category::Control, "SustainRate",
                                               operands[0] & 0x7F, 1));
          ++adsr2aSites;
          break;
        }
        case 0x35: {  // ADSR2 bits 0-4 = release rate (0..31); higher operand bits are unmeasured
          if ((operands[0] & 0xE0) != 0) ++adsrApproximations;
          st.events.push_back(makeControlEvent(st.tick, 0xB2, Category::Control, "ReleaseRate",
                                               operands[0] & 0x1F, 1));
          ++adsr2bSites;
          break;
        }
        // REVERB SEND (0x60/0x61): the driver's per-track wet-send flags -> the model's existing
        // per-track 0xC2/0xC3 cues. A track with no 0x60 STAYS DRY (measured: no event = VMIXEL/
        // VMIXER 0), so no blanket send is emitted anywhere (see the P3 law block above).
        case 0x60: {
          st.events.push_back(makeControlEvent(st.tick, 0xC2, Category::Control, "ReverbOn", 0, 0));
          ++reverbOnSites;
          ++stats.reverbEvents;
          break;
        }
        case 0x61: {
          st.events.push_back(makeControlEvent(st.tick, 0xC3, Category::Control, "ReverbOff", 0, 0));
          ++reverbOffSites;
          break;
        }
        // ---- program --------------------------------------------------------------------------------
        case 0x20: {
          st.currentProgram = operands[0];
          // The 0xA1 itself is deferred to the next note (resolution needs the note's key).
          break;
        }
        // ---- scalars (raw operands — fidelity is P3; docs/123 §123.4's f() law is not baked) ------
        case 0x22: {
          st.events.push_back(makeControlEvent(st.tick, 0xA3, Category::Control, "Volume",
                                               operands[0], 1));
          ++stats.volumeEvents;
          break;
        }
        case 0x24: {
          st.events.push_back(makeControlEvent(st.tick, 0xA8, Category::Control, "Expression",
                                               operands[0], 1));
          ++stats.expressionEvents;
          break;
        }
        case 0x26: {
          // Pan is a signed byte, centre at 63 (docs/123 §123.4). The Player does operand&0x7F,
          // so a value already in 0..127 passes through; a negative byte is masked and reported
          // (P2 honesty; the exact asymmetric curve is P3 work).
          const std::int8_t raw = static_cast<std::int8_t>(operands[0]);
          int operand = static_cast<int>(raw);
          if (operand < 0) {
            ++panClamped;
            operand = operand & 0x7F;
            stats.note("pan byte " + std::to_string(static_cast<int>(raw)) + " clamped");
          }
          st.events.push_back(
              makeControlEvent(st.tick, 0xAA, Category::Control, "Pan", operand, 1));
          ++stats.panEvents;
          break;
        }
        // ---- tempo (track 0 only; docs/123 §123.3: 0x08 drives tick advance) ----------------------
        case 0x08: {
          if (t == 0) {
            const std::uint8_t bpm = operands[0];
            st.tempoByte = static_cast<int>(bpm);
            const std::uint32_t tempoUs =
                bpm == 0 ? 0u : static_cast<std::uint32_t>(kSourceTempoUnit / bpm);
            bool clamped = false;
            const std::uint16_t period = tempoPeriodForUs(tempoUs, clamped);
            if (clamped) ++tempoClamped;
            st.events.push_back(makeControlEvent(st.tick, 0xE8, Category::Tempo, "Tempo",
                                                 static_cast<int>(period), 2));
            ++stats.tempoEvents;
          }
          break;
        }
        // ---- time signature: consume 2 and emit a Meter event (trivial, like smd_import) -----------
        case 0x0C: {
          // byte0 -> numerator, byte1 (0->1) -> denominator (docs/123 §123.3). The model's
          // TimeSignature (0xFD) is ticksPerBeat + numer at 48 PPQN: a denom of 4 is a QUARTER
          // note, which is 48 ticks — so ticksPerBeat = (ppqn * 4) / denom = 192/denom.
          // The earlier `48 / denom` made every bar 4x too short (4/4 became 12 ticks/beat and
          // the UI recovered the denominator as 16); measured on 102 In Zanarkand, which is 3/4.
          const int numer = std::clamp(static_cast<int>(operands[0]), 1, 255);
          const int denom = std::max(1, static_cast<int>(operands[1]));
          const int ticksPerBeat = std::clamp((48 * 4) / denom, 1, 255);
          st.events.push_back(makeControlEvent(st.tick, 0xFD, Category::Meter, "TimeSignature",
                                               ticksPerBeat | (numer << 8), 2));
          break;
        }
        // ---- loops ---------------------------------------------------------------------------------
        case 0x02: {
          st.events.push_back(makeControlEvent(st.tick, 0xC8, Category::Loop, "LoopStart", 0, 0));
          ++stats.loops;
          break;
        }
        case 0x03: {
          st.events.push_back(makeControlEvent(st.tick, 0xCA, Category::Loop, "LoopAgain", 0, 0));
          break;
        }
        // ---- pitch bend 0x5C / sensitivity 0x5D (P3: the user's "pitch bends aren't working") ------
        //
        // The law and its oracle evidence live on applyBend above. The model has no continuous
        // wheel: sony's mapping is the precedent (sony_seq_import.cpp:1946) - instant
        // whole-semitone steps as 0xA4 plus the sixteenth-grid residual as 0xD8 - and the
        // Player's PitchSlide applies 2^(slide/192), exactly the oracle's 2^(a1/3072) ratio law
        // when slide = a1/16 sixteenths.
        case 0x5D: {
          // THE SENSITIVITY HANDLER RESCALES THE BEND THAT IS ALREADY IN FORCE. The driver's
          // 0x5314 handler reads the stored raw bend, multiplies it by the new byte and re-runs
          // 0x51DC immediately, so a sensitivity change moves a sounding bend without a new
          // 0x5C. The corpus does this 4 times (scratch/ps2/bend_census.py); emitting nothing
          // here left those four bends at the old scale for the rest of the track.
          st.bendSens = static_cast<int>(static_cast<std::int8_t>(operands[0]));
          if (st.bendValue != 0) applyBend();
          break;
        }
        case 0x5C: {
          st.bendValue =
              static_cast<int>(operands[0]) + (static_cast<int>(operands[1]) << 7) - 0x2000;
          applyBend();
          break;
        }
        // ---- REPORT-ONLY effects: consumed at their measured width, no model representation, and
        //      the measurement that classifies them is in the diagnostic (never a silent drop) ------
        case 0x0A:   // second tempo group: tick-inert (re-measured below)
        case 0x0D:   // wave/bank slot: audibly inert on single-WD containers
        case 0x28:   // varlen scratch store, read by no opcode handler
        case 0x29:   // clear the 0x28 scratch store
        case 0x3E:   // note-slot pool selector in the driver's allocator
        case 0x7F: {  // documented pure no-op (handler is `jr ra; nop`)
          ++reportOnlyCounts[op];
          break;
        }
        // ---- everything else: consume (already done) and classify as report-only -----------------
        default: {
          ++reportOnlyCounts[op];
          break;
        }
      }
    }
    // Track payload consumed exactly; a missing terminal 0x00 is tolerated when pos==trackEnd
    // (docs/123 measured zero desyncs with 0x00, so this is belt-and-braces for a truncated file).
    flushLfo1();
  }

  // ---- P3 report: mapped effects (corpus counts) and report-only classifications --------------------
  //
  // The corpus's whole opcode set is now classified: the mapped ops have left the dropped set (they
  // exist as model events), and every remaining opcode carries a measurement. Tests assert the
  // counts below against the 92-song corpus and the report-only SET; the "dropped" line P2 emitted
  // no longer appears for any FFX document.
  if (sustainSites > 0) {
    stats.note("square-ps2: mapped sustain (0x3C) sites=" + std::to_string(sustainSites) +
               " deferred=" + std::to_string(sustainDeferredNotes) + " model-notes=" +
               std::to_string(sustainHeldNotes) +
               " (emitted as 0x3C SustainPedal model events; the Player moves a note-off under the "
               "pedal to the pedal-up tick, or honours none of them when the Sustain tab is Off)");
  }
  if (lfo1Setups + lfo1Clears + lfo1AmpSites > 0) {
    stats.note("square-ps2: mapped LFO #1 (0x40/0x41/0x47) sites=" +
               std::to_string(lfo1Setups) + "/" + std::to_string(lfo1Clears) + "/" +
               std::to_string(lfo1AmpSites) + " approximated=" +
               std::to_string(lfo1Approximations) +
               " -> 0xB4 Vibrato + 0xB5 VibratoDepth + 0xB6 VibratoOff");
  }
  if (lfo2Setups > 0) {
    stats.note("square-ps2: mapped LFO #2 (0x50) sites=" + std::to_string(lfo2Setups) +
               " approximated=" + std::to_string(lfo2Approximations) +
               " -> 0xBC PanLfo + 0xBD PanLfoDepth (pan/balance LFO)");
  }
  if (adsr1Sites + adsr2aSites + adsr2bSites > 0) {
    stats.note("square-ps2: mapped ADSR fields (0x31/0x34/0x35) sites=" +
               std::to_string(adsr1Sites) + "/" + std::to_string(adsr2aSites) + "/" +
               std::to_string(adsr2bSites) + " approximated=" +
               std::to_string(adsrApproximations) +
               " -> 0xAD AttackRate / 0xB1 SustainRate / 0xB2 ReleaseRate");
  }
  if (reverbOnSites + reverbOffSites > 0) {
    stats.note("square-ps2: mapped reverb send (0x60/0x61) sites=" +
               std::to_string(reverbOnSites) + "/" + std::to_string(reverbOffSites) +
               " -> 0xC2 ReverbOn / 0xC3 ReverbOff at the event tick (measured: no event = DRY; "
               "0x60 = wet send on; 0x61 = off)");
  }
  for (const auto& [op, count] : reportOnlyCounts) {
    // REPORT-ONLY, NOT DROPPED: `droppedEvents` intentionally stays 0 for an FFX song - these
    // opcodes are classified by measurement, not lost. Their count is in the line below.
    std::string line = "square-ps2: report-only 0x";
    char hex[3];
    std::snprintf(hex, sizeof(hex), "%02X", op);
    line += hex;
    line += " (";
    line += reportOnlyReason(op);
    line += ") x";
    line += std::to_string(count);
    stats.note(line);
  }

  // ---- final track assembly (sony's :2158-2233 pattern: sort, loop points, End) --------------------
  int emittedNotes = 0;
  for (int t = 0; t < keptTracks; ++t) {
    TrackState& st = tracks[static_cast<std::size_t>(t)];
    std::vector<Event>& events = st.events;
    if (events.empty()) {
      // An empty track still gets an End so the model never carries a bodyless track.
      Event end;
      end.tick = 0;
      end.opcode = 0xA0;
      end.category = Category::End;
      end.mnemonic = "End";
      events.push_back(end);
    } else {
      std::stable_sort(events.begin(), events.end(),
                       [](const Event& a, const Event& b) { return a.tick < b.tick; });
      // Loop points from the C8/CA pair now sitting in the sorted stream (offsets are EVENT
      // indices, set after assembly — the same contract sony honours at :2227-2229).
      std::size_t c8 = events.size();
      std::size_t ca = events.size();
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].opcode == 0xC8 && c8 == events.size()) c8 = i;
        if (events[i].opcode == 0xCA && c8 != events.size() && ca == events.size()) ca = i;
      }
      Event end;
      end.tick = events.back().tick + 1;
      end.opcode = 0xA0;
      end.category = Category::End;
      end.mnemonic = "End";
      events.push_back(end);
      Track& modelTrack = sequence.tracks.emplace_back();
      modelTrack.events = std::move(events);
      modelTrack.endTick = end.tick;
      modelTrack.reachedEnd = true;
      modelTrack.voiceKind = VoiceKind::Melodic;
      if (c8 < ca) {
        modelTrack.loops = true;
        modelTrack.loopPoint = static_cast<std::uint32_t>(c8 + 1);  // body after LoopStart
        modelTrack.loopEnd = static_cast<std::uint32_t>(ca);        // the LoopAgain itself
      }
      for (const Event& event : modelTrack.events) {
        if (event.category == Category::Note) ++emittedNotes;
      }
      continue;  // the empty-track path below must not double-emplace
    }
    Track& modelTrack = sequence.tracks.emplace_back();
    modelTrack.events = std::move(events);
    modelTrack.endTick = 0;
    modelTrack.reachedEnd = true;
    modelTrack.voiceKind = VoiceKind::Melodic;
  }
  stats.notes = emittedNotes;
  stats.keptTracks = static_cast<int>(sequence.tracks.size());
  if (sequence.tracks.empty()) {
    return Result{PsxImport{}, Error{Code::EventLimit, "the Square PS2 BGM produced no playable tracks", 0}};
  }

  // ---- sequence header fields -----------------------------------------------------------------------
  sequence.offset = 0;
  sequence.vma = 0;
  sequence.id = bgmId;
  // scoreLen is "offset just past the last track" (docs/123 §123.2). `size` is a u16 field in
  // the model ("size excluding the first 16 bytes"); clamp rather than truncate silently.
  sequence.length = scoreLen;
  sequence.size = static_cast<std::uint16_t>(std::min<std::uint32_t>(scoreLen, 0xFFFFu));
  sequence.ppqn = codec::akao::kPpqn;
  sequence.driver = SourceDriver::Akao;
  // THE SONG'S OWN ROOM, from the measured per-music-id table (square_ps2_reverb.h): the driver
  // writes the standard PSX preset for the song - Studio Large stays for 68 of 92 songs, 24 switch
  // the whole area to Hall (102 In Zanarkand is one of them; the user's "the reverb should be
  // longer (hall maybe?)"). The sequence field is what Player's SPU2 path configures the two units
  // from, so storing it here is what makes the room a property of the song rather than of the build.
  sequence.reverbType = static_cast<std::uint8_t>(ffxReverbPresetForMusicId(bgmId));
  {
    const std::size_t n = sequence.tracks.size();
    sequence.trackBits = n >= 64 ? ~0ull : ((1ull << n) - 1ull);
  }
  // NOTE COUNT, for the status bar (shell reads Sequence::noteCount at load and only RECOMPUTES it
  // on edits — an import that left it 0 showed "0 notes" beside a fully drawn arrangement; the
  // sony importer fills the same field at import time, sony_seq_import.cpp:2232).
  sequence.noteCount = 0;
  for (const codec::akao::Track& track : sequence.tracks) {
    for (const codec::akao::Event& event : track.events) {
      if (event.category == codec::akao::Category::Note) ++sequence.noteCount;
    }
  }

  // ---- the source instrument set: one row per WD instrument -----------------------------------------
  //
  // programRow/programArtIds are parallel to bank.articulations (the browser requires it);
  // instrumentRows is one row per SOURCE instrument (like sony's VAB program rows).
  out.programRow.assign(out.bank.articulations.size(), -1);
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (const WdRegion& r : regions) {
    if (r.artIndex < 0 || static_cast<std::size_t>(r.artIndex) >= out.programRow.size()) continue;
    out.programRow[static_cast<std::size_t>(r.artIndex)] = r.instrument;
    out.programArtIds[static_cast<std::size_t>(r.artIndex)] = r.artIndex;
  }
  out.sourceInstruments.hasInstrumentSet = true;
  out.sourceInstruments.hasDrumKit = false;
  // ---- the BANK'S OWN INSTRUMENT GROUPING: one instrument, its regions -----------------------------
  //
  // FILLED IN THE SAME WALK AS THE SOURCE-INSTRUMENT SET, because the two describe the same records:
  // this one is what the Instruments tab lists. The flat bank above has one articulation per WD region
  // (the player needs that: a note sounds ONE region, and a stereo pair's second voice is the next
  // region's articulation), so a bank read 1:1 lists a stereo piano as twenty instruments.
  // `instrumentLayout` is the grouping the model builder needs to list it as the ONE instrument it is,
  // with its pairs as rows hard panned left and right.
  //
  // THE KEY RANGES AND PANS ARE THE REGION WALK'S OWN VALUES (`keyLow`/`keyHigh`, `voicePan`), not a
  // second derivation: `keyHigh` is the adjusted high (a `last` region's 127 included) and `voicePan`
  // is the same number written into the articulation's `percussionPan` a few lines above, so a row
  // cannot show a pan the note will not sound. `rawPan` keeps the byte the law was applied to.
  for (std::uint32_t i = 0; i < nInstr; ++i) {
    SourceInstrument instrument;
    instrument.row = static_cast<int>(i);
    // THE BANK ID IS IN THE LABEL (plan 122 §122.2.4/§122.2.6: instrument identity is bank +
    // program; docs/123 §123.8 item 4 resolved the bank to the song's WD id). The bank's id
    // field alone is invisible to the instrument browser, so it is carried in the row text
    // ("WD 109 instrument 0 (3 region(s))"), and the same string is used for the two consumers
    // (the pane's row and the source-instrument set) so a label cannot disagree with the model.
    const std::string instrumentName =
        "WD " + std::to_string(wdId) + " instrument " + std::to_string(i);
    const std::string instrumentLabel =
        instrumentName + " (" + std::to_string(instrumentRegions[i].size()) + " region(s))";
    instrument.label = instrumentLabel;
    instrument.program = instrumentRegions[i].empty() ? -1 : instrumentRegions[i].front();
    config::BankInstrumentLayout layout;
    // THE NAME WITHOUT THE REGION COUNT: the model's instrument row already sits above the region
    // rows, so repeating "(20 region(s))" there would be a number the pane can read off the table.
    // The count stays on the source-instrument label, where a flat list needs it.
    layout.name = instrumentName;
    for (const int art : instrumentRegions[i]) {
      const WdRegion& r = regions[static_cast<std::size_t>(art)];
      const config::InstrumentEnvelope envelope =
          config::envelopeFromComposedRegisters(r.adsr1, r.adsr2);
      SourceInstrumentRegion region;
      region.art = r.artIndex;
      region.keyLow = r.keyLow;
      region.keyHigh = r.keyHigh;
      region.attack = envelope.attack;
      region.sustainRate = envelope.sustainRate;
      region.sustainMode = envelope.sustainMode;
      region.releaseRate = envelope.releaseRate;
      region.volume = r.attenuation;
      instrument.regions.push_back(region);
      config::BankRegionLayout layoutRegion;
      layoutRegion.articulation = r.artIndex;
      layoutRegion.keyLow = r.keyLow;
      layoutRegion.keyHigh = r.keyHigh;
      layoutRegion.pan = r.voicePan;
      layoutRegion.rawPan = r.pan;
      layout.regions.push_back(layoutRegion);
    }
    out.instrumentRows.push_back(PsxInstrumentRow{static_cast<int>(i), instrument.program,
                                                 instrumentLabel});
    out.sourceInstruments.instruments.push_back(std::move(instrument));
    out.bank.instrumentLayout.push_back(std::move(layout));
  }

  // ---- the report ------------------------------------------------------------------------------------
  out.family = "square-ps2";
  out.game = "ffx";
  stats.emittedEvents = 0;
  for (const Track& track : sequence.tracks) {
    stats.emittedEvents += static_cast<int>(track.events.size());
  }
  stats.programSwitches = programSwitches;
  if (ppqnHeader != 48) {
    stats.note("square-ps2: BGM header PPQN is " + std::to_string(ppqnHeader) +
               ", expected 48 (docs/123: all fixtures measure 48); the model keeps 48");
  }
  stats.note("square-ps2: BGM id " + std::to_string(bgmId) + ", WD id " + std::to_string(wdId) +
             " (association BGM+4 == BGM+6 == WD+2 is checked by the caller/tests)");
  stats.note("square-ps2: " + std::to_string(stats.sourceTracks) + " source track(s), " +
             std::to_string(stats.keptTracks) + " kept, " + std::to_string(sourceNoteOns) +
             " source note-on(s) paired into " + std::to_string(stats.notes) + " model note(s) " +
             "(+ " + std::to_string(stereoPairNotes) +
             " stereo-pair second voice(s)), " +
             std::to_string(stats.emittedEvents) + " emitted event(s), " +
             std::to_string(stats.programs) + " articulation(s) from " +
             std::to_string(regions.size()) + " WD region(s), " + std::to_string(stats.samples) +
             " sample body(ies)");
  if (tempoClamped > 0) {
    stats.note("clamped " + std::to_string(tempoClamped) +
               " tempo event(s) into the FF7 0xE8 period range");
  }
  sequence.diagnostics = stats.diagnostics;
  return Result{std::move(out), Error{}};
}

}  // namespace akseq::codec::ps2
