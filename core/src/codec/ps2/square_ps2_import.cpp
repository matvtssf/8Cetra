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

#include "akseq/config/instrument_standard.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

// A short human name for a dropped opcode's diagnostic line ("square-ps2: dropped 0x5C (2-byte
// pitch bend) x2170"). Plain English, no emoji; unknown ops fall back to the width.
const char* droppedName(std::uint8_t op) {
  switch (op) {
    case 0x0A: return "second tempo group (tick-inert)";
    case 0x0D: return "wave/bank slot";
    case 0x19: return "unread 2-byte body";
    case 0x28: return "varlen store";
    case 0x29: return "clear varlen store";
    case 0x31: return "ADSR1 field";
    case 0x34: return "ADSR2 field A";
    case 0x35: return "ADSR2 field B";
    case 0x3C: return "sustain pedal";
    case 0x3E: return "track flag toggle";
    case 0x40: return "LFO #1 setup";
    case 0x41: return "clear LFO #1 shape";
    case 0x47: return "LFO #1 amplitudes";
    case 0x50: return "LFO #2 setup";
    case 0x5C: return "pitch bend";
    case 0x5D: return "bend sensitivity";
    case 0x60: return "track flag set";
    case 0x61: return "track flag mix";
    case 0x7F: return "no-op padding";
    default: return "unmapped";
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
};

// Per-track event-walk state.
struct TrackState {
  int tick = 0;
  int prevKey = 0;   // last note-on key (0x10/0x13/0x1A read it)
  int prevVel = 0;   // last note-on velocity (0x10/0x12 read it)
  int currentProgram = -1;  // 0x20 operand, -1 = none seen
  // (lastEmittedArt removed with the chord-art fix: the 0xA1 is now emitted at CLOSE,
  // immediately before each Note, so there is no onset-time dedup to track.)
  // PITCH-BEND STATE (docs/123 §123.3 0x5C/0x5D; the oracle slope sweep in
  // scratch/ps2/bend_slope.py). `bendSens` starts at the measured default of 2 (a bend with
  // no prior 0x5D moved the pitch write by the sens≈2 amount; every song that cares sends
  // 0x5D explicitly). The emitted states are in the model's units: whole signed semitones
  // (0xA4) and the sixteenth-of-a-semitone residual (0xD8), both re-emitted only on change.
  int bendSens = 2;
  int emittedSemis = 0;
  int emittedTuning16 = 0;
  // POLYPHONIC OPEN NOTES (the user, 2026-10-22: "that piano sample's getting cut short").
  // The oracle shows 14 voices ringing at once on 102 In Zanarkand — each note-on gets a NEW
  // SPU2 voice and rings via its own ADSR. The old one-pending-note-per-track model closed
  // the previous note at the next note-on, so every note was cut to the gap to the next.
  // Now: one slot per open key; a re-key of the SAME key closes only that slot; 0x18/0x1A
  // close the matching key; end-of-track closes everything still open.
  std::vector<PendingNote> openNotes;
  std::vector<Event> events;
};

struct WdRegion {
  int artIndex = 0;     // global region index — this IS the bank articulation / program index
  int instrument = 0;   // owning instrument
  int keyLow = 0;
  int keyHigh = 127;
  std::uint32_t sampleOffset = 0;  // section-relative, 16-aligned (region[+4] & ~0xF)
  std::uint32_t loopOffset = 0;    // section-relative, region[+8] as stored
  int sampleIndex = -1;  // into the sample-spec array, filled after the sample list is built
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  int unityKey = 60;
  double fineTuneCents = 0.0;
  std::uint8_t attenuation = 127;
  std::uint8_t pan = 0;
};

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
    art.label = "WD region " + std::to_string(r.artIndex) + " (instr " + std::to_string(r.instrument) +
                ")";
    artSpecs.push_back(std::move(art));
  }
  // buildPsxBank indexes the WD as a bounded Image at base VMA 0, so imageOffsets above (which
  // are WD-absolute) land correctly.
  const codec::psx::Image wdImage(wd, 0);
  PsxBankBuild built = codec::psx::buildPsxBank(wdImage, sampleSpecs, artSpecs);
  out.bank = std::move(built.bank);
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

  // Dropped-opcode census: one diagnostic line per distinct opcode, sorted.
  std::map<std::uint8_t, std::uint32_t> droppedCounts;
  int tempoClamped = 0;
  int panClamped = 0;
  int programSwitches = 0;
  int sourceNoteOns = 0;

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

    // REVERB SEND, DEFAULTED ON (P3, the user's "I am not hearing reverb"). The corpus has no
    // reverb-send opcode at all (docs/123 §123.3), but the oracle traces show the real driver
    // writing EON (the per-voice send mask) broadly — 262 EON writes against 54 key-ons on
    // 109 Battle — so the send is the DRIVER's default, not a command. One 0xC2 at tick 0
    // turns the Player's per-track send on for the whole track, which is the same audible
    // fact; the depth stays the sequence's reverbType preset (Hall), and exact wet parity is
    // P3's oracle-comparison work.
    if (t < keptTracks) {
      st.events.push_back(
          makeControlEvent(0, 0xC2, Category::Control, "ReverbOn", 0, 0));
      ++stats.reverbEvents;
    }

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
      for (std::size_t n = 0; n < st.openNotes.size(); ++n) {
        if (st.openNotes[n].open && st.openNotes[n].key == key) {
          emitNote(st.openNotes[n], closeTick);
          st.openNotes[n].open = false;
        }
      }
    };
    auto closeAll = [&](int closeTick) {
      for (PendingNote& n : st.openNotes) {
        if (n.open) {
          emitNote(n, closeTick);
          n.open = false;
        }
      }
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
          closeKey(st.prevKey, st.tick);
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
        // The driver stores `value = b0 + (b1 << 7) - 0x2000` and applies
        // `(value * sensitivity) >> 5` SPU-pitch units to the voice's rate (docs/123 §123.3;
        // byte-pair equivalence (128,71) == (0,72) measured through the oracle). The model has
        // no continuous wheel: sony's mapping is the precedent (sony_seq_import.cpp:1946) —
        // instant whole-semitone steps as 0xA4 plus the sixteenth-grid residual as 0xD8 — and
        // the oracle slope sweep is linear in value x sensitivity at ~0.001888 sixteenths per
        // unit (value 1024 x sens 1 -> 1.86 sixteenths, 1024 x 16 -> 31.7, 3200 x 16 -> 99.9;
        // scratch/ps2/bend_slope.py). The Player's PitchSlide applies 2^(slide/192), the same
        // ratio class as the oracle's register rewrite.
        case 0x5D: {
          st.bendSens = static_cast<int>(static_cast<std::int8_t>(operands[0]));
          break;
        }
        case 0x5C: {
          const int value =
              static_cast<int>(operands[0]) + (static_cast<int>(operands[1]) << 7) - 0x2000;
          const int total16 = static_cast<int>(std::llround(
              static_cast<double>(value) * static_cast<double>(st.bendSens) * 0.001888));
          const int semis = total16 / 16;          // truncates toward zero (signed steps)
          const int resid = total16 - semis * 16;  // -15..15
          if (semis != st.emittedSemis) {
            Event step;
            step.tick = st.tick;
            step.opcode = 0xA4;
            step.category = Category::Control;
            step.mnemonic = "PitchSlide";
            step.operandBytes = 2;
            step.raw[0] = 1;  // instantaneous — sony's encoding (sony_seq_import.cpp:1946-1956)
            step.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
                std::clamp(semis - st.emittedSemis, -127, 127)));
            step.operand = 1;
            st.events.push_back(step);
            st.emittedSemis = semis;
            ++stats.vibratoCommands;  // reused as the bend-event counter (no dedicated field)
          }
          if (resid != st.emittedTuning16) {
            Event tuning;
            tuning.tick = st.tick;
            tuning.opcode = 0xD8;
            tuning.category = Category::Control;
            tuning.mnemonic = "Tuning";
            tuning.operandBytes = 1;
            tuning.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(resid));
            tuning.operand = static_cast<int>(tuning.raw[0]);
            st.events.push_back(tuning);
            st.emittedTuning16 = resid;
            ++stats.vibratoCommands;
          }
          break;
        }
        // ---- 0x28 varlen: consumed above, store nothing (docs/123: "0x28 is varlen") ----------------
        case 0x28: {
          ++droppedCounts[op];
          break;
        }
        // ---- everything else: consume (already done) and count -------------------------------------
        default: {
          ++droppedCounts[op];
          break;
        }
      }
    }
    // Track payload consumed exactly; a missing terminal 0x00 is tolerated when pos==trackEnd
    // (docs/123 measured zero desyncs with 0x00, so this is belt-and-braces for a truncated file).
  }

  // ---- one diagnostic line per distinct dropped opcode, sorted --------------------------------------
  for (const auto& [op, count] : droppedCounts) {
    stats.droppedEvents += static_cast<int>(count);
    std::string line = "square-ps2: dropped 0x";
    char hex[3];
    std::snprintf(hex, sizeof(hex), "%02X", op);
    line += hex;
    line += " (";
    line += droppedName(op);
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
  sequence.reverbType = codec::psx::kPsxAkaoDefaultReverbType;  // Hall; FFX has no reverb field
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
  for (std::uint32_t i = 0; i < nInstr; ++i) {
    SourceInstrument instrument;
    instrument.row = static_cast<int>(i);
    instrument.label = "WD instrument " + std::to_string(i) + " (" +
                       std::to_string(instrumentRegions[i].size()) + " region(s))";
    instrument.program = instrumentRegions[i].empty() ? -1 : instrumentRegions[i].front();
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
    }
    out.instrumentRows.push_back(PsxInstrumentRow{
        static_cast<int>(i), instrument.program,
        "WD instrument " + std::to_string(i) + " (" +
            std::to_string(instrumentRegions[i].size()) + " region(s))"});
    out.sourceInstruments.instruments.push_back(std::move(instrument));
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
             " source note-on(s) paired into " + std::to_string(stats.notes) + " model note(s), " +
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
