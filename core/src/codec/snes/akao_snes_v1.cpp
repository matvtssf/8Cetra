// Akao Sequencer — SNES AKAO Version 1 (Final Fantasy IV / FF2us) decoder and FF4 -> FF7 converter.
//
// The design, the evidence for every constant and every mapping are documented in the header
// (akseq/codec/snes/akao_snes_v1.h); this file cites docs/24-ff4-snes-akao-reference.md by section.
//
// ONE DELIBERATE DEVIATION FROM scratch/rom-probe/ff4spc.py, and it is a bug fix rather than a
// choice. That reference's `loop_end` handler assigns `cur = tr.lstart[prev]` on the COUNTED path
// and then falls through to `cur = next_cur` at the bottom of its loop, which overwrites the jump -
// there is no `continue` there, while its `forever` branch has one. A counted FF4 loop therefore
// never repeats in that file, and every track containing one takes a different path. Measured on
// `44 Epilogue (part 1)` (ROM index 53), track 0:
//
//     ff4spc.py (dead store)      48 notes,  162 events
//     ff4ref.py (jumps back)    1786 notes, 3758 events
//
// and this implementation produces exactly the 1786/3758 of the independent ROM-side reference
// scratch/rom-probe/ff4ref.py, which carries a `branched` flag for the same reason. The driver
// repeats a counted loop while its counter remains, so this file jumps. See the loop_end site.

#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // kFf7DefaultVibrato*: the arrange quad's home
#include "akseq/codec/snes/ff4_sample_content_ids_generated.h"  // the cartridge sample content keys
#include "akseq/codec/snes/snes_conversion_table.h"  // THE GAIN <-> PSX ADSR conversion matrix

#include "akseq/chip/spu_reverb.h"
#include "akseq/chip/snes_echo.h"
#include "akseq/chip/snes_gain.h"  // THE S-DSP GAIN DECAY LAW (the 0xDC end decay)
#include "akseq/chip/snes_noise.h"  // the S-DSP NCK <-> model NoiseClock encoding (docs/128)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::snes {
namespace {

// THE SONG'S OWN ECHO ROUTING, from the per-track `0xC2` events the converter emits for the source's
// `$EA`/`$D4` echo-on commands. That is the FF7-shaped model's per-track send and the S-DSP's EON bit in
// this project's vocabulary; it is used as the routing mask when no snapshot's instantaneous EON exists.
std::uint8_t echoRoutingMaskFromTracks(const akseq::codec::akao::Sequence& seq) {
  std::uint8_t mask = 0;
  for (std::size_t track = 0; track < seq.tracks.size() && track < 8; ++track) {
    for (const akseq::codec::akao::Event& event : seq.tracks[track].events) {
      if (event.opcode == 0xC2) {
        mask = static_cast<std::uint8_t>(mask | (1u << track));
        break;
      }
    }
  }
  return mask;
}

// THE FF4 HOUSE ECHO SETTING, for the ROM import path, which carries NO `.spc` snapshot and therefore no
// register block to read. Every number here is a MEASUREMENT from docs/31 section 5.2, and the state's
// `source` says so: EDL 5 = 80 ms in 67 of 67 snapshots, EFB $46 (70) in 61, EVOL $23 (35) in 62, and the
// identity FIR `7F 00 ...` in 65 (the two exceptions, Golbez and The Big Whale, use the driver's set 1 and
// are not reproducible without their snapshot). The song's own `0xD4` volume command still reaches the
// Player as an `0xEA` depth cue, which overrides the volume; `0xD5`'s EFB/FIR have no FF7-shaped command,
// so this fallback is what a ROM import and its export carry.
akseq::codec::akao::SnesEchoState snesEchoDefaultsForFf4(const akseq::codec::akao::Sequence& seq) {
  akseq::codec::akao::SnesEchoState state;
  state.present = true;
  state.delay = 5;                                    // EDL 5, 80 ms
  state.feedback = 0x46;                              // EFB 70
  state.volume = 0x23;                                // EVOL 35
  state.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};            // the identity set, docs/31 section 5.1
  state.routingMask = echoRoutingMaskFromTracks(seq);
  state.enabled = true;                               // FLG bit 5 clear in all 67 snapshots
  state.source = "FF4 ROM-import defaults (docs/31 5.2); no .spc snapshot on this path";
  return state;
}

// LFO CONSTANTS, DECLARED AHEAD OF THEIR FIRST USE (build fix, 2026-10-18): the 0xD8 tremolo handler above
// uses the FF4 rate law and the FF7 step clock; their explanatory block sits with the vibrato conversion
// further down the file, after the handler, so the declarations used to be invisible there (cl C2065 on the
// committed tree). The values are unchanged and the detailed comments stay with the conversion below.
constexpr double kFf4VibratoRateK = 107.0;   // Hz, measured
constexpr double kFf7VibratoRateK = 6.25;    // Hz, the player's shipped constant
constexpr double kFf7LfoStepHz = 243.858;    // LFO table step clock (docs/82 section 1.1)

using akseq::codec::akao::Category;
using akseq::codec::akao::deltaTimeTable;
using akseq::codec::akao::Event;
using akseq::codec::akao::kMaxEventsPerTrack;
using akseq::codec::akao::kMaxTracks;
using akseq::codec::akao::kPpqn;
using akseq::codec::akao::kTrackPointerSize;
using akseq::codec::akao::kTrackPointerTable;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

using base::Code;
using base::Error;
using base::Result;

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

template <class T>
Result<T> ok(T value) {
  Result<T> r{};
  r.value = std::move(value);
  return r;
}

std::string hex(std::uint32_t value, int width) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string out(static_cast<std::size_t>(width), '0');
  for (int i = width - 1; i >= 0; --i) {
    out[static_cast<std::size_t>(i)] = kDigits[value & 0xF];
    value >>= 4;
  }
  return out;
}

std::string aramText(std::uint32_t address) { return "$" + hex(address, 4); }

// --- documented tables (docs/24 sections 1.2 and 2) -------------------------
constexpr std::array<std::uint16_t, 15> kNoteLengthsDocumented{
    192, 144, 96, 72, 64, 48, 36, 32, 24, 16, 12, 8, 6, 4, 3};

// 46 meaningful entries, indexed by `cmd - 0xD2`; the listing in docs/24 section 1.2 ends at
// command 0xFF (index 45). The driver's own table is read as 48 bytes, exactly as the Python
// reference reads it, but only the first 46 can be reached by a command byte.
constexpr std::array<std::uint8_t, 46> kCommandLengthsDocumented{{
    3, 3, 1, 2, 3, 3, 3, 3,                             // D2..D9
    1, 1, 1, 1, 1, 1, 1,                                // DA..E0
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // E1..F1
    3, 3, 2, 3,                                         // F2..F5
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,                       // F6..FF
}};

constexpr std::array<const char*, 46> kCommandNames{{
    "TempoFade", "NOP1", "EchoVolume", "EchoFeedbackFIR", "PitchSlideOn", "TremoloOn", "VibratoOn",
    "PanLfoOnWithDelay", "Octave", "ProgramChange", "VolumeEnvelope", "GainRelease", "DurationRate",
    "NoiseFreq", "LoopStart", "OctaveUp", "OctaveDown", "NOP", "NOP", "NOP", "PitchSlideOff",
    "TremoloOff", "VibratoOff", "PanLfoOff", "EchoOn", "EchoOff", "NoiseOn", "NoiseOff",
    "PitchModOn", "PitchModOff", "LoopEnd", "End", "VolumeFade", "PanFade", "Goto", "LoopBreak",
    "Unknown0", "End", "End", "End", "End", "End", "End", "End", "End", "End",
}};

// --- driver-table location patterns (docs/24 section 1.2) -------------------
// FF4 VCmdExec lives at ARAM $0C71; that address is what lets the ROM path place the driver in the
// address space it will be read from.
constexpr std::array<std::uint8_t, 20> kDriverPattern{0xA8, 0xD2, 0x1C, 0xFD, 0xF6, 0xEE, 0x17,
                                                      0x2D, 0xF6, 0xED, 0x17, 0x2D, 0xDD, 0x5C,
                                                      0xFD, 0xF6, 0x49, 0x18, 0xF0, 0x0A};
constexpr std::uint16_t kDriverPatternAram = 0x0C71;
constexpr std::uint16_t kDriverWindowBegin = 0x0800;  // docs/23:71 - the driver loads here
constexpr std::uint16_t kDriverWindowEnd = 0x2000;
// note length: `mov x,#$0f ; mov y,#$00 ; div ya,x ; mov x,$27 ; mov a,$18b1+y`
constexpr std::array<std::uint8_t, 10> kNoteLengthPattern{0xCD, 0x0F, 0x8D, 0x00, 0x9E,
                                                          0xF8, 0x27, 0xF6, 0xB1, 0x18};
// instrument load: `mov $02c1+x,a ; mov y,a ; mov a,$ff00+y ; mov $0300+x,a ; ret`
constexpr std::array<std::uint8_t, 11> kTuningPattern{0xD5, 0xC1, 0x02, 0xFD, 0xF6, 0x00,
                                                      0xFF, 0xD5, 0x00, 0x03, 0x6F};

// --- ROM catalog constants (kept from the previous implementation; verified against the ROMs) ---
constexpr std::uint32_t kSoundDataBase = 0x024000;
constexpr std::uint32_t kSongCatalogPointer = kSoundDataBase;          // +0x00
constexpr std::uint32_t kBrrPointerTablePointer = kSoundDataBase + 3;  // +0x03
constexpr std::uint32_t kSampleManifestPointer = kSoundDataBase + 6;   // +0x06
constexpr int kRomSongCount = 70;
// HOW MANY CATALOG ENTRIES MUST RESOLVE BEFORE AN IMAGE IS TREATED AS ONE THIS PATH CAN SERVE.
// The FF4 image resolves all 70. The number is a floor rather than a target: it exists so that an image
// carrying the driver's code by accident, with no song catalog behind it, is refused instead of decoding
// noise -- and it is deliberately far below 70 so a hacked or trimmed image is still importable.
constexpr std::size_t kMinPlausibleRomSongs = 8;
constexpr std::size_t kManifestEntries = 16;
constexpr std::size_t kManifestStride = 32;
// tools/snes_sample_extract.py enumerates exactly this many BRR instruments (indices 1..22).
constexpr std::size_t kRomSampleCount = 22;

constexpr int kMaxWalkSteps = 4000000;
constexpr double kFf4Timer0Freq = 36.0;  // 0x24
constexpr int kAramSize = 0x10000;
// The default tempo when a song never sets one. FF4's driver default is not established anywhere
// on this machine, so this is 120 BPM (period 25800 under the player's own formula) and the choice
// is recorded in diagnostics rather than hidden.
constexpr std::uint16_t kDefaultTempoPeriod = 25800;

// --- byte helpers -----------------------------------------------------------
std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 2 > bytes.size()) return 0;
  return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

std::uint32_t read24(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 3 > bytes.size()) return 0;
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16);
}

bool findPattern(std::span<const std::uint8_t> bytes, std::span<const std::uint8_t> pattern,
                 std::size_t* at) {
  if (pattern.empty() || bytes.size() < pattern.size()) return false;
  const auto found = std::search(bytes.begin(), bytes.end(), pattern.begin(), pattern.end());
  if (found == bytes.end()) return false;
  *at = static_cast<std::size_t>(found - bytes.begin());
  return true;
}

std::uint32_t calcCrc32(std::span<const std::uint8_t> data) noexcept {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::uint8_t b : data) {
    crc ^= b;
    for (int k = 0; k < 8; ++k) {
      crc = (crc >> 1) ^
            (0xEDB88320u & static_cast<std::uint32_t>(-(static_cast<std::int32_t>(crc & 1))));
    }
  }
  return ~crc;
}

std::span<const std::uint8_t> cleanRom(std::span<const std::uint8_t> raw,
                                       bool* wasHeadered = nullptr) noexcept {
  if (raw.size() % 1024 == 512) {
    if (wasHeadered != nullptr) *wasHeadered = true;
    return raw.subspan(512);
  }
  if (wasHeadered != nullptr) *wasHeadered = false;
  return raw;
}

// Convert a 24-bit SNES pointer through the bank-$04 mapper the FF4 catalog uses.
std::uint32_t addPtrOffset(std::uint32_t val) noexcept {
  const std::uint32_t low = val & 0xFF;
  const std::uint32_t midHigh = (val >> 8) & 0xFFFF;
  std::uint32_t res = 0;
  if (midHigh < 0x0040) {
    res = midHigh + 0x04C0;
  } else if (midHigh < 0x00C0) {
    res = midHigh + 0x0540;
  } else if (midHigh < 0x0140) {
    res = midHigh + 0x05C0;
  } else if (midHigh < 0x01C0) {
    res = midHigh + 0x0640;
  } else {
    res = midHigh + 0x06C0;
  }
  res &= 0xFFFF;
  const std::uint32_t fullSnes = (res << 8) | low;
  const std::uint32_t bank = (fullSnes >> 16) & 0xFF;
  const std::uint32_t addr = fullSnes & 0xFFFF;
  if (addr < 0x8000) return 0;
  return (bank * 0x8000) + (addr - 0x8000);
}

// --- name matching for the instrument fallback ------------------------------
std::string normalizedName(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u >= 'A' && u <= 'Z') {
      out.push_back(static_cast<char>(u - 'A' + 'a'));
    } else if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')) {
      out.push_back(static_cast<char>(u));
    }
  }
  return out;
}

std::size_t longestCommonSubstring(const std::string& a, const std::string& b) {
  std::vector<std::size_t> previous(b.size() + 1, 0);
  std::vector<std::size_t> current(b.size() + 1, 0);
  std::size_t best = 0;
  for (std::size_t i = 1; i <= a.size(); ++i) {
    for (std::size_t j = 1; j <= b.size(); ++j) {
      current[j] = (a[i - 1] == b[j - 1]) ? previous[j - 1] + 1 : 0;
      best = std::max(best, current[j]);
    }
    previous.swap(current);
    std::fill(current.begin(), current.end(), 0);
  }
  return best;
}

std::size_t commonPrefix(const std::string& a, const std::string& b) {
  const std::size_t limit = std::min(a.size(), b.size());
  std::size_t n = 0;
  while (n < limit && a[n] == b[n]) ++n;
  return n;
}

// The score floor: below it no candidate is close enough and -1 is returned rather than an
// arbitrary instrument. Containment is worth 400 and every shared character 20, so "dbass" reaches
// "Kbass" (a four-character "bass", 80) while "timbale" does not reach "timpani" (a three-character
// "tim", 60).
constexpr int kNameScoreFloor = 70;

int scoreNameCandidate(const std::string& wanted, const std::string& candidate) {
  if (wanted.empty() || candidate.empty()) return 0;
  if (wanted == candidate) return 1000;
  int score = 0;
  if (candidate.find(wanted) != std::string::npos || wanted.find(candidate) != std::string::npos) {
    const std::size_t shorter = std::min(wanted.size(), candidate.size());
    const std::size_t longer = std::max(wanted.size(), candidate.size());
    score += 400 - static_cast<int>(std::min<std::size_t>(longer - shorter, 100));
  }
  score +=
      static_cast<int>(std::min<std::size_t>(longestCommonSubstring(wanted, candidate), 8)) * 20;
  score += static_cast<int>(std::min<std::size_t>(commonPrefix(wanted, candidate), 8)) * 5;
  return score;
}

// --- the FF4 driver's tables, read from the snapshot ------------------------
struct LocatedTables {
  Ff4Tables tables;
  std::vector<std::string> notes;
};

LocatedTables locateDriverTables(std::span<const std::uint8_t> aram) {
  LocatedTables out;
  out.tables.noteLengths.assign(kNoteLengthsDocumented.begin(), kNoteLengthsDocumented.end());
  out.tables.commandLengths.assign(kCommandLengthsDocumented.begin(),
                                   kCommandLengthsDocumented.end());

  std::size_t at = 0;
  if (findPattern(aram, kNoteLengthPattern, &at) && at + 10 <= aram.size()) {
    const std::uint16_t address = readU16(aram, at + 8);
    if (static_cast<std::size_t>(address) + static_cast<std::size_t>(kFf4NoteLengthCount) <=
        aram.size()) {
      std::vector<std::uint16_t> candidate;
      candidate.reserve(static_cast<std::size_t>(kFf4NoteLengthCount));
      for (int i = 0; i < kFf4NoteLengthCount; ++i) {
        candidate.push_back(aram[address + static_cast<std::size_t>(i)]);
      }
      // A false positive would be a plausible-looking run of bytes, so require the shape the
      // driver's own table has (non-zero, non-increasing) before trusting it over the document.
      const bool plausible =
          std::all_of(candidate.begin(), candidate.end(),
                      [](std::uint16_t v) { return v > 0 && v <= 0xFF; }) &&
          std::is_sorted(candidate.begin(), candidate.end(),
                         [](std::uint16_t a, std::uint16_t b) { return a >= b; }) &&
          candidate.front() >= 32;
      if (plausible) {
        out.tables.noteLengthAddress = address;
        out.tables.noteLengths = std::move(candidate);
        out.tables.noteLengthFromDriver = true;
        out.notes.push_back("FF4 note-length table read from the driver at ARAM " + aramText(address) +
                            " (15 entries)");
      } else {
        out.notes.push_back("FF4 note-length pattern found at ARAM " + aramText(address) +
                            " but the bytes there are not a note-length table; the documented "
                            "table of docs/24 section 1.2 is used");
      }
    }
  } else {
    out.notes.push_back("FF4 note-length pattern absent from the snapshot; the documented table of "
                        "docs/24 section 1.2 is used");
  }

  at = 0;
  if (findPattern(aram, kDriverPattern, &at) && at + 20 <= aram.size()) {
    const std::uint16_t address = readU16(aram, at + 16);
    if (static_cast<std::size_t>(address) + kFf4CommandLengthCount <= aram.size()) {
      std::vector<std::uint8_t> candidate;
      candidate.reserve(kFf4CommandLengthCount);
      for (int i = 0; i < kFf4CommandLengthCount; ++i) {
        candidate.push_back(aram[address + static_cast<std::size_t>(i)]);
      }
      const bool plausible =
          std::all_of(candidate.begin(),
                      candidate.begin() + static_cast<std::ptrdiff_t>(kCommandLengthsDocumented.size()),
                      [](std::uint8_t v) { return v <= 3; }) &&
          candidate[0] == 3;  // 0xD2 TempoFade takes three operand bytes
      if (plausible) {
        out.tables.commandLengthAddress = address;
        out.tables.commandLengths.assign(
            candidate.begin(),
            candidate.begin() + static_cast<std::ptrdiff_t>(kCommandLengthsDocumented.size()));
        out.tables.commandLengthFromDriver = true;
        out.notes.push_back("FF4 VCmd operand-length table read from the driver at ARAM " +
                            aramText(address) + " (48 bytes, 46 indexed by cmd - 0xD2)");
      } else {
        out.notes.push_back("FF4 VCmd pattern found but the operand-length table at ARAM " +
                            aramText(address) +
                            " is implausible; the documented table of docs/24 section 1.2 is used");
      }
    }
  } else {
    out.notes.push_back("FF4 VCmd pattern absent from the snapshot; the documented operand-length "
                        "table of docs/24 section 1.2 is used");
  }

  at = 0;
  if (findPattern(aram, kTuningPattern, &at) && at + 11 <= aram.size()) {
    out.tables.tuningAddress = readU16(aram, at + 5);
    out.tables.tuningFromDriver = true;
    out.notes.push_back("FF4 tuning/sample-number table operand found: ARAM " +
                        aramText(out.tables.tuningAddress) +
                        ". Its values are deliberately NOT interpreted: they read as one repeated "
                        "value in every snapshot here, which is stale state rather than the song's "
                        "per-sample tuning, and FF4 V1 has no tuning command to map onto 0xD8");
  } else {
    out.notes.push_back("FF4 tuning table pattern absent from the snapshot; no tuning address");
  }
  return out;
}

std::uint8_t commandOperandBytes(const Ff4Tables& tables, std::uint8_t opcode) {
  if (opcode < kFf4FirstCommand) return 0;
  const std::size_t index = static_cast<std::size_t>(opcode - kFf4FirstCommand);
  if (index < tables.commandLengths.size()) return tables.commandLengths[index];
  return 0;
}

const char* commandName(std::uint8_t opcode) {
  if (opcode < kFf4FirstCommand) {
    const int noteIndex = opcode / kFf4NoteIndexCount;
    if (noteIndex == kFf4TieIndex) return "Tie";
    if (noteIndex == kFf4RestIndex) return "Rest";
    return "Note";
  }
  const std::size_t index = static_cast<std::size_t>(opcode - kFf4FirstCommand);
  if (index < kCommandNames.size()) return kCommandNames[index];
  return "End";
}

// Resolve the instrument a 0xDB operand selects. There is no hand-written switch of program
// numbers: the user's mapping is authoritative and, in its absence, the FF7 program whose NAME is
// closest to the FF4 sample's name is chosen.
class InstrumentMapper {
 public:
  InstrumentMapper(const SnesConvertOptions& options, std::span<const int> manifest,
                   std::vector<std::string>* diagnostics)
      : options_(options), diagnostics_(diagnostics), manifest_(manifest.begin(), manifest.end()) {}

  // THE FF4 SAMPLE ID a 0xDB operand selects, or -1 when the song's manifest does not cover it.
  //
  // SPLIT OUT OF `programFor` because the sample id now has TWO consumers: which FF7 program to emit (or,
  // in replace mode, to emit as the program), and the PER-INSTRUMENT TRANSPOSE, whose keys are FF4 sample
  // ids. Keeping one resolution means the transpose cannot be applied to a different instrument than the
  // one the ProgramChange actually selected.
  [[nodiscard]] int sampleIdFor(std::uint8_t operand) {
    if (operand >= 0x40) {
      const std::size_t slot = static_cast<std::size_t>(operand - 0x40);
      if (slot < manifest_.size() && manifest_[slot] > 0) return manifest_[slot];
      reportOnce("no-manifest:" + std::to_string(slot),
                 "FF4 0xDB operand " + hex(operand, 2) + " selects instrument slot " +
                     std::to_string(slot) +
                     ", which the song's sample manifest does not cover; the raw operand is used "
                     "as the FF7 program");
      return -1;
    }
    reportOnce("operand-low",
               "FF4 0xDB operands below 0x40 (seen: " + hex(operand, 2) +
                   ") are treated as sample ids directly; docs/24 section 4 documents only 0x40+n");
    return operand;
  }

  [[nodiscard]] int programFor(std::uint8_t operand) {
    const int sampleId = sampleIdFor(operand);
    if (sampleId < 0) return static_cast<int>(operand);

    // ---- REPLACE SOUNDBANK: THE PROGRAM IS THE FF4 SAMPLE ID, NOT AN FF7 PROGRAM -------------------
    //
    // The user's report: "FF4 samples imported are... not mapping correctly (wrong samples play)"
    // when the FF4 bank replaces the FF7 one. The cause is that this function returned an FF7 program
    // in BOTH modes, and the two banks index their articulations by different numbers:
    //
    //   * the FF7 bank is addressed by FF7 program (`program % articulationCount()`, 99 of them);
    //   * the FF4 bank is addressed by FF4 SAMPLE ID - `play::buildFf4Bank` builds one articulation
    //     per ROM instrument, and `AkaoBank::programMap` is what turns a sample id into that row.
    //
    // So an FF7 program played against the FF4 bank lands on `program % 22`, which is a different
    // instrument. Measured on The Prelude (manifest samples 4, 1, 7): the strings part was mapped to
    // FF7 program 42, 42 % 22 = 20, and row 20 is sample 21 - a one-shot timbale standing in for a
    // LOOPED string ensemble. That is also why the same report said the samples "are not looping
    // correctly": the articulations that should sustain were the ones being replaced.
    //
    // The mapping the modal collects is deliberately not consulted here. It maps FF4 samples onto
    // FF7 programs, which is the other mode's job; against the FF4 bank there is nothing to map -
    // the bank already holds the sample the FF4 driver selected.
    if (options_.replaceSoundbank) {
      if (sampleId > 127) {
        reportOnce("replace-range:" + std::to_string(sampleId),
                   "sample id " + std::to_string(sampleId) +
                       " is outside 0..127 and cannot be an FF7 ProgramChange operand; program 0 is "
                       "used and the bank's own program map cannot select it");
        return 0;
      }
      reportOnce("replace-bank",
                 "the FF7 bank is REPLACED, so every instrument is selected by its FF4 sample id "
                 "and the FF7 instrument mapping is not applied: the FF4 bank indexes its "
                 "articulations by sample id, and an FF7 program number would select a different "
                 "sample");
      return sampleId;
    }

    const auto mapped = options_.instrumentMapping.find(sampleId);
    if (mapped != options_.instrumentMapping.end()) {
      return std::clamp(mapped->second, 0, 127);
    }

    std::string name;
    const auto named = options_.ff4SampleNames.find(sampleId);
    name = (named != options_.ff4SampleNames.end()) ? named->second : ff4SampleName(sampleId);
    if (!name.empty() && !options_.ff7ProgramNames.empty()) {
      const int program = closestFf7ProgramForName(options_.ff7ProgramNames, name);
      if (program >= 0) {
        reportOnce("name:" + std::to_string(sampleId),
                   "sample " + std::to_string(sampleId) + " ('" + name +
                       "') has no explicit mapping; the closest FF7 program by name is " +
                       std::to_string(program) + " ('" + options_.ff7ProgramNames.at(program) +
                       "')");
        return program;
      }
      reportOnce("name-miss:" + std::to_string(sampleId),
                 "sample " + std::to_string(sampleId) + " ('" + name +
                     "') matches no FF7 program name closely enough; the sample id is used as the "
                     "program");
    } else if (options_.ff7ProgramNames.empty()) {
      reportOnce("no-names",
                 "no FF7 program names were supplied to the converter, so an unmapped sample id "
                 "cannot be resolved by name; the sample id is used as the program");
    }
    if (sampleId > 127) {
      reportOnce("identity-range:" + std::to_string(sampleId),
                 "sample id " + std::to_string(sampleId) +
                     " is outside 0..127 and cannot be an FF7 program; program 0 is used");
      return 0;
    }
    return sampleId;
  }

 private:
  void reportOnce(const std::string& key, const std::string& line) {
    if (diagnostics_ == nullptr) return;
    if (!reported_.insert(key).second) return;
    diagnostics_->push_back(line);
  }

  const SnesConvertOptions& options_;
  std::vector<std::string>* diagnostics_;
  std::vector<int> manifest_;
  std::set<std::string> reported_;
};

// --- the FF7 side of one track under construction ---------------------------
struct Ff7TrackBuild {
  std::vector<Event> events;
  int octave = 0;  // the FF7 decoder's octave register starts at 0
  // THE FF4 DRIVER'S PER-TRACK VOLUME, AS THE LAST 0xF2 LEFT IT, or -1 before any 0xF2. The driver's
  // volume is 0 after reset - the hardware shows the intro's voices climbing from silence - while the
  // player's expression starts at 127, so the first 0xF2 on a track emits an explicit start. FF4's volume
  // rides the EXPRESSION dimension in this conversion because that is the only dimension with a ramp
  // opcode, and because that is how the real FF7 songs write a fade-in (docs/27 section 7).
  int volume = -1;
  bool sawOctaveEvent = false;
  bool emittedTempo = false;
  bool loopForever = false;
  std::size_t loopInsertIndex = 0;
  std::int32_t loopTick = 0;
  std::int32_t loopEndTick = 0;
  std::int32_t endTick = 0;
  std::size_t notesBeforeOctave = 0;
};

// Defined at the bottom of this namespace, beside `splitFf4NoteLength`: a covered note is SPLIT around its
// slide, and these two choose where (`ff4SlideHeadTicks`) and write the remainder exactly
// (`ff7LengthParts`).
[[nodiscard]] std::vector<int> ff7LengthParts(int ticks);
[[nodiscard]] int ff4SlideHeadTicks(int length, int delayTicks);

// Everything about one walk that changes as it goes, in one struct, so no state can leak from one
// track into the next.
struct TrackWalk {
  Ff4Track* track = nullptr;
  Ff7TrackBuild* ff7 = nullptr;  // null when decoding without converting
  std::int64_t tick4 = 0;
  std::int64_t tick7 = 0;
  int octave = kFf4OctaveStart;
  int transpose = 0;
  // THE FF4 SAMPLE ID THIS TRACK'S LAST 0xDB SELECTED, or -1 before the first one. It is per WALK rather
  // than per decoder because two tracks are converted at once and each has its own instrument; it is what
  // the per-instrument transpose is keyed by (see `transposedSemitones`).
  int sampleId = -1;
  double carry = 0.0;
  // ---- THE FF4 PITCH SLIDE IS A STATE, NOT AN EVENT -----------------------------------------------
  //
  // `0xD6 PitchSlideOn` does not bend anything where it stands: docs/24 section 11.1 reads its handler
  // (`$0E5F`) storing operand 1 + 1 at `$0421` (the delay), operand 2 at `$0441` (the length) and
  // operand 3 at `$0461` - which is BOTH the arm test (`$0AB3`, `$1156`: zero means no slide) and the
  // SIGNED semitone amount (the sign is applied at `$119B`). The key-on path then re-loads those two
  // countdowns and ZEROES the accumulated bend (`$0B9C`-`$0BAD` and `$0BF5`), so EVERY note played
  // while the command is armed glides from its OWN pitch by `semitones` over `length` ticks and holds
  // there; `0xE6 PitchSlideOff` (`$0E8A`, clearing `$0461`) ends it, and the notes after it are plain.
  //
  // That is FF7's `0xA4` exactly - a ramp to an absolute offset over `length` ticks, cleared at every
  // note-on (player.cpp's note-on path emits that clear) - so the operands are LATCHED here and one
  // `0xA4` is emitted per note (see `emitArmedPitchSlide`).
  //
  // AND IT IS EMITTED AFTER THE NOTE'S OWN KEY-ON, which is why a covered note is SPLIT. AKAO's clock is
  // advanced by the note/tie/rest bytes, so a control event written before a note is READ before the
  // key-on that clears the slide - and every reader of the stream (the target driver, the lane model, the
  // player's cue order) applies that clear. FF7's own pitch bends are written the same way: in
  // `FF7PSF\415 The Birth of God.minipsf` the `A4 36 -1` sits INSIDE the note it bends, after the
  // key-on. So the note is written as `note(head)`, then the `0xA4`, then ties for the rest - with the
  // head taken from the driver's own delay, which is how this conversion stops dropping that operand.
  bool slideArmed = false;
  // The driver's delay countdown: operand 1 + 1 (`$0E5F: INC A`). The ramp starts that many ticks after
  // the key-on, and the note's head is chosen to land on it.
  int slideDelay = 0;
  // THE 0xDC PROGRAM LATCHED FOR THE PER-NOTE DECAY, and the GAIN byte it decays on (`0xDD` -> `$02E1+X`;
  // the driver's boot default is `$B1` = rate 17). The verdict is recorded as MODEL DATA
  // (`Sequence::driverExpressionDecays`), never as stream bytes - see that field's comment for the measured
  // encoder shift that decided it.
  std::vector<std::uint8_t> envelopeProgram;
  bool hasEnvelopeProgram = false;
  // THE TRACK'S OWN LEVEL when its 0xDC program was read. The driver multiplies the program level into
  // the voice volume, so every level this model writes is scaled by this - including the per-note restore,
  // which otherwise writes the raw program level back and undoes the song's own `v*v.50` scaling.
  int envelopeBase = 127;
  int gainRate = 17;
  std::uint8_t slideLength = 0;
  std::int8_t slideSemitones = 0;
  int level = 0;
  std::array<std::uint16_t, kFf4LoopLevelMax> loopStart{};
  std::array<std::uint8_t, kFf4LoopLevelMax> loopIncrement{};
  std::array<std::uint16_t, kFf4LoopLevelMax> loopRemaining{};

  [[nodiscard]] int previousLoopLevel() const {
    return (level != 0 ? level : kFf4LoopLevelMax) - 1;
  }
};

struct DropTally {
  std::size_t count = 0;
  std::string reason;
};

constexpr int kAramAddressLimit = 0x10000;
// THE PER-VOICE GAIN BYTE (`$02E1+X`, stride 2): the byte a 0xDC program's end decays on.
constexpr std::size_t kFf4VoiceGainAram = 0x02E1;

// The decoder/converter for one ARAM image.
// Defined below, beside the tables they read ("FF4's 0xDC VOLUME-ENVELOPE PROGRAMS", docs/27). Declared
// here because the decoder's 0xDC case uses them and it is defined above that block.
std::span<const std::uint8_t> ff4EnvelopeProgram(std::span<const std::uint8_t> rom,
                                                 std::span<const std::uint8_t> aram, std::uint8_t operand);
std::uint8_t psxReleaseRateForGainRate(std::uint8_t gainRate) noexcept;
std::uint8_t ff7VibratoCodeForFf4Rate(std::uint8_t ff4Rate, bool preferMusical = false) noexcept;

// FF7 vibrato shapes:
//   Shape 2: Unipolar-positive LFO form, used when faithful to the original SNES/FF4 driver (Replace Soundbanks mode).
//   Shape 6: Standard 39-step sine LFO form with ramp-in, used for typical FF7 style (Mapped / Apply Settings mode).
constexpr std::uint8_t kFf7VibratoShapeUnipolar = 2u;
constexpr std::uint8_t kFf7VibratoShapeSine = 6u;

class SongDecoder {
 public:
  SongDecoder(const std::uint8_t* aram, std::span<const std::uint8_t> rom, const Ff4Tables& tables,
              const SnesConvertOptions& options, InstrumentMapper& mapper,
              std::vector<std::string>* diagnostics, std::map<int, std::size_t>* commandCounts,
              bool convert)
      : aram_(aram),
        rom_(rom),
        tables_(tables),
        options_(options),
        mapper_(mapper),
        diagnostics_(diagnostics),
        commandCounts_(commandCounts),
        convert_(convert) {
    executed_.assign(kAramAddressLimit, 0);
    executedTick4_.assign(kAramAddressLimit, 0);
    executedTick7_.assign(kAramAddressLimit, 0);
    executedIndex_.assign(kAramAddressLimit, 0);
  }

  void walkTrack(int trackIndex, std::uint16_t start, Ff4Track& track, Ff7TrackBuild* build);

  // THE ECHO THE SONG ITSELF COMMANDS (`$D4` EVOL, `$D5` EFB), -1 when it never issues the command. Read
  // after the walk and carried on `Ff4Song`; see that field's comment for why the stream outranks the
  // snapshot's captured DSP block.
  [[nodiscard]] int commandedEchoVolume() const noexcept { return echoVolumeCommanded_; }
  [[nodiscard]] int commandedEchoFeedback() const noexcept { return echoFeedbackCommanded_; }

  void reportTallies() {
    if (diagnostics_ == nullptr) return;
    auto report = [&](const std::map<int, DropTally>& tallies, const char* verb) {
      for (const auto& entry : tallies) {
        diagnostics_->push_back("FF4 " + hex(static_cast<std::uint32_t>(entry.first), 2) + " " +
                                commandName(static_cast<std::uint8_t>(entry.first)) + " " + verb +
                                " " + std::to_string(entry.second.count) + " time(s): " +
                                entry.second.reason);
      }
    };
    report(dropped_, "dropped");
    report(folded_, "folded");
    report(operandDropped_, "lost an operand");
    report(clamped_, "clamped");
    report(undetermined_, "undetermined");
    if (noiseClockEvents_ > 0) {
      diagnostics_->push_back(
          "FF4 noise: " + std::to_string(noiseClockEvents_) +
          " $DF clock event(s) carried as the S-DSP's own NCK (0xAC bit 7 set), so the Player runs the "
          "noise generator at the APU's exact rate (docs/128)");
    }
    if (clampedNoteKeys_ > 0) {
      diagnostics_->push_back(
          "FF7 note keys: " + std::to_string(clampedNoteKeys_) +
          " note(s) were clamped into FF7's 0..191 key space. A per-instrument transpose changes where "
          "the notation is PLACED, so a part at the edge of the range loses part of its transpose at the "
          "limit; the notes are at the limit, not where the transpose asked for");
    }
    if (slidesLanded_ > 0) {
      diagnostics_->push_back(
          "FF4 pitch slides: " + std::to_string(slidesLanded_) +
          " note(s) carry an 0xA4 PitchSlide, one per key-on while 0xD6 PitchSlideOn was armed, so every "
          "note covered by the command bends from its own pitch and the notes after 0xE6 PitchSlideOff do "
          "not - which is what the FF4 driver does (`$0B9C-$0BAD` re-loads the arm at every key-on, "
          "`$0E8A` clears it)");
    }
    if (envelopeRearms_ > 0) {
      diagnostics_->push_back(
          "FF4 note envelope: " + std::to_string(envelopeRearms_) +
          " note(s) re-arm their track's 0xDC volume program at the key-on, which is the driver's own "
          "stepper behaviour ($0C3C copies $0320 into $0340) and is what makes a rising program audible as "
          "a per-note fade-in; the song path writes the program once instead");
    }
  }

  // ONE FF4 `0xEA` OR `0xEB`, AS THE PER-CHANNEL FACT IT IS. docs/31 section 3.4: those handlers set and
  // clear THIS track's bit in the driver's EON shadow (dp `$7E`), which the per-frame mixer writes to the
  // DSP, so echo is a property of a channel and can change mid-song. The FF7 format has only the
  // song-level `0xC2`/`0xC3`, and there is no spare opcode to invent a per-channel one (docs/31 section
  // 6.1 step 8), so the transitions are collected here and collapsed into the song-level union once every
  // track has been walked - docs/31's option (b1).
  struct ReverbTransition {
    std::int32_t tick = 0;
    int track = 0;
    bool on = false;
  };
  void noteReverbTransition(std::int32_t tick, int track, bool on) {
    reverbTransitions_.push_back(ReverbTransition{tick, track, on});
  }
  // THE SONG'S ECHO STATE IS PER TRACK, and every transition is kept: the converter writes each one to
  // the track that asked for it (the driver's `0xC2` sets that track's voice's echo send), and the
  // diagnostic names the tracks. There is no song-level union any more - it was the defect.
  [[nodiscard]] const std::vector<ReverbTransition>& reverbTransitions() const {
    return reverbTransitions_;
  }
  [[nodiscard]] const std::vector<akseq::codec::akao::Sequence::DriverExpressionDecay>&
  expressionDecays() const {
    return expressionDecays_;
  }

 private:
  void tally(std::map<int, DropTally>& into, int opcode, const std::string& reason) {
    ++into[opcode].count;
    into[opcode].reason = reason;
  }

  // The FF4 track a walk belongs to. `TrackWalk::track` is set for every walk this decoder performs; the
  // fallback exists so a future non-converting walk cannot turn a null pointer into a crash.
  [[nodiscard]] static int trackIndex(const TrackWalk& walk) {
    return walk.track != nullptr ? walk.track->index : 0;
  }

  // THE PER-INSTRUMENT TRANSPOSE for the instrument this track currently has selected, in semitones.
  //
  // ZERO FOR EVERYTHING THE OPTION DOES NOT NAME, which is the default: an empty map means no track is
  // moved at all, so a caller that does not use the mapping modal's transpose box gets byte-for-byte the
  // conversion it got before. A track that has sent no 0xDB yet has no instrument to key off and is left
  // alone rather than guessed at.
  [[nodiscard]] int transposedSemitones(const TrackWalk& walk) const {
    if (walk.sampleId < 0 || options_.instrumentTransposeSemitones.empty()) return 0;
    const auto it = options_.instrumentTransposeSemitones.find(walk.sampleId);
    return it == options_.instrumentTransposeSemitones.end() ? 0 : it->second;
  }

  std::int32_t emitNote(TrackWalk& walk, int key, int length, Category category);
  // `ticks` written as FF7 tie events, EXACTLY (the tail of a note split to make room for its slide).
  std::int32_t emitLengthSpan(TrackWalk& walk, int ticks, Category category);
  // THE SLIDE A NOTE OWES while `0xD6 PitchSlideOn` is armed, written AFTER the note's own key-on.
  void emitArmedPitchSlide(TrackWalk& walk, std::int32_t noteTick);
  // RECORDS (not emits) the 0xDC program this note re-arms: one `Sequence::DriverExpressionDecay` per
  // note, with the end level the GAIN exponential reaches inside the note's own span. Model data only -
  // the byte stream is untouched, which is what keeps `ff4_spc_export`'s note-for-note comparison true.
  void recordNoteEnvelope(TrackWalk& walk, std::int32_t noteTick, int soundingTicks);
  // THE SOUND-EFFECT PATH'S PER-NOTE CHAIN, when `rearmVolumeEnvelopePerNote` is set: `0xA8` to the
  // program's first level then one `0xA9` per monotonic run, written at the note's own tick. This is the
  // driver re-arming the note envelope at every key-on (`$0C3C`), which is what makes a resident effect
  // sample's rising 0xDC program audible as a fade-in on every note.
  void emitVolumeEnvelopeRearm(TrackWalk& walk, std::int64_t noteTick);
  // The nearest expression level any of the driver's own envelope programs contains (0 excluded). A decay
  // target outside this vocabulary would be a number the cartridge never wrote.
  [[nodiscard]] int snapToProgramLevel(int level);
  void convertCommand(TrackWalk& walk, std::uint8_t opcode,
                      const std::array<std::uint8_t, 3>& args);
  void pushFf7(TrackWalk& walk, std::uint8_t opcode, Category category, const char* mnemonic,
               std::int64_t tick, std::span<const std::uint8_t> raw);

  const std::uint8_t* aram_;
  // THE ROM, for the data only the ROM carries (docs/27): the 0xDC envelope programs are copied into ARAM
  // by the driver's boot code, so a ROM-built ARAM image has none of them. Empty on the SPC path, which
  // needs no fallback because a real snapshot has the driver's own copy.
  std::span<const std::uint8_t> rom_;
  const Ff4Tables& tables_;
  const SnesConvertOptions& options_;
  InstrumentMapper& mapper_;
  std::vector<std::string>* diagnostics_;
  std::map<int, std::size_t>* commandCounts_;
  bool convert_ = false;
  // The echo mapping is one decision for the whole song, so its diagnostic is printed once rather than
  // once per D4 event - a song may set the volume repeatedly inside a fade.
  bool echoReported_ = false;
  // The driver's own $D4/$D5 operands, for the song-level S-DSP echo state (`Ff4Song`'s fields).
  int echoVolumeCommanded_ = -1;
  int echoFeedbackCommanded_ = -1;
  double currentBpm_ = 100.0;

  std::vector<std::uint8_t> executed_;
  std::vector<std::int32_t> executedTick4_;
  std::vector<std::int32_t> executedTick7_;
  std::vector<std::int32_t> executedIndex_;

  std::map<int, DropTally> dropped_;
  std::map<int, DropTally> folded_;
  std::map<int, DropTally> operandDropped_;
  std::map<int, DropTally> clamped_;
  std::map<int, DropTally> undetermined_;
  // Every `0xEA`/`0xEB` seen, in walk order (so NOT sorted by tick: tracks are walked one after
  // another). `reverbUnionEvents()` sorts them before sweeping.
  std::vector<ReverbTransition> reverbTransitions_;
  std::vector<akseq::codec::akao::Sequence::DriverExpressionDecay> expressionDecays_;
  std::vector<std::uint8_t> envelopeLevels_;
  // Note keys the FF7 key space could not hold, counted in `emitNote` and reported once. See the line
  // there: a clamped key is a partially applied transpose, and it used to be silent.
  std::size_t clampedNoteKeys_ = 0;
  // The `0xA4` ramps landed by `emitArmedPitchSlide`, counted so the per-song report can say how many
  // notes carried the armed slide rather than only that the command was seen.
  std::size_t slidesLanded_ = 0;
  // `$DF` events carried as the S-DSP NCK (0xAC bit 7). Reported once, like the echo decision: one line
  // that says the generator runs at the APU's rate, which is the invariant docs/128 pins.
  std::size_t noiseClockEvents_ = 0;
  // The per-note 0xDC re-arms a sound-effect import wrote (see `emitVolumeEnvelopeRearm`), reported once.
  std::size_t envelopeRearms_ = 0;
};

void SongDecoder::pushFf7(TrackWalk& walk, std::uint8_t opcode, Category category,
                          const char* mnemonic, std::int64_t tick,
                          std::span<const std::uint8_t> raw) {
  Event e;
  e.opcode = opcode;
  e.category = category;
  e.mnemonic = mnemonic;
  e.tick = static_cast<std::int32_t>(tick);
  e.operandBytes = static_cast<std::uint8_t>(raw.size());
  for (std::size_t i = 0; i < raw.size() && i < e.raw.size(); ++i) e.raw[i] = raw[i];
  // The same convenience fields the FF7 decoder fills, so a re-decode of the encoded bytes and the
  // model agree about `operand` / `signedOperand` as well as about the bytes.
  if (raw.size() == 1) {
    e.operand = raw[0];
    e.signedOperand = static_cast<std::int8_t>(raw[0]);
  } else if (raw.size() == 2) {
    const std::uint16_t v = static_cast<std::uint16_t>(raw[0] | (raw[1] << 8));
    e.operand = v;
    e.signedOperand = static_cast<std::int16_t>(v);
  } else if (raw.size() == 3) {
    e.operand = raw[0];
    e.signedOperand = static_cast<std::int16_t>(raw[1] | (raw[2] << 8));
  }
  walk.ff7->events.push_back(e);
}

std::int32_t SongDecoder::emitNote(TrackWalk& walk, int key, int length, Category category) {
  // FF7 lacks four of FF4's fifteen lengths, and each of the four is the SUM of two FF7 lengths, so
  // the note is written as a note plus a tie (a rest as two rests) and the clock advances by the FF4
  // length EXACTLY. See the header: the previous nearest-with-a-remainder scheme is what made a
  // 48-tick note come out as 3 ticks and left every later onset three ticks late.
  //
  // The remainder is applied only when the split cannot be exact, which with the documented driver
  // table never happens; it is kept so a future table cannot make the timeline drift without bound.
  const int wanted = std::max(1, length + static_cast<int>(std::lround(walk.carry)));
  const Ff7LengthSplit split = splitFf4NoteLength(wanted);

  std::int32_t tick = static_cast<std::int32_t>(walk.tick7);
  std::int32_t emitted = 0;
  for (int part = 0; part < split.parts; ++part) {
    const std::size_t index = static_cast<std::size_t>(split.index[part]);
    const std::int32_t delta = static_cast<std::int32_t>(deltaTimeTable()[index]);
    // Only the first part carries the event's own kind. The rest are what the format uses to hold a
    // note longer than one length: a TIE, which the player extends the note by. A rest has no note to
    // extend, so its second part is a second rest.
    const Category partCategory =
        (part == 0) ? category : (category == Category::Rest ? Category::Rest : Category::Tie);

    if (partCategory == Category::Note) {
      // An absolute key is reproduced exactly: the class is `key % 12` and the octave register is set
      // to `key / 12`, which is what the FF7 decoder computes as `octave * 12 + op / 11`.
      //
      // THE CLAMP IS REAL AND IT IS REPORTED. FF7's key space is 0..191 (16 octaves of `% 12` plus an
      // octave register), and a per-instrument transpose is meant to change the NOTATION rather than
      // retune the source - so a part near the ceiling can be pushed past it and lose part of its
      // transpose here. Silence was the old behaviour: the tail was clamped and nothing counted it, so
      // a transpose could look as though it had taken effect. The tally names the transpose, and it is
      // only ever charged when the un-transposed key was itself inside the range.
      const int clampedKey = std::clamp(key, 0, 191);
      if (key != clampedKey) ++clampedNoteKeys_;
      const int octave = clampedKey / 12;
      // The octave register is written out before the FIRST note of every track, even when it is 0.
      // Relying on the decoder's implicit initial octave 0 is legal but leaves the stream ambiguous
      // to every reader that asks "was this note emitted before its octave was known?" - psfinfo
      // says exactly that ("note(s) decoded before any Octave event"). Three bytes per track buys a
      // stream whose octave is stated rather than assumed.
      if (!walk.ff7->sawOctaveEvent || walk.ff7->octave != octave) {
        const std::array<std::uint8_t, 1> raw{static_cast<std::uint8_t>(octave)};
        pushFf7(walk, 0xA5, Category::Control, "Octave", tick, raw);
        walk.ff7->octave = octave;
        walk.ff7->sawOctaveEvent = true;
      }
      Event note;
      note.opcode = static_cast<std::uint8_t>((clampedKey % 12) * 11 + split.index[part]);
      note.category = Category::Note;
      note.mnemonic = "Note";
      note.tick = tick;
      note.deltaTime = delta;
      note.duration = std::max<std::int32_t>(delta - 2, 0);
      note.key = clampedKey;
      if (!walk.ff7->sawOctaveEvent) ++walk.ff7->notesBeforeOctave;
      walk.ff7->events.push_back(note);
    } else {
      const bool isTie = partCategory == Category::Tie;
      Event note;
      note.opcode = static_cast<std::uint8_t>((isTie ? 12 : 13) * 11 + split.index[part]);
      note.category = partCategory;
      note.mnemonic = isTie ? "Tie" : "Rest";
      note.tick = tick;
      note.deltaTime = delta;
      if (isTie) note.duration = std::max<std::int32_t>(delta - 2, 0);
      walk.ff7->events.push_back(note);
    }
    tick += delta;
    emitted += delta;
  }

  walk.carry = static_cast<double>(wanted - emitted);
  return emitted;
}

void SongDecoder::emitArmedPitchSlide(TrackWalk& walk, std::int32_t noteTick) {
  if (!walk.slideArmed || walk.ff7 == nullptr) return;
  // AFTER THE NOTE'S KEY-ON, because every reader of the stream applies the key-on's slide clear: the
  // target driver clears the accumulated offset, this repo's lane model clears it, and the Player emits
  // the clear as a cue at the note's frame. A slide written BEFORE the note would therefore be cancelled
  // by the very key-on it belongs to - while the MODEL still showed it, which is how the Pitch Wheel tab
  // came to draw Fabul's bends but leave them out. The covered note is split so the slide has a tick of
  // its own to sit on: see `TrackWalk::slideArmed`.
  const std::array<std::uint8_t, 2> raw{walk.slideLength,
                                        static_cast<std::uint8_t>(walk.slideSemitones)};
  pushFf7(walk, 0xA4, Category::Control, "PitchSlide", noteTick, raw);
  ++slidesLanded_;
}

void SongDecoder::recordNoteEnvelope(TrackWalk& walk, std::int32_t noteTick, int soundingTicks) {
  if (walk.ff7 == nullptr || !walk.hasEnvelopeProgram || walk.envelopeProgram.empty()) return;
  // THE PROGRAM'S FIRST LEVEL is what the note starts at (the stepper's first read). FOR A SOUND EFFECT
  // (voiceSustainHolds) the DECAY starts when the program's final 0x00 clears ADSR1, i.e. after the program
  // has stepped through its bytes: the level it starts from is the program's LAST byte and the span it has
  // left is the note's full sounding span minus the program's own steps (one step per effect tick - the
  // stepper advances every two main loops, ~9 ms). Using the first level over the whole note (the song-path
  // fold) made long effect notes hold a level the hardware had already decayed, which is why our renders
  // ran past the fixtures on effects 107/108 and why their note envelope's rising attack was overridden.
  const bool effectsPath = options_.voiceSustainHolds;
  const int programSteps = effectsPath ? std::max<int>(static_cast<int>(walk.envelopeProgram.size()) - 1, 0) : 0;
  const int decaySpan = effectsPath ? std::max(soundingTicks - programSteps, 1) : soundingTicks;
  const auto levelToExpression = [](std::uint8_t level) {
    return static_cast<std::uint8_t>((level >> 1) & 0x7F);
  };
  const int startLevel = static_cast<int>(levelToExpression(
      effectsPath ? walk.envelopeProgram.back() : walk.envelopeProgram.front()));
  // THE END: at the program's final 0x00 the driver clears ADSR1 (`$11F7`) and the voice decays on its GAIN
  // byte while the gate is still open. `chip::snes::gainDecayToSilenceMs` is that byte's measured -60 dB
  // time, so the time constant is decayMs/1000/ln(1000); over a note SHORTER than the decay the voice only
  // droops, and the level it has reached is what gets recorded. Fight 2's rates 3 and 13 (70 s and 7 s)
  // droop a percent or two over a note - the cartridge's hold; the Prelude's harps at rate 19 (0.32 s)
  // reach about 59%, a real pluck. Rate 0 is a HOLD and records nothing.
  const unsigned rate = static_cast<unsigned>(walk.gainRate & 0x1F);
  const double decayMs = chip::snes::gainDecayToSilenceMs(rate);
  if (!std::isfinite(decayMs) || decayMs <= 0.0) return;
  const double secondsPerTick = 60.0 / (std::max(currentBpm_, 1.0) * static_cast<double>(kPpqn));
  const double tauSeconds = decayMs / 1000.0 / std::log(1000.0);
  const double span = static_cast<double>(std::clamp(decaySpan, 1, 255));
  const double endLevel = static_cast<double>(startLevel) * std::exp(-(span * secondsPerTick) / tauSeconds);
  // THE END LEVEL. A song's decay target snaps to a level the driver's programs actually contain, because a
  // decay that lands between two program steps would be a number the cartridge never wrote. A SOUND EFFECT's
  // post-program decay is a continuous exponential, not a program step, so it may go all the way to 1: the
  // snap made effect 108's long dive stop at 8/127 = 6.3% of full amplitude (the lowest level any program
  // contains), which stays above the 1% audibility line and kept the tail audible to the note's end - the
  // fixture goes quiet ~0.55 s earlier. Measured on 108: the recorded target was 8; the exponential asks 2.
  const int target = effectsPath ? std::max(1, static_cast<int>(std::llround(endLevel)))
                                 : snapToProgramLevel(static_cast<int>(std::llround(endLevel)));
  // BELOW ONE EXPRESSION STEP OF DROOP (or unrepresentable): a hold, and the model says so by recording
  // nothing - exactly the "no decay" answer a rate-0 hold gets above.
  if (target >= startLevel) return;
  akseq::codec::akao::Sequence::DriverExpressionDecay decay;
  decay.tick = noteTick + programSteps;
  decay.track = static_cast<std::uint8_t>(walk.track != nullptr ? walk.track->index : 0);
  const auto scaleByTrack = [&walk](int level) {
    const int base = walk.envelopeBase > 0 ? walk.envelopeBase : 127;
    return static_cast<int>((base * level + 63) / 127);
  };
  decay.from = static_cast<std::uint8_t>(scaleByTrack(startLevel));
  decay.to = static_cast<std::uint8_t>(scaleByTrack(target));
  decay.length = static_cast<std::uint16_t>(std::clamp(decaySpan, 1, 255));
  expressionDecays_.push_back(decay);
}

void SongDecoder::emitVolumeEnvelopeRearm(TrackWalk& walk, std::int64_t noteTick) {
  if (walk.ff7 == nullptr || !walk.hasEnvelopeProgram || walk.envelopeProgram.empty()) return;
  const std::vector<std::uint8_t>& program = walk.envelopeProgram;
  const auto levelToExpression = [](std::uint8_t level) {
    return static_cast<std::uint8_t>((level >> 1) & 0x7F);
  };
  const int base = walk.envelopeBase > 0 ? walk.envelopeBase : 127;
  const auto scaled = [base, &levelToExpression](std::uint8_t level) {
    return static_cast<std::uint8_t>((base * static_cast<int>(levelToExpression(level)) + 63) / 127);
  };
  // THE FIRST LEVEL IS THE KEY-ON'S LEVEL. The driver zeroes $0360 and reads the program's first byte two
  // main loops later (~9 ms, under one model tick at the effect clock), so the first level is what the note
  // audibly starts at; the model's one-tick resolution cannot express the 9 ms silence.
  const std::array<std::uint8_t, 1> start{scaled(program.front())};
  pushFf7(walk, 0xA8, Category::Control, "Expression", noteTick, start);
  // One 0xA9 per monotonic run, its length the run's step count (one program step per model tick - the
  // effect clock is 9.6 ms and the stepper advances every two 4.5 ms main loops). Flat runs need no event.
  std::size_t at = 1;
  std::int64_t currentTick = noteTick;
  while (at < program.size()) {
    const bool rising = program[at] > program[at - 1];
    const bool falling = program[at] < program[at - 1];
    std::size_t end = at;
    while (end < program.size() &&
           ((rising && program[end] >= program[end - 1]) ||
            (falling && program[end] <= program[end - 1]) ||
            (!rising && !falling && program[end] == program[end - 1]))) {
      ++end;
    }
    const std::size_t steps = end - at + (rising || falling ? 1u : 0u);
    if (rising || falling) {
      const std::size_t length = std::min<std::size_t>(steps, 255u);
      if (steps != length) {
        tally(clamped_, 0xDC, "an envelope program's run is longer than 0xA9's one-byte length");
      }
      const std::array<std::uint8_t, 2> raw{static_cast<std::uint8_t>(length),
                                           scaled(program[end - 1])};
      pushFf7(walk, 0xA9, Category::Control, "ExpressionFade", currentTick, raw);
      currentTick += static_cast<std::int64_t>(length);
      if (walk.ff7 != nullptr) walk.ff7->volume = scaled(program[end - 1]);
    }
    at = end;
  }
  ++envelopeRearms_;
}

int SongDecoder::snapToProgramLevel(int level) {
  if (envelopeLevels_.empty()) {
    std::set<std::uint8_t> levels;
    for (int preset = 0; preset < 20; ++preset) {
      const std::span<const std::uint8_t> program =
          ff4EnvelopeProgram(rom_, std::span<const std::uint8_t>(aram_, kAramSize),
                             static_cast<std::uint8_t>(preset));
      for (const std::uint8_t byte : program) {
        levels.insert(static_cast<std::uint8_t>((byte >> 1) & 0x7F));
      }
    }
    levels.erase(0);
    envelopeLevels_.assign(levels.begin(), levels.end());
  }
  int best = -1;
  int bestDistance = 128;
  for (const std::uint8_t candidate : envelopeLevels_) {
    const int distance = std::abs(static_cast<int>(candidate) - level);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(candidate);
    }
  }
  return best;
}

std::int32_t SongDecoder::emitLengthSpan(TrackWalk& walk, int ticks, Category category) {
  if (walk.ff7 == nullptr || ticks <= 0) return 0;
  const std::vector<int> parts = ff7LengthParts(ticks);
  const auto table = deltaTimeTable();
  // LOCAL CURSOR, RETURNED TO THE CALLER: the same contract `emitNote` has, so the caller advances the
  // walk once. Advancing here as well was measured as a 2x over-run of every split note - the notes after
  // the first landed at twice their real ticks (Fabul's second note at 280 instead of 144).
  std::int32_t tick = static_cast<std::int32_t>(walk.tick7);
  std::int32_t emitted = 0;
  for (const int value : parts) {
    // The table's own index, which is how the opcode is built (`akao::deltaTimeTable()` order).
    int index = 0;
    for (std::size_t i = 0; i < table.size(); ++i) {
      if (static_cast<int>(table[i]) == value) {
        index = static_cast<int>(i);
        break;
      }
    }
    const bool isTie = category != Category::Rest;
    Event note;
    note.opcode = static_cast<std::uint8_t>((isTie ? 12 : 13) * 11 + index);
    note.category = isTie ? Category::Tie : Category::Rest;
    note.mnemonic = isTie ? "Tie" : "Rest";
    note.tick = tick;
    note.deltaTime = value;
    if (isTie) note.duration = std::max(value - 2, 0);
    walk.ff7->events.push_back(note);
    tick += value;
    emitted += value;
  }
  return emitted;
}

void SongDecoder::convertCommand(TrackWalk& walk, std::uint8_t opcode,
                                 const std::array<std::uint8_t, 3>& args) {
  const std::int64_t tick = walk.tick7;
  auto push0 = [&](std::uint8_t code, Category category, const char* name) {
    pushFf7(walk, code, category, name, tick, std::span<const std::uint8_t>{});
  };
  auto push1 = [&](std::uint8_t code, Category category, const char* name, std::uint8_t a) {
    const std::array<std::uint8_t, 1> raw{a};
    pushFf7(walk, code, category, name, tick, raw);
  };

  switch (opcode) {
    case 0xD2: {
      const int fade = args[0] | (args[1] << 8);
      const double bpm = ff4TempoToBpm(args[2]);
      if (bpm > 0.0) currentBpm_ = bpm;
      const std::uint16_t period = ff7PeriodForBpm(bpm);
      if (fade == 0) {
        const std::array<std::uint8_t, 2> raw{static_cast<std::uint8_t>(period & 0xFF),
                                             static_cast<std::uint8_t>((period >> 8) & 0xFF)};
        pushFf7(walk, 0xE8, Category::Tempo, "Tempo", tick, raw);
        walk.ff7->emittedTempo = true;
      } else {
        const int limit = std::clamp(fade, 1, 255);
        if (limit != fade) {
          tally(clamped_, 0xD2,
                "the FF4 fade length is 16-bit and 0xE9's length operand is one byte");
        }
        const std::array<std::uint8_t, 3> raw{static_cast<std::uint8_t>(limit),
                                             static_cast<std::uint8_t>(period & 0xFF),
                                             static_cast<std::uint8_t>((period >> 8) & 0xFF)};
        pushFf7(walk, 0xE9, Category::Tempo, "TempoFade", tick, raw);
        tally(folded_, 0xD2,
              "a tempo fade is 0xE9 (length, period). The FF7 PLAYER applies only 0xE8, so the "
              "fade's target tempo is not auditioned; it is in the model and the encoder");
      }
      break;
    }
    case 0xD4: {
      // FF4's ECHO VOLUME (EVOL, 0..127) becomes the PSX reverb depth, FULL SCALE ONTO FULL SCALE.
      //
      // 0xEA ReverbDepth is a 16-BIT depth in two operands (player.cpp:1038-1042), so it has to be
      // written as a pair - emitting it with one operand is a genuine desync, because the encoder lays
      // the next event at opcode+2 while the decoder reads opcode+3. The round-trip test is what caught
      // that, and the pair form is kept.
      //
      // WHAT CHANGED AND WHY IT MATTERS. The depth used to be the raw byte, `{args[0], 0}`. The player
      // treats 10240 as full wet (`spu_reverb.h` setDepth, the value every FF7 song writes), so a raw
      // 0..127 asked for at most 1.2% wet: the echo was converted into nothing audible. The scale here is
      // EVOL's own full scale onto that one, and the mapped value is reported so it can be checked.
      //
      // THE DELAY IS NOT CONSULTED HERE, and that is deliberate. This case sets the WET LEVEL, which is a
      // function of the FF4 volume and nothing else; the PRESET is a property of the sequence header, is
      // chosen in `decodeAram` from the delay, and is reported there beside the header it is written into.
      // An earlier version passed the delay in here too and named the preset in this line - which, with
      // `deriveReverbFromEcho` off, described a preset the header was not carrying. `psxReverbFromEchoDelay` still
      // returns both because the reporting mode prints them as one table; the converter uses only what
      // each site owns.
      // FF4'S DRIVER WRITES EVOL = OPERAND >> 1 (2026-11-09). MEASURED: every FF4 snapshot checked runs
      // EVOL 35 while its `$D4` operand is 70 (01 The Prelude, 04 Theme of Love, 13 Fight 2) -- the same
      // halving FF5's `$F5` and FF6's `$F2` have. Mapping the operand 1:1 doubled the echo (the user's
      // "far too much reverb").
      const PsxReverbChoice echo = psxReverbFromEchoDelay(static_cast<std::uint8_t>(args[0] >> 1), 0.0);
      // THE S-DSP EVOL THE DRIVER WRITES, kept for the song-level echo state: the driver's handler
      // stores `operand >> 1` into the EVOL shadows ($05xx), and this is the same halving (see the
      // measurement above). `Ff4Song::commandedEchoVolume` carries it to `decodeSpcToFf7`.
      echoVolumeCommanded_ = static_cast<int>(static_cast<std::uint8_t>(args[0] >> 1));
      const std::array<std::uint8_t, 2> raw{static_cast<std::uint8_t>(echo.depth & 0xFFu),
                                            static_cast<std::uint8_t>(echo.depth >> 8)};
      pushFf7(walk, 0xEA, Category::Control, "ReverbDepth", tick, raw);
      char line[256];
      std::snprintf(line, sizeof(line),
                    "echo depth: FF4 D4 volume %u of 127 -> 0xEA depth %u of %u (EVOL's full scale onto "
                    "the player's full wet; the raw byte would have been %.1f%% wet)",
                    static_cast<unsigned>(args[0]), static_cast<unsigned>(echo.depth),
                    static_cast<unsigned>(kPsxReverbDepthFullWet),
                    100.0 * static_cast<double>(args[0]) / static_cast<double>(kPsxReverbDepthFullWet));
      if (diagnostics_ != nullptr && !echoReported_) {
        echoReported_ = true;
        diagnostics_->push_back(line);
      }
      break;
    }
    case 0xD5: {
      // NEITHER OPERAND IS CONVERTIBLE, and saying so is the whole of this case.
      //
      //   * operand 1 is the echo FEEDBACK (EFB). The PSX reverb has no feedback register: the comb and
      //     wall coefficients inside the chosen preset fix the decay, so there is nowhere to put it.
      //     The old code wrote it into 0xEA as the reverb DEPTH, which is a different quantity - the wet
      //     volume - so a feedback of 85 was asking for a wet level of 0.8%, and the FF7 side both lost
      //     the feedback and mis-set the volume.
      //   * operand 2 is the FIR coefficient SET index. The S-DSP filters its feedback path through an
      //     8-tap FIR; the PSX reverb has no user filter at all, so this is dropped by topology rather
      //     than by choice.
      tally(operandDropped_, 0xD5,
            "the echo feedback (EFB) and the FIR coefficient set have no PSX counterpart: the preset's "
            "own comb coefficients fix the decay and the PSX reverb has no user filter. Only the echo "
            "volume (D4) reaches the PSX side, as reverb depth");
      // FOR THE S-DSP TARGET BOTH OPERANDS ARE REAL: EFB is the chip's feedback register and the FIR set
      // index is the driver's own coefficient set. The S-DSP engine plays from the song-level echo state,
      // so the feedback travels there (`commandedEchoFeedback`); the FIR SET INDEX cannot travel - the
      // coefficients live in the driver's table, not in the stream - so the captured block keeps them and
      // the loss is named here rather than silently substituted.
      echoFeedbackCommanded_ = static_cast<int>(args[0]);
      break;
    }
    case 0xD6: {
      // ---- THE ARM, LATCHED RATHER THAN EMITTED WHERE IT STANDS -------------------------------------
      //
      // The user's report: "the first pitch slide in works, but then the pitch stays at a high note when
      // it should be repeating the slides on every note and then returning to 0" (20 Fabul), and Another
      // Moon's dive is the same shape. The old code emitted ONE `0xA4` at the command's own tick and
      // dropped `0xE6`: MEASURED against it, Fabul landed 2 slides where 10 notes are covered - so only
      // the first note bent, because the Player re-zeroes a slide at every note-on (and the target driver
      // HOLDS the offset, which is what "stays at a high note" is) - and Another Moon's -24 dive was
      // written at tick 0, i.e. across the two rests, so the note's own key-on reset it and the dive never
      // reached the note at all.
      //
      //       // "So for fabul you're not resetting the pitch back to 0 when the notes that don't bend are
      //       //  played. You also can't see the pitch bending in the pitch wheel tab view (though the notes
      //       //  themselves are bending in the sequencer like they should)."
      //
      //       // "So for fabul you're not resetting the pitch back to 0 when the notes that don't bend are
      //       //  played. You also can't see the pitch bending in the pitch wheel tab view (though the notes
      //       //  themselves are bending in the sequencer like they should)."
      //
      // WHAT THE DRIVER ACTUALLY DOES is `TrackWalk::slideArmed`'s comment: the operands are STORED, and
      // every key-on re-loads them and zeroes the bend, so each note covered by the command glides from
      // its own pitch. One `0xA4` per note is that behaviour (see `emitArmedPitchSlide`), and `0xE6`
      // below ends it - which is the "returning to 0" half of the report. THE NOTE IS SPLIT so the
      // `0xA4` can be written after the key-on that clears it, which is also what puts that bend on the
      // Pitch Wheel tab's own curve instead of cancelling it there.
      walk.slideDelay = static_cast<int>(args[0]) + 1;  // the driver's own countdown: `$0E5F: INC A`
      walk.slideLength = static_cast<std::uint8_t>(std::clamp<int>(args[1], 0, 255));
      walk.slideSemitones = static_cast<std::int8_t>(args[2]);
      // A ZERO SEMITONE AMOUNT IS NOT A SLIDE: `$0E6E` stores it at `$0461`, which is the arm test, and
      // the handler itself returns early on it (`$0E71 BEQ $0E89`). A LENGTH OF ZERO is the same outcome
      // from the other end - `$0460` is then already expired and the consumer never steps (`$1166`) -
      // and it must not be emitted either, because FF7's `0xA4` reads a length of 0 as 256 ticks.
      walk.slideArmed = walk.slideSemitones != 0 && walk.slideLength != 0;
      if (walk.slideLength != args[1]) {
        tally(clamped_, 0xD6, "the FF4 pitch-slide length is clamped to 0..255");
      }
      tally(folded_, 0xD6,
            "FF4's PitchSlideOn is a STATE the driver re-loads at every key-on ($0B9C-$0BAD), so it "
            "becomes one 0xA4 PitchSlide per note it covers rather than one bend at the command; the note "
            "is split at the driver's own delay so the ramp starts where FF4 starts it");
      break;
    }
    case 0xD7: {
      // THE TREMOLO'S DELAY IS THE SAME UNIT AS THE VIBRATO'S, so it takes the same driver `+ 1`:
      // `$0E8E: INC A` / `$0E8F: MOV !$03A1+X,A` is the handler, and the live counter `$03C0` is
      // decremented in the same block of the driver as the vibrato's `$0400` ($11B5-$11CD), so it steps
      // once per sequence tick. It was written through unadjusted, which is one tick short - see the D8
      // case for the two-song measurement that fixes the unit.
      const int delayTicks = std::clamp(static_cast<int>(args[0]) + 1, 0, 255);
      // THE RATE IS A DIVISOR ON THE SAME BASE as the vibrato's (docs/32: same block structure, the
      // same $10C7 divide - the law itself is [U] for the tremolo, no song window was measured), and
      // the emitted shape 0 loops over 2 entries, so the code is loop-aware like the vibrato's.
      const int tremDivisor = static_cast<int>(args[1]) >> 1;
      int tremCode = 1;
      if (tremDivisor > 0) {
        const double tremHz = kFf4VibratoRateK / static_cast<double>(tremDivisor);
        tremCode = std::clamp(static_cast<int>(std::lround(kFf7LfoStepHz / (tremHz * 2.0))), 1, 127);
      }
      const std::array<std::uint8_t, 3> raw{static_cast<std::uint8_t>(delayTicks),
                                            static_cast<std::uint8_t>(tremCode), 0};
      pushFf7(walk, 0xB8, Category::Control, "Tremolo", tick, raw);
      // 0xB8's third operand is the SHAPE, not the depth (player.cpp:839-846); FF4's third is the
      // depth, so the depth goes to 0xB9 where the player reads it.
      push1(0xB9, Category::Control, "TremoloDepth", args[2]);
      break;
    }
    case 0xD8: {
      // ---- THE VIBRATO IS UNIPOLAR, SO THE SHAPE IS 2 AND NOT 0, AND THE RATE GOES ON FF7'S GRID ----
      //
      // Measured on the hardware through Mesen 2 MCP (docs/24 sections 12-13, scratch/mesen_verify_report
      // .md and scratch/mesen_rydia.tsv): FF4's vibrato accumulator is ONE-SIDED - 0 signed-negative
      // values across the 14 modulating voices, 47/47 steady segments with nothing below the note's own
      // pre-modulation pitch - so it rides ABOVE the note by D/2 on average (measured mean/depth 0.45).
      // The player's shape tables (lfo_forms.h, read through the player's own indexing) make
      //   shape 0 = LFO_FORM_00 = BIPOLAR     (steady state {-32767, +32767})
      //   shape 2 = LFO_FORM_02 = UNIPOLAR +  (0, +16383, 0, +24575 ... mean 0.44 of full scale)
      // so shape 2 is FF4's vibrato, and emitting it supplies the polarity AND the +D/2 mean. It ALSO
      // halves the peak-to-peak, because shape 2's peak equals shape 0's (20.34 -> 10.17 cents at depth
      // 20), which is exactly the hardware's 10.07-10.59 - so the depth operand passes through UNCHANGED
      // and a further depth scale must NOT be applied (the verification refuted that over-correction).
      //
      // THE RATE CANNOT BE EXACT. FF4's law is 107/(r>>1) Hz (4.28 Hz for the corpus's common r = 50) and
      // the player's is 6.25/code, so the code is 6.25*(r>>1)/107 = 1.46 - not an integer. The shipped
      // codes bracket it at -27% (code 2) and +46% (code 1), and the nearest code BY RATIO is 2, so that
      // is what this picks; the residual is recorded as a loss rather than hidden, because FF7's 0xB4 rate
      // is one byte and no code lands on 4.28 Hz. docs/32 carries the loss in its schema.
      //
      // ---- THE DELAY IS `operand1 + 1` SEQUENCE TICKS, NOT FRAMES ----
      //
      // The delay needs NO timebase conversion at all: it is already in the unit the whole conversion
      // speaks. The hardware's counter is a tick count and the emitted 0xB4 is read in FF7 ticks, and
      // the converter maps FF4 ticks onto FF7 ticks 1:1 everywhere else (the note-length table, and the
      // D6 pitch slide's own delay at `walk.slideDelay = args[0] + 1`), so the operand is written
      // through with the driver's own `+ 1` (`$0EC0: BC INC A` / `$0EC1: MOV !$03E1+X,A`, and the
      // key-on path at `$0BCA`/`$0BCD` loads the live counter `$0400` from it).
      //
      // IT USED TO BE CONVERTED FROM VIDEO FRAMES AT 60.0988 Hz (commit 1b64cb0, and docs/24 13.10.1),
      // AND THAT WAS WRONG BY THE SONG'S TEMPO. A high-rate MCP poll (3000 samples/s) of the delay work
      // counter itself, on two songs an octave of tempo apart, gives counts/s = 0.8 x BPM exactly - the
      // sequence tick rate, NOT the frame rate:
      //
      //   song                   BPM    ticks/s   $0400 measured      frames/s
      //   04 Theme of Love      76.0     60.8     60.6 counts/s        60.1
      //   07 The Final Battle  175.8    140.6    138-140 counts/s      60.1
      //
      // The rates scale with the song (ratio 2.31 against a BPM ratio of 2.31) where a frame counter
      // would hold 60.1 for both. Theme of Love is why the frames reading survived a round: its tick
      // rate happens to be 60.8/s, 1% off the frame rate, so ONE song could not separate them. In the
      // fast song the two are 2.3x apart, and `$0400` follows the ticks. The frames conversion made the
      // delay 2.3x too LONG at 175.8 BPM - the user's "the vibrato delay is playing later than normal".
      // This also removes a second defect the frames form carried: it read `currentBpm_`, a decoder-wide
      // mutable that is only set as tracks are walked, so a 0xB4 on a track walked before the tempo
      // command (song 49) used the 100.0 default. A tick count needs no BPM.
      //
      // The sibling handlers are the same shape - `$0E8E INC A` -> `$03A1` (tremolo), `$0EE9 INC A` ->
      // `$0361` (pan), `$0E5F INC A` -> `$0421` (slide) - and all four work counters are decremented in
      // one block, so the tremolo's delay takes the same `+ 1` below.
      const int delayTicks = std::clamp(static_cast<int>(args[0]) + 1, 0, 255);
      if (delayTicks != static_cast<int>(args[0]) + 1) {
        tally(clamped_, 0xD8,
              "the FF4 vibrato delay is one byte (operand1 + 1) and FF7's 0xB4 operand is one byte");
      }

      // BOTH MODES carry the song's own vibrato through the measured laws (shape 2 + the loop-aware
      // code). The 2026-10-18 arrange experiment (FF7's fixed 96/1/6 + depth 10) was reverted the
      // same day: FF7's rate-1 sine is 6.25 Hz where FF4's own vibrato is 4.29 Hz, and a fixed
      // 96-tick delay assumes FF7's tick domain - the same two mistakes the FF6 audit measured
      // (tests/ff6_lfo_audit.cpp). The arrangement changes the TIMBRE, not the song's expression.
      {
        const std::uint8_t code = ff7VibratoCodeForFf4Rate(args[1], /*preferMusical=*/false);
        const std::array<std::uint8_t, 3> raw{static_cast<std::uint8_t>(delayTicks), code, kFf7VibratoShapeUnipolar};
        pushFf7(walk, 0xB4, Category::Control, "Vibrato", tick, raw);
        push1(0xB5, Category::Control, "VibratoDepth", args[2]);
        tally(folded_, 0xD8,
              "FF4's unipolar vibrato becomes FF7 shape 2 on the loop-aware rate code (docs/82); the "
              "delay is operand1 + 1 ticks");
      }
      if (args[1] != 0) {
        tally(clamped_, 0xD8,
              "the FF4 rate is 107/(operand2>>1) Hz and FF7's 0xB4 rate is an integer 6.25/code, so the "
              "rate lands on the nearest code by ratio and the residual is a documented loss (docs/32)");
      }
      break;
    }
    case 0xD9: {
      const std::array<std::uint8_t, 2> raw{args[1], 0};
      pushFf7(walk, 0xBC, Category::Control, "PanLfo", tick, raw);
      push1(0xBD, Category::Control, "PanLfoDepth", args[2]);
      tally(operandDropped_, 0xD9, "the pan-LFO delay has no FF7 equivalent");
      break;
    }
    case 0xDB:
      // THE INSTRUMENT IS REMEMBERED BEFORE THE PROGRAM IS RESOLVED, because the per-instrument transpose
      // is keyed by the FF4 SAMPLE ID and every note after this one belongs to this instrument.
      walk.sampleId = mapper_.sampleIdFor(args[0]);
      push1(0xA1, Category::Control, "ProgramChange",
            static_cast<std::uint8_t>(mapper_.programFor(args[0])));
      break;
    case 0xD3:
      // NOP1: three operand bytes and no effect. Reported rather than ignored, so the census in
      // diagnostics accounts for every byte the driver consumed.
      tally(dropped_, 0xD3, "NOP1 has no FF7 equivalent; its three operand bytes are consumed");
      break;
    case 0xDC: {
      // THE PROGRAM IS A SEQUENCE OF VOLUME LEVELS, SO IT BECOMES A CHAIN OF EXPRESSION FADES.
      //
      // One 0xA9 per monotonic run: FF7's ExpressionFade ramps a track's expression from where it is to a
      // target over a length in ticks, and that is what each run of the program does. A program's step is
      // one driver tick (docs/27 section 3), which is the unit the note lengths are already in, so a run's
      // step count is its fade length directly. The levels are FF4's 0..255 volume scale; 0xF2's handler
      // already converts that with `>> 1`, and this uses the same scale so the two agree.
      const std::span<const std::uint8_t> program =
          ff4EnvelopeProgram(rom_, std::span<const std::uint8_t>(aram_, kAramSize), args[0]);
      if (program.empty()) {
        tally(dropped_, 0xDC,
              "VolumeEnvelope names a level program that neither the SPC snapshot nor the ROM copy "
              "carries at the documented addresses (docs/27 section 3); operand " +
                  std::to_string(static_cast<int>(args[0])));
        break;
      }
      // LATCHED FOR THE PER-NOTE DECAY (`Sequence::driverExpressionDecays`); the block below keeps its
      // existing one-shot emission, unchanged.
      walk.envelopeProgram.assign(program.begin(), program.end());
      walk.hasEnvelopeProgram = true;
      const auto levelToExpression = [](std::uint8_t level) {
        return static_cast<std::uint8_t>((level >> 1) & 0x7F);
      };
      // The program's FIRST byte is where the volume jumps to, so it is an instant set rather than a fade
      // from wherever the previous note left the track. Both Volume and Expression are initialized so that
      // fade-ins starting at a non-zero volume (e.g. strings) ramp smoothly from that starting value.
      // ---- THE PROGRAM'S LEVEL MULTIPLIES THE TRACK'S LEVEL; IT DOES NOT REPLACE IT ------------------
      //
      // The driver's stepper multiplies the program's level into the voice's volume (`$134E`). Writing it
      // as the track's Volume AND Expression overwrote the song's own scaling - the user's "the sequenced
      // harp echoes are still too loud": The Prelude's three harp tracks carry `v*v.75`, `v*v.50` and
      // `v*v.25`, and all three came out at full level (measured RMS 1027 : 1025 : 1262 where the score
      // asks 100 : 50 : 25). So Volume stays at the track's level (127 when the song set none) and only
      // Expression carries the program's own start level multiplied into it.
      // THE SOUND-EFFECT PATH KEEPS THE DIMENSIONS APART: `$F2` owns the channel volume (`0xA3`, see its
      // handler) and this program owns the expression, so the program's own levels are the expression with
      // no channel-volume scaling folded in - the Player multiplies the two, as the chip does. The song
      // path keeps its calibrated fold (see the comment above).
      const int trackLevel = options_.voiceSustainHolds
                                 ? 127
                                 : (walk.ff7 != nullptr && walk.ff7->volume >= 0 ? walk.ff7->volume : 127);
      const std::uint8_t startLevel = levelToExpression(program.front());
      const std::uint8_t effective = static_cast<std::uint8_t>(
          (trackLevel * static_cast<int>(startLevel) + 63) / 127);
      // The song path folds the program level into Expression and pins Volume to 127; a sound effect keeps
      // Volume for the $F2 channel volume (its handler), so writing 127 here would overwrite a running
      // volume fade - measured on effect 98, whose channel volume fades 0 -> 127 over its first 1.8 s.
      if (!options_.voiceSustainHolds) push1(0xA3, Category::Control, "Volume", 127);
      walk.envelopeBase = trackLevel;
      if (walk.ff7 != nullptr && !options_.voiceSustainHolds) walk.ff7->volume = startLevel;
      tally(folded_, 0xDC,
            "the first level of the envelope program is written as an instant Volume and Expression, "
            "and the rest as ExpressionFades (the program itself is not a PSX envelope register)");
      // A SOUND EFFECT RE-ARMS THE PROGRAM AT EVERY KEY-ON (see
      // `SnesConvertOptions::rearmVolumeEnvelopePerNote`): `emitVolumeEnvelopeRearm` writes the chain at
      // each note instead, so the one-shot copy at the command's own tick is suppressed here.
      if (!options_.rearmVolumeEnvelopePerNote) {
        push1(0xA8, Category::Control, "Expression", effective);
        std::size_t at = 1;
        std::int64_t currentTick = walk.tick7;
        while (at < program.size()) {
        // The run's direction: a descending run is a fade-out, an ascending one a fade-in. A flat run is
        // skipped entirely - asking for the level the track is already at is a no-op the driver performs
        // and FF7 does not need.
        const bool rising = program[at] > program[at - 1];
        const bool falling = program[at] < program[at - 1];
        std::size_t end = at;
        while (end < program.size() &&
               ((rising && program[end] >= program[end - 1]) ||
                (falling && program[end] <= program[end - 1]) ||
                (!rising && !falling && program[end] == program[end - 1]))) {
          ++end;
        }
        const std::size_t steps = end - at + (rising || falling ? 1u : 0u);
        if (rising || falling) {
          const std::size_t length = std::min<std::size_t>(steps, 255u);
          if (steps != length) {
            tally(clamped_, 0xDC, "an envelope program's run is longer than 0xA9's one-byte length");
          }
          // THE CHAIN IS SCALED WITH THE SEED. A slow-attack instrument IS a rising chain: leaving its
          // targets on the program's own 0..127 scale while the seed starts at the track's level made the
          // attack ramp climb ABOVE that level - the user's "it's breaking gain-controlled slow attack
          // instruments". The exporter's preset match is scale-invariant now, so both sides agree.
          const std::uint8_t targetExpr = static_cast<std::uint8_t>(
              (walk.envelopeBase > 0 ? (walk.envelopeBase * static_cast<int>(levelToExpression(program[end - 1])) + 63) / 127
                                     : static_cast<int>(levelToExpression(program[end - 1]))));
          const std::array<std::uint8_t, 2> raw{static_cast<std::uint8_t>(length), targetExpr};
          pushFf7(walk, 0xA9, Category::Control, "ExpressionFade", currentTick, raw);
          currentTick += length;
          if (walk.ff7 != nullptr) walk.ff7->volume = targetExpr;
        }
        at = end;
        }
      }
      // NO FADE TO SILENCE AT THE END, AND THAT IS DELIBERATE. On the hardware the program's terminating
      // 0x00 clears ADSR1, which switches THAT VOICE into GAIN mode and decays it to silence - a per-voice
      // end of note. FF7 has no per-voice volume automation: an ExpressionFade to 0 sets the TRACK's
      // expression and it STAYS there. A first cut emitted that tail and muted whole tracks - 62 of the 70
      // songs carry 0xDC, so the first program on a track silenced everything after it. The note's own end
      // (its release) is what ends the sound here.
      break;
    }
    case 0xDE:
      tally(dropped_, 0xDE,
            "DurationRate scales the note length by a percentage, which FF7's note encoding has no "
            "way to express");
      break;
    case 0xE3:
    case 0xE4:
    case 0xE5:
      tally(dropped_, opcode, "a no-op with no FF7 equivalent");
      break;
    case 0xE6:
      // THE OTHER HALF OF THE REPORTED BUG. `$0E8A` clears `$0461`, which is the slide's arm byte, so
      // the notes after this point glide no more - the pitch they start on is their own. FF7 has no
      // "stop the slide" command because `0xA4` is one-shot per note, so the state is simply dropped
      // here and the per-note emission stops with it.
      walk.slideArmed = false;
      tally(folded_, 0xE6,
            "PitchSlideOff ends the armed slide (the driver's $0E8A clears $0461), so the notes after it "
            "carry no 0xA4 and return to their own pitch");
      break;
    case 0xDD: {
      const std::uint8_t gainRate = static_cast<std::uint8_t>(args[0] & 0x1Fu);
      walk.gainRate = gainRate;
      if (options_.voiceSustainHolds) {
        // SEE `SnesConvertOptions::voiceSustainHolds`: a sound-effect voice keeps the driver's flat key-on
        // ADSR (sustain rate 0 = hold) and only the quick-cut release here. The post-program GAIN decay is
        // already model data (`recordNoteEnvelope`), and the note envelope (0xDC) shapes the level.
        push1(0xB2, Category::Control, "AdsrReleaseRate", kPsxQuickCutReleaseRate);
        tally(folded_, 0xDD,
              "a sound effect's key-on ADSR is flat (sustain rate 0), so $DD's GAIN rate is only the "
              "post-program decay; the sustain holds and the decay is carried as model data");
        break;
      }
      // In FF4, the GAIN envelope is the musical envelope that shapes the note while held. Sony's
      // architecture maps long musical decay to the Sustain Rate (SR) with 7-bit resolution and exponential
      // decreasing mode, while bypassing the short 4-bit Decay segment (SL = 15). The shape and every operand
      // below come from the conversion matrix (`snes_conversion_table.h`) rather than from this handler, so an
      // adjustment to the fit moves the import, the export and the PS1 -> FF4 bake together.
      const std::array<std::uint8_t, 2> envelope{kPsxGainSustainBypassDecayField,
                                                 kPsxSustainLevelFull};
      pushFf7(walk, 0xB0, Category::Control, "DecayRateAndSustainLevel", walk.tick7, envelope);
      if (gainRate == 0) {
        // Gain rate 0 holds at full volume forever while active: the S-DSP's GAIN hold, carried by the PSX
        // sustain segment's own hold mode and the "never ticks" rate.
        push1(0xBB, Category::Control, "SustainMode", kPsxSustainModeHold);
        push1(0xB1, Category::Control, "AdsrSustainRate",
              static_cast<std::uint8_t>(kPsxSustainRateHold));
      } else {
        // Gain rate > 0 decays exponentially towards silence during sustain.
        const std::uint8_t sr = psxSustainRateForGainRate(gainRate);
        push1(0xBB, Category::Control, "SustainMode", psxSustainModeForGainRate(gainRate));
        push1(0xB1, Category::Control, "AdsrSustainRate", sr);
      }
      // Release in ADSR must NEVER ring out: note-offs must quick-cut (field 4 = 4.7 ms)
      // so short notes in staccato tracks (like The Porno Magazine) cut off cleanly.
      push1(0xB2, Category::Control, "AdsrReleaseRate", kPsxQuickCutReleaseRate);
      tally(folded_, 0xDD,
            "GAIN rate shapes the note sustain decay via SPU Sustain Rate; release is a quick-cut upon note-off");
      break;
    }
    case 0xDF: {
      // THE S-DSP NOISE CLOCK, AND THE DEFECT THIS FIXES (docs/128). The driver's handler at ARAM $0F4D
      // opens with `28 1F  AND A,#$1F` and merges the result into FLG's low five bits while preserving
      // $E0, so the operand is a 5-bit NCK. This case used to write `args[0] & 0x3F` with NO bit-7 flag,
      // and the Player reads an unflagged operand as a PSX SPUCNT clock - measured: an FF4 effect asking
      // for 500 Hz (NCK $0E) played about 43 Hz, 11.6x too slow (the user's report). CT/FF6 (V4) already
      // carried the flag; this makes V1 carry the same encoding, so the generator runs at the APU's own
      // exact rate (32000 / kSnesNoiseSamplesPerStep[nck]).
      const std::uint8_t nck = static_cast<std::uint8_t>(args[0] & 0x1F);
      push1(0xAC, Category::Control, "NoiseClock", chip::modelNoiseClockOperandForSnesNck(nck));
      ++noiseClockEvents_;
      break;
    }
    case 0xE7:
      push0(0xBA, Category::Control, "TremoloOff");
      break;
    case 0xE8:
      push0(0xB6, Category::Control, "VibratoOff");
      break;
    case 0xE9:
      push0(0xBE, Category::Control, "PanLfoOff");
      break;
    case 0xEA:
      // PER CHANNEL, NOT PER SONG, and the old code here was the defect the user reported. docs/31
      // section 3.4: `$17ED`+48 (`$0E2B`) SETS this track's bit in the driver's EON shadow for the voice
      // `track` owns; the per-frame mixer writes the whole mask to the DSP. FF7's `0xC2`/`0xC3` ARE
      // per-track too - measured on the real driver, not assumed: a stock FF7 song carries one `0xC2`
      // per track and the driver's EON mask grows one bit per cue. So the command is emitted HERE, into
      // the track being walked, at this tick.
      //
      // WHY NOT COLLECT AND INSERT LATER. Two measured hazards that a later insertion had: `seq.tracks`
      // is built from `order`, which SKIPS channels with no track pointer, so a collected channel index
      // is not an output track index; and an insertion keyed on `tick <= e.tick` lands AFTER an event
      // that merely STARTS at that tick, so a tick-0 cue placed after a 192-tick rest was executed by
      // the driver at 1.51 s. Emitting from the walk makes both impossible.
      push0(0xC2, Category::Control, "ReverbOn");
      noteReverbTransition(static_cast<std::int32_t>(tick), trackIndex(walk), true);
      break;
    case 0xEB:
      push0(0xC3, Category::Control, "ReverbOff");
      noteReverbTransition(static_cast<std::int32_t>(tick), trackIndex(walk), false);
      break;
    case 0xEC:
      push0(0xC4, Category::Control, "NoiseOn");
      break;
    case 0xED:
      push0(0xC5, Category::Control, "NoiseOff");
      break;
    // ---- FF4 DOES NOT SUPPORT PITCH MODULATION IN THE MODEL (user decision, 2026-10-22) ----
    //
    // The driver DOES have `EE`/`EF` handlers: `$1033` ORs a bit into `$85`/`$86` and writes the S-DSP's
    // PMON register `$2D` through `$10E9`, and the cartridge's effect 51/62/92 streams execute `EE`. But the
    // user listened to the game versions of those effects and reported: "It seems FF4's not actually using
    // PMOD ... I don't hear PMOD in the game-versions of some of the sound effects we claimed earlier had
    // PMOD." The app's PSX-side PMOD needs a preceding modulator voice, which the S-DSP effect voices do not
    // have, so mapping `EE` to `0xC6` made the app audibly modulate where the cartridge does not. The
    // commands are therefore dropped for FF4 instead of being converted; the tallies say so per song.
    case 0xEE:
      tally(dropped_, 0xEE,
            "FF4's EE sets the S-DSP PMON bit, but no effect/modulation voice pair produces audible "
            "modulation on the hardware and the user rejected the app's PSX-side PMOD; dropped");
      break;
    case 0xEF:
      tally(dropped_, 0xEF,
            "FF4's EF clears the S-DSP PMON bit; it is dropped with EE so the model never introduces "
            "modulation the cartridge does not sound");
      break;
    case 0xF2: {
      const int fade = args[0] | (args[1] << 8);
      const int volume = (args[2] >> 1) & 0x7F;  // the reference decoder's own conversion
      if (options_.voiceSustainHolds) {
        // ============ THE SOUND-EFFECT PATH PUTS THE CHANNEL VOLUME ON THE VOLUME DIMENSION ============
        //
        // On the hardware the $F2 channel volume and the 0xDC note-envelope program are INDEPENDENT
        // MULTIPLIERS. The model has one Expression dimension for the note envelope (the per-note re-arm
        // chain needs it to be absolute), so a channel-volume fade written as `0xA9` overwrites that chain
        // at every note: measured on effect 98, whose fixture rises smoothly from silence over ~2 s, our
        // render jumped to 53% at its first note and sat there because the 0xDC re-arm reset the fade at
        // every note. Sending the channel volume as `0xA3 Volume` makes the Player multiply the two
        // dimensions exactly as the chip does. The fade is written as a run of instant Volume steps
        // because AKAO has no volume-fade opcode; that is playback-only model data - a sound effect's
        // model is never encoded (its exported .spc is written from the raw streams), so the encoder's
        // "future-tick events all encode at tick 0" limitation recorded below does not apply here.
        const int start = walk.ff7 != nullptr && walk.ff7->volume >= 0 ? walk.ff7->volume : 0;
        if (walk.ff7 != nullptr) walk.ff7->volume = volume;
        if (fade == 0) {
          const std::array<std::uint8_t, 1> raw{static_cast<std::uint8_t>(volume)};
          pushFf7(walk, 0xA3, Category::Control, "Volume", tick, raw);
        } else {
          const int steps = std::clamp(fade / 4, 2, 64);
          for (int step = 0; step <= steps; ++step) {
            const int value = start + (volume - start) * step / steps;
            const std::array<std::uint8_t, 1> raw{
                static_cast<std::uint8_t>(std::clamp(value, 0, 127))};
            const std::int64_t at = tick + static_cast<std::int64_t>(fade) * step / steps;
            pushFf7(walk, 0xA3, Category::Control, "Volume", at, raw);
          }
        }
        tally(folded_, 0xF2,
              "a sound effect's $F2 channel volume is carried on the Volume dimension, so it multiplies "
              "the 0xDC note envelope instead of overwriting it");
        break;
      }
      // ============ FF4'S PER-TRACK VOLUME LIVES ON THE EXPRESSION DIMENSION, AND THAT IS THE FIX ============
      //
      // MEASURED (docs/27 section 7). The user: "it seems like the volume fades are going the wrong
      // direction", and they were. FF4's 0xF2 ramps the DRIVER's per-track volume, which after reset is ZERO
      // - the hardware capture of Main Theme's intro shows every voice climbing out of silence (voice 1:
      // 3, 7, 13, 18, 21 over four seconds; voice 2: 0, 5, 9, 14, 16) - while the old conversion wrote the
      // fade as an FF7 `0xA9 ExpressionFade`, and the player's expression starts at its MAXIMUM. The same
      // target was therefore approached from the wrong end: our own PSX trace fell where the SFC rose (voice
      // 1: 9631 -> 4958; voice 2: 4695 -> 3691). Same target, opposite direction.
      //
      // Two things make this the right home for the value. (1) `0xA9` is the only ramp opcode there is, so
      // the quantity a fade can move is the expression - and that is exactly how the real FF7 songs do a
      // fade-in (docs/11 section 17: `A8 Expression 0` then `A9` targets climbing). (2) A staircase of
      // `0xA3 Volume` steps was tried FIRST and cannot work in this converter: `pushFf7` leaves `deltaTime`
      // at 0 and the encoder writes deltas, so a burst of future-tick events appended at the current tick
      // all encode as tick 0 (measured: 64 steps, every one at tick 0, while `AKSEQ_FF4_FADE_TRACE=1` showed
      // the ticks computed correctly as 6, 12, ... 384). Ramping the expression needs ONE event.
      //
      // The starting point has to be established explicitly: the driver's volume is 0 at reset, the player's
      // expression is 127, so a track whose first 0xF2 is a fade would otherwise ramp down from full scale.
      if (walk.ff7 != nullptr && walk.ff7->volume < 0) {
        push1(0xA8, Category::Control, "Expression", 0);
        walk.ff7->volume = 0;
      }
      if (fade == 0) {
        if (walk.ff7 != nullptr) walk.ff7->volume = volume;
        push1(0xA8, Category::Control, "Expression", static_cast<std::uint8_t>(volume));
      } else if (options_.convertSwellsToExpressionFade) {
        const int limit = std::clamp(fade, 1, 255);
        if (limit != fade) {
          tally(clamped_, 0xF2, "the FF4 fade length is 16-bit and 0xA9's length is one byte");
        }
        const std::array<std::uint8_t, 2> raw{static_cast<std::uint8_t>(limit),
                                              static_cast<std::uint8_t>(volume)};
        // The ramp starts where the expression state is, which every 0xF2 above keeps equal to the driver's
        // volume - so this is a ramp from the source's own current volume to the source's target.
        pushFf7(walk, 0xA9, Category::Control, "ExpressionFade", tick, raw);
        if (walk.ff7 != nullptr) walk.ff7->volume = volume;
      } else {
        tally(dropped_, 0xF2,
              "a volume fade was dropped because convertSwellsToExpressionFade is off");
      }
      break;
    }
    case 0xF3: {
      const int fade = args[0] | (args[1] << 8);
      // FF4's pan byte spans 0..255 with 128 centred, scaled onto FF7's 0..127.
      const int pan = (static_cast<int>(args[2]) * 127 + 127) / 255;
      if (fade == 0) {
        push1(0xAA, Category::Control, "Pan", static_cast<std::uint8_t>(pan));
      } else {
        const int limit = std::clamp(fade, 1, 255);
        if (limit != fade) {
          tally(clamped_, 0xF3, "the FF4 fade length is 16-bit and 0xAB's length is one byte");
        }
        const std::array<std::uint8_t, 2> raw{static_cast<std::uint8_t>(limit),
                                             static_cast<std::uint8_t>(pan)};
        pushFf7(walk, 0xAB, Category::Control, "PanFade", tick, raw);
      }
      break;
    }
    default:
      break;
  }
}

void SongDecoder::walkTrack(int trackIndex, std::uint16_t start, Ff4Track& track,
                            Ff7TrackBuild* build) {
  TrackWalk walk;
  walk.track = &track;
  walk.ff7 = build;
  if (build != nullptr) {
    build->events.clear();
    build->octave = 0;
    build->sawOctaveEvent = false;
    build->emittedTempo = false;
    build->loopForever = false;
    build->loopInsertIndex = 0;
    build->loopTick = 0;
    build->loopEndTick = 0;
    build->endTick = 0;
    build->notesBeforeOctave = 0;
  }

  std::fill(executed_.begin(), executed_.end(), static_cast<std::uint8_t>(0));
  std::fill(executedTick4_.begin(), executedTick4_.end(), 0);
  std::fill(executedTick7_.begin(), executedTick7_.end(), 0);
  std::fill(executedIndex_.begin(), executedIndex_.end(), 0);

  // THE STARTING OCTAVE: 6 for every song path (oracle-verified there), the SFX channel's captured cell
  // for a sound-effect import (see `SnesConvertOptions::initialOctave`).
  walk.octave = options_.initialOctave;

  // THE VOICE'S GAIN BYTE AS THE SNAPSHOT HOLDS IT (`$02E1+X`, stride 2; `$0C6A` writes the DSP register
  // from it at every key-on). Fight 2 sets `$DD 00` on every track - rate 0 is a HOLD - and its snapshot
  // bytes are A3 A3 A0 A0 AD A0 A0 AD, so starting from the boot rate 17 would decay notes the cartridge
  // holds. The snapshot is the truth here.
  if (build != nullptr &&
      kFf4VoiceGainAram + 2 * static_cast<std::size_t>(trackIndex) < static_cast<std::size_t>(kAramSize)) {
    walk.gainRate = static_cast<int>(aram_[kFf4VoiceGainAram + 2 * static_cast<std::size_t>(trackIndex)] & 0x1Fu);
  }

  std::uint16_t cur = start;
  // A SOUND EFFECT'S DECAY IS FINALISED WHEN THE NOTE'S FULL SPAN IS KNOWN. The 0xDC decay's span is the
  // note's whole sounding time, but the ties that extend a note (and the slide's 0xA4) are decoded AFTER
  // it, so the song path records the decay with the note's own length at the note, while a sound effect
  // defers it until the next note/end and passes the full span; see `recordNoteEnvelope`.
  struct PendingDecay {
    bool valid = false;
    std::int32_t tick = 0;
    std::vector<std::uint8_t> program;
    int gainRate = 0;
    int envelopeBase = 0;
  } pendingDecay;
  const auto finalizePendingDecay = [&](std::int64_t endTick) {
    if (!pendingDecay.valid) return;
    TrackWalk earlier = walk;
    earlier.hasEnvelopeProgram = !pendingDecay.program.empty();
    earlier.envelopeProgram = pendingDecay.program;
    earlier.gainRate = pendingDecay.gainRate;
    earlier.envelopeBase = pendingDecay.envelopeBase;
    const std::int32_t spanTicks = static_cast<std::int32_t>(endTick) - pendingDecay.tick;
    recordNoteEnvelope(earlier, pendingDecay.tick, std::max<std::int32_t>(spanTicks, 1));
    pendingDecay.valid = false;
  };
  for (int step = 0; step < kMaxWalkSteps; ++step) {
    if (track.events.size() >= kMaxEventsPerTrack) {
      track.budgetExhausted = true;
      if (diagnostics_ != nullptr) {
        diagnostics_->push_back("FF4 track " + std::to_string(trackIndex + 1) + ": stopped after " +
                                std::to_string(kMaxEventsPerTrack) +
                                " events without terminating; the rest of the track is not decoded "
                                "and the conversion is truncated there");
      }
      break;
    }

    const std::uint16_t address = cur;
    if (!executed_[address]) {
      executed_[address] = 1;
      executedTick4_[address] = static_cast<std::int32_t>(walk.tick4);
      executedTick7_[address] = static_cast<std::int32_t>(walk.tick7);
      executedIndex_[address] =
          build == nullptr ? 0 : static_cast<std::int32_t>(build->events.size());
    }

    const std::uint8_t opcode = aram_[address];
    cur = static_cast<std::uint16_t>((address + 1) & 0xFFFF);
    if (commandCounts_ != nullptr) ++(*commandCounts_)[static_cast<int>(opcode)];

    Ff4Event event;
    event.address = address;
    event.tick = static_cast<std::int32_t>(walk.tick4);
    event.opcode = opcode;
    event.mnemonic = commandName(opcode);
    bool stop = false;

    if (opcode <= kFf4NoteMaxOpcode) {
      // docs/24 section 3: noteIndex = opcode / 15, durIndex = opcode % 15.
      const int durationIndex = opcode % kFf4NoteIndexCount;
      const int noteIndex = opcode / kFf4NoteIndexCount;
      const int length =
          static_cast<int>(tables_.noteLengths[static_cast<std::size_t>(durationIndex)]);
      // V1 has no slur or legato command, so the reference's slur branch is unreachable and the
      // sounding length is `length - 2` with a floor of 1.
      const int sounding = length > 2 ? length - 2 : 1;
      event.operandBytes = 0;
      if (noteIndex < 12) {
        const int key = walk.octave * 12 + noteIndex + walk.transpose;
        // THE SOURCE'S OWN KEY is what the decode records, and what a preview of the FF4 sample still plays.
        track.notes.push_back(Ff4Note{static_cast<std::int32_t>(walk.tick4), key, sounding});
        if (build != nullptr) {
          const std::int64_t noteStartTick = walk.tick7;
          if (options_.voiceSustainHolds) finalizePendingDecay(noteStartTick);
          // THE TRANSPOSE IS APPLIED ONLY ON THE WAY OUT. The note the target is told to play is the one the
          // user asked for, while the source's own note - and therefore the source's pitch - is untouched.
          const int keyOut = key + transposedSemitones(walk);
          // THE SOUND-EFFECT FADE-IN: the driver re-arms this track's 0xDC program at every key-on, so the
          // chain is written BEFORE the note (the key-on then starts at the program's first level, which
          // is where the driver starts it too: `$0360` is zeroed and the first level read two main loops
          // later). Song conversion leaves the option off and is byte-for-byte unchanged.
          if (options_.rearmVolumeEnvelopePerNote && walk.hasEnvelopeProgram) {
            emitVolumeEnvelopeRearm(walk, walk.tick7);
          }
          if (walk.slideArmed) {
            // ---- A COVERED NOTE IS SPLIT SO ITS SLIDE CAN FOLLOW THE KEY-ON ---------------------------
            //
            // The slide is read by every consumer as a delta on the offset the KEY-ON left (zero), so it
            // has to be written AFTER the note's own bytes - a control event before them is cancelled by
            // the very key-on it belongs to. AKAO's clock only advances on note/tie/rest bytes, so the
            // note is written as `note(head)`, the `0xA4`, then ties for the rest. The head is the FF7
            // length nearest the driver's own `delay + 1` (see `ff4SlideHeadTicks`), which is how the
            // delay operand - dropped by every previous version as inexpressible - lands where FF4 puts
            // it: the ramp starts that many ticks into the note rather than at tick 0.
            const int head = ff4SlideHeadTicks(length, walk.slideDelay);
            walk.tick7 += emitNote(walk, keyOut, head, Category::Note);
            emitArmedPitchSlide(walk, static_cast<std::int32_t>(walk.tick7));
            walk.tick7 += emitLengthSpan(walk, length - head, Category::Tie);
          } else {
            walk.tick7 += emitNote(walk, keyOut, length, Category::Note);
          }
          // THE 0xDC PROGRAM THIS NOTE RE-ARMS, recorded as MODEL data at the note's own tick. The note's
          // sounding span (length - 2, docs/24 section 3) is the span the decay runs in. A SOUND EFFECT
          // defers this until its ties are known (see `PendingDecay`), because its decay must cover the
          // note's whole sounding span, not only the note byte's own length.
          if (options_.voiceSustainHolds) {
            pendingDecay.valid = true;
            pendingDecay.tick = static_cast<std::int32_t>(noteStartTick);
            pendingDecay.program = walk.envelopeProgram;
            pendingDecay.gainRate = walk.gainRate;
            pendingDecay.envelopeBase = walk.envelopeBase;
          } else {
            recordNoteEnvelope(walk, static_cast<std::int32_t>(walk.tick7) -
                                         static_cast<std::int32_t>(length),
                               length > 2 ? length - 2 : 1);
          }
        }
      } else if (noteIndex == kFf4TieIndex) {
        if (!track.notes.empty()) track.notes.back().duration += sounding;
        if (build != nullptr) {
          walk.tick7 += emitNote(walk, -1, length, Category::Tie);
        }
      } else {
        if (build != nullptr) {
          walk.tick7 += emitNote(walk, -1, length, Category::Rest);
        }
      }
      track.events.push_back(event);
      walk.tick4 += length;
      track.endTick = static_cast<std::int32_t>(walk.tick4);
      continue;
    }

    const std::uint8_t operands = commandOperandBytes(tables_, opcode);
    event.operandBytes = operands;
    std::array<std::uint8_t, 3> args{};
    for (std::uint8_t i = 0; i < operands; ++i) {
      args[i] = aram_[static_cast<std::uint16_t>((address + 1u + i) & 0xFFFF)];
      event.raw[i] = args[i];
    }
    const std::uint16_t next = static_cast<std::uint16_t>((address + 1u + operands) & 0xFFFF);

    switch (opcode) {
      case 0xDA:
        walk.octave = args[0];
        tally(folded_, 0xDA,
              "the octave register is folded into each note's class and Octave event, so the FF7 "
              "key is the FF4 key exactly rather than approximately");
        break;
      case 0xE1:
        ++walk.octave;
        tally(folded_, 0xE1, "folded into each note's class and Octave event");
        break;
      case 0xE2:
        --walk.octave;
        tally(folded_, 0xE2, "folded into each note's class and Octave event");
        break;
      case 0xE0: {
        // E0 count: the driver stores count + 1 when non-zero, so 0 stays 0 (docs/24 section 2.1).
        std::uint16_t count = args[0];
        if (count != 0) ++count;
        walk.loopStart[static_cast<std::size_t>(walk.level)] = next;
        walk.loopIncrement[static_cast<std::size_t>(walk.level)] = 0;
        walk.loopRemaining[static_cast<std::size_t>(walk.level)] = count;
        walk.level = (walk.level + 1) % kFf4LoopLevelMax;
        tally(folded_, 0xE0,
              "the loop body is unrolled by the walk and the counted loop is therefore inline in "
              "the FF7 stream rather than expressed as 0xC8/0xC9");
        break;
      }
      case 0xF0: {
        const int prev = walk.previousLoopLevel();
        const std::uint16_t remaining = walk.loopRemaining[static_cast<std::size_t>(prev)];
        if (remaining == 0) {
          // Infinite: the driver jumps back forever, so stop here and record the loop point
          // instead of spinning (docs/24 section 2.1). `stop` ends the WALK - a `break` here would
          // only leave the switch, and the walk would continue past the jump into whatever follows
          // the track, which is how an earlier revision produced 471,796-byte conversions.
          if (build != nullptr) {
            build->loopForever = true;
            build->loopInsertIndex = static_cast<std::size_t>(
                executedIndex_[walk.loopStart[static_cast<std::size_t>(prev)]]);
            build->loopTick = executedTick7_[walk.loopStart[static_cast<std::size_t>(prev)]];
            build->loopEndTick = static_cast<std::int32_t>(walk.tick7);
          }
          track.loopsForever = true;
          track.loopAddress = walk.loopStart[static_cast<std::size_t>(prev)];
          track.loopTick = executedTick4_[track.loopAddress];
          tally(folded_, 0xF0, "an infinite loop becomes FF7 0xC8 LoopStart / 0xC9 LoopUntil");
          stop = true;
          break;
        }
        if (remaining - 1 == 0) {
          walk.level = prev;
        } else {
          // DEVIATION, and the reason the walk is right where ff4spc.py is wrong: the driver
          // jumps back while the counter remains, so this loop repeats (see the file header).
          walk.loopRemaining[static_cast<std::size_t>(prev)] =
              static_cast<std::uint16_t>(remaining - 1);
          cur = walk.loopStart[static_cast<std::size_t>(prev)];
          track.events.push_back(event);
          tally(folded_, 0xF0, "a counted loop is unrolled by the walk");
          continue;
        }
        tally(folded_, 0xF0, "a counted loop is unrolled by the walk");
        break;
      }
      case 0xF5: {
        const int prev = walk.previousLoopLevel();
        ++walk.loopIncrement[static_cast<std::size_t>(prev)];
        if (args[0] == walk.loopIncrement[static_cast<std::size_t>(prev)]) {
          if (walk.loopRemaining[static_cast<std::size_t>(prev)] != 0) {
            --walk.loopRemaining[static_cast<std::size_t>(prev)];
            if (walk.loopRemaining[static_cast<std::size_t>(prev)] == 0) walk.level = prev;
          }
          const std::uint16_t destination = static_cast<std::uint16_t>(args[1] | (args[2] << 8));
          if (executed_[destination]) {
            if (build != nullptr) {
              build->loopForever = true;
              build->loopInsertIndex = static_cast<std::size_t>(executedIndex_[destination]);
              build->loopTick = executedTick7_[destination];
              build->loopEndTick = static_cast<std::int32_t>(walk.tick7);
            }
            track.loopsForever = true;
            track.loopAddress = destination;
            track.loopTick = executedTick4_[destination];
            tally(folded_, 0xF5, "the loop break closes the track's infinite loop");
            stop = true;
            break;
          }
          cur = destination;
          track.events.push_back(event);
          tally(folded_, 0xF5, "the branch destination is followed; no FF7 event is emitted");
          continue;
        }
        tally(folded_, 0xF5, "the branch is not taken on this pass; no FF7 event is emitted");
        break;
      }
      case 0xF4: {
        const std::uint16_t destination = static_cast<std::uint16_t>(args[0] | (args[1] << 8));
        if (executed_[destination]) {
          if (build != nullptr) {
            build->loopForever = true;
            build->loopInsertIndex = static_cast<std::size_t>(executedIndex_[destination]);
            build->loopTick = executedTick7_[destination];
            build->loopEndTick = static_cast<std::int32_t>(walk.tick7);
          }
          track.loopsForever = true;
          track.loopAddress = destination;
          track.loopTick = executedTick4_[destination];
          tally(folded_, 0xF4, "the jump closes the track's infinite loop");
          stop = true;
          break;
        }
        cur = destination;
        track.events.push_back(event);
        tally(folded_, 0xF4, "the destination is followed; no FF7 event is emitted");
        continue;
      }
      case 0xF1:
      case 0xF7:
      case 0xF8:
      case 0xF9:
      case 0xFA:
      case 0xFB:
      case 0xFC:
      case 0xFD:
      case 0xFE:
      case 0xFF:
        track.reachedEnd = true;
        stop = true;
        break;
      case 0xF6:
        tally(undetermined_, 0xF6,
              "a CPU-controlled jump: the reference falls through and so does this walk, which is "
              "recorded as undetermined rather than left silent");
        break;
      default:
        if (build != nullptr) convertCommand(walk, opcode, args);
        break;
    }

    track.events.push_back(event);
    if (stop) break;
    cur = next;
  }

  track.endTick = static_cast<std::int32_t>(walk.tick4);
  track.octaveAtEnd = walk.octave;
  track.transpose = walk.transpose;
  if (build != nullptr && options_.voiceSustainHolds) finalizePendingDecay(walk.tick7);

  if (build == nullptr) return;

  if (build->loopForever) {
    Event loopStart;
    loopStart.opcode = 0xC8;
    loopStart.category = Category::Loop;
    loopStart.mnemonic = "LoopStart";
    loopStart.tick = build->loopTick;
    const std::size_t at = std::min(build->loopInsertIndex, build->events.size());
    build->events.insert(build->events.begin() + static_cast<std::ptrdiff_t>(at), loopStart);

    Event loopUntil;
    loopUntil.opcode = 0xC9;
    loopUntil.operandBytes = 1;
    // ONE PASS, NOT 256. FF7's 0xC9 operand is the TOTAL number of times the body plays, and its
    // operand 0 means 256 - so the old value of 0 turned one pass of an FF4 song into 256 of them.
    // Measured on The Prelude: the expanded timeline came to 789,504 ticks and the transport read
    // 3h15m, so the sequencer drew the song a few hundred times over and playback would not end. FF4
    // loops by jumping back for ever (docs/24 section 2.1), which the FF7 byte cannot express; what
    // it CAN express is the loop POINT, which is the 0xC8 above, plus a single pass through the body.
    // One pass is the song as written; repeating it is the sequencer's job, driven by its Loop
    // toggle (`Player::hasLoop`/`loopStartTick`, which this 0xC8/0xC9 pair is what supplies).
    loopUntil.raw[0] = 1;
    loopUntil.operand = 1;
    loopUntil.category = Category::Loop;
    loopUntil.mnemonic = "LoopUntil";
    loopUntil.tick = build->loopEndTick;
    build->events.push_back(loopUntil);

    if (diagnostics_ != nullptr) {
      diagnostics_->push_back(
          "FF4 track " + std::to_string(trackIndex + 1) + ": loops forever from ARAM " +
          aramText(track.loopAddress) + " at FF4 tick " + std::to_string(track.loopTick) +
          "; converted to FF7 0xC8/0xC9 with ONE pass and the loop point recorded, because 0xC9's "
          "operand is a pass COUNT (0 means 256, not forever) and the sequencer's Loop toggle is "
          "what repeats it");
    }
  }

  Event end;
  end.opcode = 0xA0;
  end.category = Category::End;
  end.mnemonic = "End";
  end.tick = static_cast<std::int32_t>(walk.tick7);
  build->events.push_back(end);
  build->endTick = static_cast<std::int32_t>(walk.tick7);
}

// Lay the converted tracks out so that every byte of the event region is claimed by exactly one
// event and `akao::encode()` can reproduce the sequence from the model alone.
Result<bool> layOutSequence(Sequence& seq) {
  const std::size_t trackCount = seq.tracks.size();
  if (trackCount == 0 || trackCount > static_cast<std::size_t>(kMaxTracks)) {
    return fail<bool>(Code::CorruptHeader, "the converted song has " + std::to_string(trackCount) +
                                               " track(s), which the FF7 model cannot hold");
  }
  std::uint32_t cursor =
      kTrackPointerTable + static_cast<std::uint32_t>(trackCount) * kTrackPointerSize;
  for (Track& track : seq.tracks) {
    track.offset = cursor;
    for (Event& event : track.events) {
      event.offset = cursor;
      cursor += 1u + event.operandBytes;
    }
  }
  if (cursor > 0xFFFFu) {
    return fail<bool>(Code::EventLimit,
                      "the converted sequence needs " + std::to_string(cursor) +
                          " bytes, and the FF7 header's 16-bit size field cannot express more "
                          "than 65535");
  }
  seq.length = cursor;
  seq.size = static_cast<std::uint16_t>(cursor - 0x10u);

  // Loop points are BYTE offsets within the sequence, so they can only be filled once the layout
  // above has assigned the offsets.
  //
  // `loopPoint` IS THE BODY'S FIRST EVENT, NOT THE 0xC8 ITSELF, and every other reader in the tree
  // already says so: `akao::decodeTrack` stores `loopBegin[loopLayer] = cur` AFTER `cur` has been
  // advanced past the opcode (akao_seq.cpp), and the Player, the arrangement view and `diag_song`
  // all resolve it with `offset >= track.loopPoint` (player.cpp, arrangement_view.cpp). Pointing at
  // the 0xC8 instead is not a small difference: the Player's probe picks the 0xC8, looks that byte
  // offset up in the EXPANDED timeline, and a LoopStart is consumed by the expansion rather than
  // emitted into it - so the lookup fails, `hasLoop()` is false, and the transport shows a disabled
  // "no loop". That was measured on The Prelude before this fix.
  for (Track& track : seq.tracks) {
    track.reachedEnd = true;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.opcode == 0xC8) {
        track.loops = true;
        // The event after the LoopStart opens the body. A LoopStart with nothing after it cannot be
        // a loop at all, so it keeps its own offset and the empty body resolves to no loop.
        track.loopPoint = i + 1 < track.events.size() ? track.events[i + 1].offset : event.offset;
      } else if (event.opcode == 0xC9) {
        track.loops = true;
        track.loopEnd = event.offset;
      }
    }
  }
  return ok(true);
}

// =============================================================================
// FF4's 0xDC VOLUME-ENVELOPE PROGRAMS (docs/27)
// =============================================================================
//
// 0xDC <n> does not select an ADSR: it points the voice at a PROGRAM of volume LEVELS, which the driver's
// stepper walks one byte per tick and multiplies into the voice's volume (docs/27 sections 1-3, read out of
// the driver). Its ARAM home is the pointer table at $1D00 and the programs at $F900+, both put there by the
// driver's boot code - so a real SPC snapshot has them, and a ROM-built ARAM image does not.
//
// BOTH SOURCES ARE SUPPORTED, SNAPSHOT FIRST: an SPC is the running driver's own data, and the ROM copy is
// the fallback the ROM-only import path needs. The ROM blobs were located by matching the driver's own
// bytes, and cross-checked on four programs:
//
//   * pointer table  ROM 0x022214  (starts $F900 $F91B $F98C $F9B0 ...)
//   * programs       ROM = pointer + 0x12510
//                    ($F91B -> 0x021E2B, $FAF9 -> 0x022009, $FB24 -> 0x022034, $FB83 -> 0x022093)
//
// The offset is not a flat ARAM-to-ROM delta but the LoROM bank mapping, which is why it is +0x12510 and
// not -0xDAF0: the latter is 0x20000 short and lands inside the driver's CODE, where there are plenty of
// non-zero bytes to be mistaken for a program. Corroboration that the mapping is right: $F900 + 0x12510 is
// 0x021E10 and $FBFF + 0x12510 is 0x02210F, so the program blob ends 0x105 bytes below the pointer table
// at 0x022214 - the two blobs are adjacent, as the driver's own layout has them.
constexpr std::uint32_t kFf4EnvelopeTableRom = 0x022214u;
constexpr std::uint32_t kFf4EnvelopeProgramRomBase = 0x12510u;
constexpr std::uint16_t kFf4EnvelopeTableAram = 0x1D00u;
constexpr std::uint16_t kFf4EnvelopeProgramAramLow = 0xF900u;
constexpr std::uint16_t kFf4EnvelopeProgramAramHigh = 0xFC00u;  // one past the last pointer seen ($FBC2)
constexpr std::size_t kFf4EnvelopeMaxSteps = 96;                // the longest program is 45 bytes

// THE OPERAND IS A PRESET INDEX, NOT A BYTE OFFSET. The handler opens with `ASL A` (ARAM $0F1E: 1C)
// before `MOV Y,A` and the table read, so index N names the pointer at $1D00 + N*2. Songs use odd and even
// indices alike; reading the table at the index itself picks up a misaligned pointer and lands in the
// middle of some program, which is how a first cut of this produced fade targets the ROM does not contain.
constexpr std::uint16_t ff4EnvelopeTableOffset(std::uint8_t preset) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(preset) * 2u);
}

// The level program 0xDC selects, or an empty span when neither image carries it. `rom` may be empty (the
// SPC path has no ROM) and `aram` is always a full image.
std::span<const std::uint8_t> ff4EnvelopeProgram(std::span<const std::uint8_t> rom,
                                                 std::span<const std::uint8_t> aram, std::uint8_t preset) {
  const auto validPointer = [](std::uint16_t pointer) {
    return pointer >= kFf4EnvelopeProgramAramLow && pointer < kFf4EnvelopeProgramAramHigh;
  };
  const auto programAt = [](std::span<const std::uint8_t> image, std::size_t at) {
    std::size_t end = at;
    while (end < image.size() && end - at < kFf4EnvelopeMaxSteps && image[end] != 0x00) ++end;
    if (end >= image.size() || end == at) return std::span<const std::uint8_t>{};
    return image.subspan(at, end - at);
  };

  // 1. THE ROM FIRST: it is the static truth, and it is the only source that exists for a ROM-only import.
  //    A snapshot is the fallback, because its copy of this area is RAM - put there by the driver's boot
  //    code, and writable by the driver afterwards - so a snapshot can hold a partial or altered program.
  const std::size_t tableAt =
      static_cast<std::size_t>(kFf4EnvelopeTableRom) + ff4EnvelopeTableOffset(preset);
  if (tableAt + 1u < rom.size()) {
    const std::uint16_t pointer = readU16(rom, tableAt);
    if (validPointer(pointer)) {
      const std::size_t at = static_cast<std::size_t>(pointer) + kFf4EnvelopeProgramRomBase;
      if (at < rom.size()) {
        const std::span<const std::uint8_t> program = programAt(rom, at);
        if (!program.empty()) return program;
      }
    }
  }
  // 2. THE SNAPSHOT, for the SPC path (which has no ROM) and for an operand the ROM's copy lacks. The
  //    table's own first two entries are its identity - they are the two programs docs/27 quotes - so an
  //    image whose boot copy never ran is detected rather than read as a program.
  const bool aramHasTable = aram.size() > kFf4EnvelopeTableAram + 3u &&
                            readU16(aram, kFf4EnvelopeTableAram) == kFf4EnvelopeProgramAramLow &&
                            readU16(aram, kFf4EnvelopeTableAram + 2u) == 0xF91Bu;
  if (aramHasTable) {
    const std::uint16_t pointer =
        readU16(aram, static_cast<std::size_t>(kFf4EnvelopeTableAram) + ff4EnvelopeTableOffset(preset));
    if (validPointer(pointer) && pointer < aram.size()) return programAt(aram, pointer);
  }
  return {};
}

// The PSX release rate for an FF4 note-off: always quick-cut (field 4 = 4.7 ms, <= 8 ms KOFF).
// Release in ADSR must never ring out, otherwise short staccato notes (e.g. in The Porno Magazine)
// ring out across subsequent notes. The musical decay is governed by the GAIN envelope while held.
std::uint8_t psxReleaseRateForGainRate(std::uint8_t /*gainRate*/) noexcept {
  return 0x04;
}

// THE GAIN <-> PSX ADSR FITS LIVE IN ONE PLACE. `snes_conversion_table.h` owns the measured GAIN-rate ->
// PSX sustain-rate fit (`kPsxSustainRateForGainRate` / `psxSustainRateForGainRate`) AND the GAIN-rate ->
// PSX decay-field fit (`kPsxDecayFieldForGainRate` / `psxDecayFieldForFf4GainRate`), with the derivation,
// the measured field times and the limits of both recorded there. This file used to carry both tables; the
// FF4 encoder and the PS1 -> FF4 bake carried a third and a fourth copy of the sustain fit, and the copies
// were allowed to disagree. Do not add a fit here: adjust the matrix, and every driver moves at once (the
// user's 2026-10-19 requirement). The private names `psxSustainRateForGainRate` / `psxDecayRateForGainRate`
// that this file used are gone; the public facade `psxDecayFieldForGainRate` (below, beside the other
// documented tables) forwards to the matrix.

// =============================================================================
// THE VIBRATO SHAPE AND RATE, BOTH MEASURED (docs/24 sections 12-13, docs/32)
// =============================================================================

// FF7's 0xB4/0xB8/0xBC third operand is the SHAPE, and the player's tables make shape 0 bipolar and
// shape 2 unipolar positive (lfo_forms.h, read through the player's own indexing; the verification
// replayed LfoForm::value() to confirm it). FF4's vibrato is measured unipolar upward, so 2 is the shape
// for it - and because shape 2's peak equals shape 0's, this also halves the peak-to-peak to the measured
// hardware depth, which is why no depth scaling is applied anywhere. The constant itself is defined beside
// the forward declarations above, because the 0xD8 handler needs it before this point in the file.

// THE RATE, ONTO FF7'S INTEGER GRID. FF4's measured law is 107.0 +- 0.5 / (operand2 >> 1) Hz - the
// operand is a DIVISOR, halved by the driver, and `operand2 >> 1` is also the LFO's countdown reload, which
// is why the law looks the way it does. The player's law is 6.25/code (measured on the PSX side at
// 6.53 +- 0.02/code; 6.25 is the shipped constant). So the code wanted is 6.25*(operand2>>1)/107, which is
// NOT an integer for any rate in the corpus: r = 50 wants 1.46 and the shipped codes bracket it at -27%
// (code 2, 3.125 Hz) and +46% (code 1, 6.25 Hz). This picks the nearest BY RATIO, so it prefers the code
// whose frequency is closest in log terms - 2 here, the -27% side, because 3.125 is proportionally closer
// to 4.28 than 6.25 is. The residual is an irreducible loss of this pair (FF7's rate is one byte) and is
// reported by the caller, not hidden; docs/32's schema is where that loss is recorded per conversion.
// The constants themselves are declared at the top of this anonymous namespace (hoisted above the 0xD8
// handler, which uses them before this point in the file).
// The LFO's step clock: one TABLE ENTRY per `rate` effects ticks at 243.858 Hz (docs/82 section 1.1,
// measured), so a form's audible cycle is loopEntries x rate / 243.858 - the loop length is PART OF
// THE RATE LAW. Emitted shape 2 loops over 2 entries (kForm02, docs/82 section 1.2), so a code chosen
// by 6.25/f alone renders ~14x too fast; the code must be 243.858 / (f x loop).

[[nodiscard]] std::uint8_t ff7VibratoCodeForFf4Rate(std::uint8_t ff4Rate, bool preferMusical) noexcept {
  const int divisor = static_cast<int>(ff4Rate) >> 1;  // the driver's own halving
  if (divisor <= 0) return 1u;                         // rate 0 cannot divide; the slowest code is the answer
  const double targetHz = kFf4VibratoRateK / static_cast<double>(divisor);
  // In musical / mapped mode, oscillation below ~3.8 Hz drops into an unnatural dragging pitch wobble;
  // Code 1 (6.25 Hz) provides standard expressive vibrato for typical rates like r=50 (4.28 Hz).
  // In replaceSoundbank mode, preferMusical is false, so it faithfully picks the closest code by ratio.
  if (preferMusical && targetHz >= 3.8) return 1u;
  // THE SHAPE'S LOOP IS PART OF THE LAW: this path emits shape 2, whose loop is 2 entries
  // (kForm02 loop {0, +full}), so the audible rate is 243.858 / (code x 2), not 6.25 / code.
  constexpr int kShape2LoopEntries = 2;
  int best = 1;
  double bestError = 1e9;
  for (int code = 1; code <= 127; ++code) {
    const double hz = kFf7LfoStepHz / (static_cast<double>(code) * kShape2LoopEntries);
    const double error = std::fabs(std::log2(hz / targetHz));
    if (error < bestError) {
      bestError = error;
      best = code;
    }
  }
  return static_cast<std::uint8_t>(best);
}


Result<Ff4Song> decodeAram(std::span<const std::uint8_t> aram, const SnesConvertOptions& options,
                           std::span<const int> manifest, std::uint16_t sequenceId,
                           Sequence* sequenceOut, std::span<const std::uint8_t> rom = {}) {
  if (aram.size() != static_cast<std::size_t>(kAramSize)) {
    return fail<Ff4Song>(Code::TooSmall,
                         "the decoder needs a full 64 KiB ARAM image, not " +
                             std::to_string(aram.size()) + " bytes");
  }
  const LocatedTables located = locateDriverTables(aram);
  Ff4Song song;
  song.tables = located.tables;
  song.diagnostics = located.notes;

  song.trackPointers.assign(kFf4TrackCount, 0);
  std::size_t active = 0;
  for (std::size_t i = 0; i < kFf4TrackCount; ++i) {
    song.trackPointers[i] = readU16(
        aram, static_cast<std::size_t>(kFf4SongHeaderAddress) + i * sizeof(std::uint16_t));
    if (song.trackPointers[i] != 0) ++active;
  }
  if (active == 0) {
    return fail<Ff4Song>(Code::NoSequence,
                         "no track pointers at ARAM " + aramText(kFf4SongHeaderAddress) +
                             ": this is not an FF4 song header (docs/24 section 1.1)");
  }

  InstrumentMapper mapper(options, manifest, &song.diagnostics);
  SongDecoder decoder(aram.data(), rom, song.tables, options, mapper, &song.diagnostics,
                      &song.commandCounts, sequenceOut != nullptr);
  std::array<Ff7TrackBuild, kFf4TrackCount> builds{};
  std::vector<int> order;

  for (int i = 0; i < static_cast<int>(kFf4TrackCount); ++i) {
    const std::uint16_t start = song.trackPointers[static_cast<std::size_t>(i)];
    if (start == 0) continue;
    Ff4Track track;
    track.index = i;
    track.startAddress = start;
    Ff7TrackBuild* build = sequenceOut != nullptr ? &builds[static_cast<std::size_t>(i)] : nullptr;
    decoder.walkTrack(i, start, track, build);
    song.noteCount += track.notes.size();
    song.tracks.push_back(std::move(track));
    if (sequenceOut != nullptr) order.push_back(i);
  }
  decoder.reportTallies();
  // THE ECHO THE SONG COMMANDED TRAVELS WITH THE SONG, so `decodeSpcToFf7` can put it on the model's
  // S-DSP echo state instead of trusting a captured DSP block the driver rewrites at load.
  song.commandedEchoVolume = decoder.commandedEchoVolume();
  song.commandedEchoFeedback = decoder.commandedEchoFeedback();
  if (sequenceOut == nullptr) return ok(std::move(song));

  Sequence seq;
  seq.driverExpressionDecays = decoder.expressionDecays();
  seq.ppqn = kPpqn;
  seq.id = sequenceId;
  // WHICH PRESET. `options.reverbType` used to be written straight through, and the shell passed 7 -
  // which `reverbPresetForType` rejects (it returns null for 0 and for anything past the table), so an
  // imported FF4 song played with NO reverb while FF4 itself has echo on in 66 of 67 snapshots. When
  // `deriveReverbFromEcho` is set, the preset is chosen from the song's own echo delay instead.
  if (options.deriveReverbFromEcho) {
    const PsxReverbChoice echo = psxReverbFromEchoDelay(0, options.echoDelayMs);
    seq.reverbType = static_cast<std::uint16_t>(echo.reverbType);
    const double hallClosestMs = closestHallPathMs(options.echoDelayMs);
    const double nearestExtentMs = echo.nearestExtentErrorMs + options.echoDelayMs;
    char line[512];
    // WHAT THE CHOICE IS, AND WHAT THE RULE IT REPLACED WOULD HAVE SAID. Hall is the default for an FF4
    // conversion at the user's request; the nearest-extent answer is printed beside it so the two can be
    // compared without re-running the old code. The closest path inside Hall is the one number that says how
    // well the FF4 tap fits the preset it was put in.
    std::snprintf(line, sizeof(line),
                  "reverb header: type %u '%s' chosen for every FF4 conversion (the user's Hall default); its "
                  "longest path is %.1f ms and its closest path to the FF4 delay of %.1f ms is %.1f ms "
                  "(%.1f ms %s). The nearest-extent rule would have chosen type %u '%s' (extent %.1f ms, "
                  "%+.1f ms). The PSX reverb is a network, not one tap",
                  seq.reverbType, echo.presetName, echo.presetLongestPathMs, options.echoDelayMs, hallClosestMs,
                  std::fabs(hallClosestMs - options.echoDelayMs),
                  hallClosestMs < options.echoDelayMs ? "short" : "past", echo.nearestExtentType,
                  echo.nearestExtentName, nearestExtentMs, echo.nearestExtentErrorMs);
    song.diagnostics.push_back(line);
  } else {
    seq.reverbType = static_cast<std::uint16_t>(std::clamp(options.reverbType, 0, 65535));
  }
  // A converted sequence does not live inside an image: it is written to a file of its own, so the
  // two "where did this come from" fields are 0 rather than stale.
  seq.offset = 0;
  seq.vma = 0;
  if (order.size() >= 32) {
    return fail<Ff4Song>(Code::CorruptHeader, "too many tracks to encode in trackBits");
  }
  seq.trackBits = (1u << order.size()) - 1u;

  bool anyTempo = false;
  // THE ENDLESS LOOPS ARE COLLECTED SO THE SHARED WINDOW CAN BE COMPUTED ONCE, exactly as the NES import
  // does it (`nes_to_akao.cpp`'s shared loop window). FF4 loops every track by jumping back for ever
  // (docs/24 §2.1), and the tracks do NOT have to loop at the same length: measured on Main Theme, seven
  // tracks loop over the whole song (384..8832) while the percussion track's pattern is 48 ticks
  // (384..432). Each was written as ONE pass, so that track played once and then ended - the user's "the
  // pedal hihat plays the sequence but only plays it once when it loops throughout the entire song".
  // `0xC9`'s operand is the repeat count, so the fix is the same as the NES import's: give each endless
  // track the repeats that fit the window every track shares (the LCM of the cycle lengths, capped).
  struct PendingEndlessLoop {
    std::size_t track = 0;
    std::size_t event = 0;
    std::int32_t length = 0;  // FF7 ticks, loop start to the closing LoopUntil
  };
  std::vector<PendingEndlessLoop> endlessLoops;
  for (int i : order) {
    Track track;
    const Ff7TrackBuild& build = builds[static_cast<std::size_t>(i)];
    track.events = build.events;
    track.endTick = build.endTick;
    track.notesBeforeOctave = build.notesBeforeOctave;
    anyTempo = anyTempo || build.emittedTempo;
    if (build.loopForever && build.loopEndTick > build.loopTick) {
      // The closing `0xC9` this track's converter appended; the LAST one is the endless cycle's, since
      // any counted loop inside the body closes earlier.
      std::size_t closing = 0;
      bool found = false;
      for (std::size_t k = 0; k < track.events.size(); ++k) {
        if (track.events[k].opcode == 0xC9) {
          closing = k;
          found = true;
        }
      }
      if (found) {
        endlessLoops.push_back({seq.tracks.size(), closing, build.loopEndTick - build.loopTick});
      }
    }
    seq.tracks.push_back(std::move(track));
  }
  // THE SHARED WINDOW. The transport loops the whole song at ONE window (`player.cpp`: `min(loopPoint)`
  // to the end of the sequence), so a track whose cycle is a fraction of it must repeat inside that window
  // or it sounds once per pass and then sits silent. Same rule, same cap and same reason as the NES
  // import's `nes_to_akao.cpp`; if one of the two is changed, change the other.
  if (endlessLoops.size() >= 2) {
    constexpr std::int64_t kMaxWindowFactor = 16;
    std::int64_t window = 0;
    for (const PendingEndlessLoop& loop : endlessLoops) {
      window = std::max<std::int64_t>(window, std::max(loop.length, 0));
    }
    const std::int64_t cap = window * kMaxWindowFactor;
    bool capped = false;
    for (const PendingEndlessLoop& loop : endlessLoops) {
      if (loop.length <= 0) continue;
      const std::int64_t next = std::lcm<std::int64_t>(window, loop.length);
      if (next > cap || next <= 0) {
        capped = true;
        break;
      }
      window = next;
    }
    if (capped) {
      window = 0;
      for (const PendingEndlessLoop& loop : endlessLoops) {
        window = std::max<std::int64_t>(window, std::max(loop.length, 0));
      }
    }
    int filled = 0;
    for (const PendingEndlessLoop& loop : endlessLoops) {
      if (loop.track >= seq.tracks.size()) continue;
      std::vector<Event>& events = seq.tracks[loop.track].events;
      if (loop.event >= events.size()) continue;
      const std::int64_t plays =
          loop.length > 0 ? std::clamp<std::int64_t>(window / loop.length, 1, 255) : 1;
      events[loop.event].operand = static_cast<std::int32_t>(plays);
      events[loop.event].raw[0] = static_cast<std::uint8_t>(plays);
      if (plays > 1) ++filled;
    }
    if (filled > 0) {
      song.diagnostics.push_back(
          "the FF4 tracks loop independently, so each endless track carries the repeats that fill the "
          "song's shared window (" + std::to_string(window) +
          " FF7 ticks, the least common multiple of the cycle lengths): " + std::to_string(filled) +
          " track(s) repeat inside it, which is what the transport's single loop window needs");
    }
    if (capped) {
      song.diagnostics.push_back(
          "the endless FF4 cycles share no small common window, so every track keeps one pass and the "
          "transport loops the longest one");
    }
  }
  if (!anyTempo) {
    Event tempo;
    tempo.opcode = 0xE8;
    tempo.operandBytes = 2;
    tempo.raw[0] = static_cast<std::uint8_t>(kDefaultTempoPeriod & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((kDefaultTempoPeriod >> 8) & 0xFF);
    tempo.operand = kDefaultTempoPeriod;
    tempo.category = Category::Tempo;
    tempo.mnemonic = "Tempo";
    tempo.tick = 0;
    seq.tracks.front().events.insert(seq.tracks.front().events.begin(), tempo);
    song.diagnostics.push_back(
        "the song never sets a tempo; 120 BPM (period " + std::to_string(kDefaultTempoPeriod) +
        ") is used at tick 0 and is a documented default, not a value read from the driver");
  }

  // THE METER. FF4 V1 has no time-signature command: its songs are 4/4 and the driver never says
  // so. FF7 encodes the meter as 0xFD TimeSignature (ticksPerBeat, beatsPerMeasure) plus a 0xFE
  // Measure marker, and tools that identify a sequence as AKAO look for exactly that pair near the
  // tempo - without it a converted file renders but is not recognised as an AKAO driver. The value
  // pair (48, 4) and the measure 1 are what the FF7 Prelude itself carries.
  {
    bool alreadyHasMeter = false;
    for (const Track& track : seq.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == 0xFD) alreadyHasMeter = true;
      }
    }
    if (!alreadyHasMeter && !seq.tracks.empty()) {
      Track& first = seq.tracks.front();
      std::size_t insertAt = 0;
      std::int32_t meterTick = 0;
      for (std::size_t i = 0; i < first.events.size(); ++i) {
        if (first.events[i].opcode == 0xE8) {
          insertAt = i + 1;
          meterTick = first.events[i].tick;
          break;
        }
      }
      Event signature;
      signature.opcode = 0xFD;
      signature.operandBytes = 2;
      signature.raw[0] = static_cast<std::uint8_t>(kPpqn);
      signature.raw[1] = 4;
      signature.operand = kPpqn | (4 << 8);
      signature.category = Category::Meter;
      signature.mnemonic = "TimeSignature";
      signature.tick = meterTick;

      Event measure;
      measure.opcode = 0xFE;
      measure.operandBytes = 2;
      measure.raw[0] = 1;
      measure.raw[1] = 0;
      measure.operand = 1;
      measure.category = Category::Meter;
      measure.mnemonic = "Measure";
      measure.tick = meterTick;

      const std::array<Event, 2> meter{signature, measure};
      first.events.insert(first.events.begin() + static_cast<std::ptrdiff_t>(insertAt),
                          meter.begin(), meter.end());
      song.diagnostics.push_back(
          "FF7 meter: 0xFD TimeSignature (48 ticks per beat, 4 beats per measure) and 0xFE Measure 1 "
          "at tick " + std::to_string(meterTick) +
          "; FF4 V1 has no time-signature command, its songs are 4/4, and without this pair a tool "
          "cannot recognise the sequence as an AKAO driver");
    }
  }

  // ---- THE ECHO ENABLE, ON THE TRACK IT BELONGS TO -----------------------------------------------
  //
  // The cues themselves were emitted by the walk above (each `0xEA`/`0xEB` became a `0xC2`/`0xC3` in its
  // OWN track's stream). What is left here is the diagnostic, because "which channels were echoed" is
  // the fact FF4 carries and a reader needs to see it - the previous conversion collapsed it into one
  // song-level cue in the first track, which left the reverb fed by a single voice (measured on the real
  // driver: EON = {0, 1} against a stock FF7 song's 0x7FFF).
  {
    if (!decoder.reverbTransitions().empty()) {
      std::vector<int> enabling;
      std::vector<int> disabling;
      for (const auto& transition : decoder.reverbTransitions()) {
        std::vector<int>& into = transition.on ? enabling : disabling;
        if (std::find(into.begin(), into.end(), transition.track) == into.end()) {
          into.push_back(transition.track);
        }
      }
      std::sort(enabling.begin(), enabling.end());
      std::sort(disabling.begin(), disabling.end());
      std::string line = "FF4 echo is PER CHANNEL (docs/31 3.4): track(s)";
      for (const int t : enabling) line += " " + std::to_string(t);
      line += " enable it";
      if (!disabling.empty()) {
        line += " and track(s)";
        for (const int t : disabling) line += " " + std::to_string(t);
        line += " disable it";
      }
      // The driver's `0xC2` sets the ECHO SEND of the track's own voice, so the conversion carries one
      // per track: "the reverb is on" is then a fact about the voices, not about one cue somewhere.
      line += "; FF7's 0xC2/0xC3 are per track in the driver, so a cue was written into each of those "
              "tracks' own streams";
      song.diagnostics.push_back(line);
    }
  }

  const Result<bool> laid = layOutSequence(seq);
  if (!laid.ok()) {
    return fail<Ff4Song>(laid.error.code, laid.error.detail, laid.error.offset);
  }
  seq.diagnostics = song.diagnostics;
  seq.noteCount = song.noteCount;
  *sequenceOut = std::move(seq);
  return ok(std::move(song));
}

// Read the per-song sample manifest from a ROM: 16 little-endian u16, 32 bytes per song.
std::vector<int> readRomManifest(std::span<const std::uint8_t> rom, int songIndex) {
  std::vector<int> ids(kManifestEntries, 0);
  const std::uint32_t base = addPtrOffset(read24(rom, kSampleManifestPointer));
  if (base == 0) return ids;
  const std::size_t at = static_cast<std::size_t>(base) + static_cast<std::size_t>(songIndex) *
                                                             kManifestStride;
  for (std::size_t i = 0; i < kManifestEntries; ++i) {
    ids[i] = readU16(rom, at + i * sizeof(std::uint16_t));
  }
  return ids;
}

// Build the ARAM image a ROM song would have had in the SPC700's memory: the sequence window at
// $2000 and the driver at $0800, so both input paths run through exactly the same decoder.
Result<bool> buildAramImageFromRom(std::span<const std::uint8_t> rom, const SnesSongEntry& entry,
                                   std::array<std::uint8_t, kAramSize>& image,
                                   std::vector<std::string>& diagnostics) {
  const std::size_t limit = static_cast<std::size_t>(kAramSize - kFf4SongHeaderAddress);
  const std::size_t length = std::min(entry.length, limit);
  if (entry.romOffset + length > rom.size()) {
    return fail<bool>(Code::CorruptHeader,
                      "song " + std::to_string(entry.index) + " runs past the end of the ROM");
  }
  std::memcpy(image.data() + kFf4SongHeaderAddress, rom.data() + entry.romOffset, length);

  std::size_t at = 0;
  if (findPattern(rom, kDriverPattern, &at)) {
    const std::int64_t delta = static_cast<std::int64_t>(at) - kDriverPatternAram;
    for (std::uint32_t address = kDriverWindowBegin; address < kDriverWindowEnd; ++address) {
      const std::int64_t source = delta + address;
      if (source >= 0 && source < static_cast<std::int64_t>(rom.size())) {
        image[address] = rom[static_cast<std::size_t>(source)];
      }
    }
    diagnostics.push_back("FF4 driver code found in the ROM at 0x" + hex(static_cast<std::uint32_t>(at), 6) +
                          "; its ARAM window " + aramText(kDriverWindowBegin) + ".." +
                          aramText(kDriverWindowEnd - 1) + " is supplied from there by the ARAM "
                          "address of the VCmd fingerprint (ARAM " + aramText(kDriverPatternAram) +
                          ")");
  } else {
    diagnostics.push_back("FF4 driver code not found in the ROM; the driver's own tables cannot be "
                          "read and the documented tables of docs/24 section 1.2 are used");
  }
  return ok(true);
}

// DECOMPOSE ANY TICK COUNT INTO FF7 NOTE LENGTHS, EXACTLY, in as few pieces as possible.
//
// `splitFf4NoteLength` answers the same question for the fifteen FF4 lengths with at most TWO pieces; this
// one is what a SPLIT note needs (see `TrackWalk::slideArmed`), where the remainder is an arbitrary value
// like 136. Greedy is not enough for that: 90 takes 48+32+8+2, and 2 is not a length - the shortest path
// is 48+24+12+6. So this is a smallest-piece dynamic program over the table, and a value it cannot reach
// returns empty, which the caller must treat as "no exact split" rather than rounding.
[[nodiscard]] std::vector<int> ff7LengthParts(int ticks) {
  const auto table = deltaTimeTable();
  if (ticks <= 0 || table.empty()) return {};
  constexpr int kMax = 256;
  if (ticks >= kMax) return {};
  // `counts[t]` = fewest pieces summing to t, `pick[t]` = the last piece used.
  std::vector<int> counts(static_cast<std::size_t>(ticks) + 1, -1);
  std::vector<int> pick(static_cast<std::size_t>(ticks) + 1, -1);
  counts[0] = 0;
  for (int t = 1; t <= ticks; ++t) {
    for (std::size_t i = 0; i < table.size(); ++i) {
      const int value = static_cast<int>(table[i]);
      if (value > t || counts[static_cast<std::size_t>(t - value)] < 0) continue;
      const int candidate = counts[static_cast<std::size_t>(t - value)] + 1;
      // Fewest pieces wins; the first table entry to reach that count decides the shape, which is
      // deterministic because the table's own order is fixed.
      if (counts[static_cast<std::size_t>(t)] < 0 || candidate < counts[static_cast<std::size_t>(t)]) {
        counts[static_cast<std::size_t>(t)] = candidate;
        pick[static_cast<std::size_t>(t)] = static_cast<int>(i);
      }
    }
  }
  if (counts[static_cast<std::size_t>(ticks)] < 0) return {};
  std::vector<int> parts;
  for (int t = ticks; t > 0;) {
    const int index = pick[static_cast<std::size_t>(t)];
    parts.push_back(static_cast<int>(table[static_cast<std::size_t>(index)]));
    t -= static_cast<int>(table[static_cast<std::size_t>(index)]);
  }
  std::reverse(parts.begin(), parts.end());
  return parts;
}

// THE HEAD OF A NOTE THAT CARRIES AN ARMED SLIDE: one FF7 length, as close as the table allows to the FF4
// driver's own `delay + 1`, and short enough to leave a remainder FF7 can write exactly. The remainder is
// never 1, 2 or 5 (not writable at all) and 0 means the whole note is the head - a note shorter than the
// delay gets its bend after it, which is the closest the target format can express.
[[nodiscard]] int ff4SlideHeadTicks(int length, int delayTicks) {
  const auto table = deltaTimeTable();
  const auto splittable = [&](int remainder) {
    return remainder == 0 ||
           (remainder >= 3 && remainder != 5 && !ff7LengthParts(remainder).empty());
  };
  const int want = std::max(delayTicks, 1);
  int best = length;
  int bestError = -1;
  for (const std::uint16_t entry : table) {
    const int value = static_cast<int>(entry);
    if (value > length) continue;
    if (!splittable(length - value)) continue;
    const int error = std::abs(value - want);
    if (bestError < 0 || error < bestError || (error == bestError && value > best)) {
      best = value;
      bestError = error;
    }
  }
  return best;
}

}  // namespace

// THE RAW SONG MANIFEST, SLOT FOR SLOT. `cleanRom` first, because every other ROM reader here does - a
// copier-headered image would otherwise be read 512 bytes out and every id would come back as garbage.
std::vector<int> ff4RomSampleManifest(std::span<const std::uint8_t> romBytes, int songIndex) {
  if (songIndex < 0) return {};
  return readRomManifest(cleanRom(romBytes), songIndex);
}

// ---------------------------------------------------------------------------
// Public: documented tables and tempo helpers
// ---------------------------------------------------------------------------
std::span<const std::uint16_t> ff4DocumentedNoteLengths() noexcept { return kNoteLengthsDocumented; }

std::span<const std::uint8_t> ff4DocumentedCommandLengths() noexcept {
  return kCommandLengthsDocumented;
}

double ff4TempoToBpm(int tempoByte) noexcept {
  // docs/24 section 5: bpm = 60000000 / (48 * 125 * 0x24) * tempo / 256.
  if (tempoByte <= 0) return 0.0;
  return 60000000.0 / (static_cast<double>(kPpqn) * (125.0 * kFf4Timer0Freq)) *
         (static_cast<double>(tempoByte) / 256.0);
}

// The public face of the fitted table, so a check can assert the mapping rather than only its effect on one
// converted song. THE FIT ITSELF LIVES IN THE CONVERSION MATRIX (`snes_conversion_table.h`), which owns the
// table and its derivation; this is the codec's stable spelling of it. The matrix gives its own accessor a
// distinct name (`psxDecayFieldForFf4GainRate`) because the declaration below/above is akakao_snes_v1.h's and a
// second spelling of the same signature would be a redeclaration, not a convenience.
unsigned psxDecayFieldForGainRate(unsigned gainRate) noexcept {
  return psxDecayFieldForFf4GainRate(gainRate);
}

double ff7BpmForPeriod(std::uint16_t period) noexcept {
  return static_cast<double>(period) * kBpmPerPeriod;
}

std::uint16_t ff7PeriodForBpm(double bpm) noexcept {
  if (!(bpm > 0.0)) return 0;
  const double period = std::round(bpm / kBpmPerPeriod);
  if (period < 1.0) return 1;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(period);
}

int ff7LengthIndexNearest(double exactTicks) noexcept {
  const auto table = deltaTimeTable();
  int best = 0;
  double bestError = -1.0;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const double error = std::fabs(exactTicks - static_cast<double>(table[i]));
    // A tie takes the LONGER length. `deltaTimeTable()` is not sorted, so the tie is resolved by
    // comparing values rather than table positions, which is what makes the rule readable.
    if (bestError < 0.0 || error < bestError - 1e-9 ||
        (std::fabs(error - bestError) <= 1e-9 &&
         table[i] > table[static_cast<std::size_t>(best)])) {
      best = static_cast<int>(i);
      bestError = error;
    }
  }
  return best;
}

Ff7LengthSplit splitFf4NoteLength(int length) noexcept {
  const auto table = deltaTimeTable();
  Ff7LengthSplit split;
  if (length <= 0 || table.empty()) return split;

  // The largest FF7 length that fits, then the remainder as a second part when FF7 has it. Greedy is
  // exact for every length in the documented FF4 table (144 = 96+48, 72 = 48+24, 64 = 48+16,
  // 36 = 32+4, everything else is a single part), and the test asserts that for all fifteen.
  int largest = -1;
  int smallest = 0;
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (largest < 0 || table[i] > table[static_cast<std::size_t>(largest)]) largest = static_cast<int>(i);
    if (table[i] < table[static_cast<std::size_t>(smallest)]) smallest = static_cast<int>(i);
  }
  int first = -1;
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (table[i] <= length && (first < 0 || table[i] > table[static_cast<std::size_t>(first)])) {
      first = static_cast<int>(i);
    }
  }
  if (first < 0) {
    // Shorter than every FF7 length: nothing to split, and the caller's remainder absorbs it.
    split.parts = 1;
    split.ticks[0] = table[static_cast<std::size_t>(smallest)];
    split.index[0] = smallest;
    return split;
  }

  split.parts = 1;
  split.ticks[0] = table[static_cast<std::size_t>(first)];
  split.index[0] = first;
  const int remainder = length - split.ticks[0];
  if (remainder == 0) return split;
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (table[i] == remainder) {
      split.parts = 2;
      split.ticks[1] = remainder;
      split.index[1] = static_cast<int>(i);
      return split;
    }
  }
  // Not expressible exactly. Unreachable with the FF4 table of docs/24 section 1.2; the caller keeps
  // the difference in its running remainder and the test asserts the remainder never moves.
  (void)largest;
  return split;
}

// ---------------------------------------------------------------------------
// Public: .spc loading
// ---------------------------------------------------------------------------
Result<SpcFile> loadSpc(std::span<const std::uint8_t> spcBytes) {
  if (spcBytes.size() < kSpcMinSize) {
    return fail<SpcFile>(Code::TooSmall,
                         "a .spc needs at least " + std::to_string(kSpcMinSize) +
                             " bytes (64 KiB ARAM plus 128 DSP registers); this file has " +
                             std::to_string(spcBytes.size()));
  }
  static constexpr char kSignature[] = "SNES-SPC700 Sound File Data";
  if (std::memcmp(spcBytes.data(), kSignature, sizeof(kSignature) - 1) != 0) {
    return fail<SpcFile>(Code::BadSignature, "not an SPC snapshot: the signature is missing");
  }

  SpcFile spc;
  spc.valid = true;
  std::memcpy(spc.aram.data(), spcBytes.data() + kSpcAramOffset, kSpcAramSize);
  std::memcpy(spc.dsp.data(), spcBytes.data() + kSpcDspOffset, kSpcDspSize);
  spc.pc = readU16(spcBytes, 0x25);
  const char* title = reinterpret_cast<const char*>(spcBytes.data() + kSpcTitleOffset);
  std::size_t titleLength = 0;
  while (titleLength < kSpcTitleSize && title[titleLength] != '\0') ++titleLength;
  spc.title.assign(title, titleLength);
  return ok(std::move(spc));
}

// ---------------------------------------------------------------------------
// Public: FF4 sample names and the name-based program fallback
// ---------------------------------------------------------------------------
std::string ff4SampleName(int sampleId) {
  // A mirror of FF4SNES/names.json at the time of writing; SnesConvertOptions::ff4SampleNames
  // overrides it, so that file stays the source of truth for callers that load it.
  switch (sampleId) {
    case 1: return "strings";
    case 2: return "guit";
    case 3: return "piano";
    case 4: return "harp";
    case 5: return "organ";
    case 6: return "trumpet";
    case 7: return "flute";
    case 8: return "marimba";
    case 9: return "dbass";
    case 10: return "timpani";
    case 11: return "bpianostr";
    case 12: return "rsnare";
    case 13: return "kick";
    case 14: return "hsnare";
    case 15: return "hkick";
    case 16: return "crash";
    case 17: return "phh";
    case 18: return "agogo";
    case 19: return "maracas";
    case 20: return "cuica";
    case 21: return "timbale";
    case 22: return "whistle";
    case 100: return "sfx0";
    case 101: return "sfx1";
    case 102: return "sfx2";
    case 103: return "sfx3";
    case 104: return "sfx4";
    case 105: return "sfx5";
    case 106: return "sfx6";
    default: return {};
  }
}

// WHICH CARTRIDGE SAMPLE A RECORD'S BYTES ARE.
//
// An FF4 `.spc` names no samples: its driver's runtime record table at ARAM `$1F00` (DIR entries
// `0x40 + k`) holds a BRR start and loop pair and nothing else. The cartridge, however, names its 22
// instrument samples by id, so the join "which sample is this record" is answerable BY CONTENT -
// which is the only way it can be answered from the file alone.
//
// The keys are generated from the cartridge by `tools/make_ff4_sample_content_ids.py` and are
// (length, FNV-1a 64) over the sample's whole BRR stream, both of which must match AND be unique
// (the generator refuses two rows that share a key). MEASURED over all 67 snapshots in FF4SNES/:
// 414 of 521 non-empty records resolve, and the ids are the documented per-song manifests -
// The Prelude's records 0-2 come out 4, 1, 7, which docs/24 section 4 records as ROM song 21's
// manifest and docs/108 re-measured against the cartridge. The records that resolve to nothing are
// the PREVIOUS song's leftovers (the APU's record table is not cleared between songs), and they are
// left unnamed rather than guessed at.
//
// Returns the sample id (1..22), or -1 when no row matches.
std::int32_t ff4SampleIdForBrr(std::span<const std::uint8_t> brr) {
  if (brr.size() < 9 || brr.size() % 9 != 0) return -1;
  std::uint64_t fingerprint = 0xCBF29CE484222325ULL;
  for (const std::uint8_t byte : brr) {
    fingerprint ^= byte;
    fingerprint *= 0x100000001B3ULL;
  }
  std::int32_t found = -1;
  for (std::size_t position = 0; position < kFf4SampleContentIdCount; ++position) {
    const Ff4SampleContentId& key = kFf4SampleContentIds[position];
    if (static_cast<std::size_t>(key.lengthBytes) != brr.size()) continue;
    if (key.fnv1a64 != fingerprint) continue;
    if (found >= 0) return -1;  // two rows agree: refuse the identity rather than pick one
    found = static_cast<std::int32_t>(position) + 1;
  }
  return found;
}

int closestFf7ProgramForName(const std::map<int, std::string>& programs,
                             const std::string& wantedName) {
  const std::string wanted = normalizedName(wantedName);
  if (wanted.empty()) return -1;
  int best = -1;
  int bestScore = kNameScoreFloor;
  for (const auto& entry : programs) {
    const int score = scoreNameCandidate(wanted, normalizedName(entry.second));
    if (score > bestScore) {
      best = entry.first;
      bestScore = score;
    }
  }
  return best;
}

// ---------------------------------------------------------------------------
// Public: the SPC entry points
// ---------------------------------------------------------------------------
bool ff4DriverImageInAram(std::span<const std::uint8_t> aram) noexcept {
  // THE PATTERN AT ITS DOCUMENTED ADDRESS, NOTHING LOOSER. `kDriverPattern` (docs/24 section 1.2)
  // is the FF4 V1 driver's VCmdExec code, and the driver uploads to a FIXED ARAM base, so the
  // fingerprint sits at `kDriverPatternAram` ($0C71) in every FF4 snapshot. Searching the whole
  // 64 KiB for the 20 bytes is NOT the same test and was measured to fail as one: with a
  // whole-image search plus a table-plausibility gate, 180 of 802 NON-FF4 snapshots in this tree
  // matched (79 SD3, 58 CT, 21 FF5, 18 FF6, 4 SD2 — the shared AKAO dispatcher and low bytes in
  // sample data produce both the pattern hit and a plausible-looking table). At the fixed address
  // the census is exact: 67 of 67 FF4 snapshots match, 0 of 802 others (2026-10-24, all eleven
  // corpora in this tree). This is the sparse-header discriminator the SNES probes need — see the
  // header's own comment for why they need it.
  if (aram.size() != static_cast<std::size_t>(kAramSize)) return false;
  const std::size_t at = kDriverPatternAram;
  return std::equal(kDriverPattern.begin(), kDriverPattern.end(), aram.begin() + at);
}

Result<Ff4Song> decodeSpcSong(std::span<const std::uint8_t> spcBytes) {
  const Result<SpcFile> spc = loadSpc(spcBytes);
  if (!spc.ok()) return fail<Ff4Song>(spc.error.code, spc.error.detail, spc.error.offset);
  return decodeAram(spc.value.aram, SnesConvertOptions{}, std::span<const int>{}, 0, nullptr);
}

Result<Sequence> decodeSpcToFf7(std::span<const std::uint8_t> spcBytes,
                                const SnesConvertOptions& options,
                                std::span<const std::uint8_t> romBytes) {
  const Result<SpcFile> spc = loadSpc(spcBytes);
  if (!spc.ok()) return fail<Sequence>(spc.error.code, spc.error.detail, spc.error.offset);

  // A SNAPSHOT THAT DOES NOT CARRY FF4'S V1 DRIVER IMAGE IS NOT FF4 MUSIC, and it is refused HERE rather
  // than handed to the walk below.
  //
  // The walk below reads ARAM $2000 as eight FF4 track pointers and follows each one with FF4's command
  // widths. Another driver's ARAM can satisfy that shape by accident -- and one measurably does:
  // `CTSNES/999 Ozzie Laugh.spc` is a pure sound-effect capture (its V4-CT header has an empty track
  // region, D == E) whose ARAM $2000 holds the V4 driver's SFX data; this entry point read it as 8 tracks
  // of 32 notes and the Song List's preview rendered that as a click train (docs/175 WP-K). The open path
  // already refuses such an image BY NAME (shell.cpp `openV4Spc`'s comment: "a snapshot that carries a
  // game's V4 driver cannot be another game's music reader"), but every other caller of this decoder --
  // the preview path included -- inherited the misroute. The mixed-route rule belongs at the reader, so the
  // check is here and no caller has to remember it.
  //
  // THE TEST IS THE EXACT ONE. `ff4DriverImageInAram` wants the 20-byte VCmdExec fingerprint at its
  // documented ARAM address `kDriverPatternAram` ($0C71), because the driver uploads to a fixed base: 67 of
  // 67 FF4 snapshots in this tree match it and 0 of 802 non-FF4 snapshots do (the census in
  // akako_snes_v1.h's comment beside the probe). Every image the FF4 route legitimately decodes carries
  // it: a real snapshot, an export written by this project on an FF4 base (the writer keeps the base's
  // driver), and the sound-effect decoder's synthesised image (it copies the ROM driver to ARAM
  // $0800..$1FFF, which spans $0C71).
  if (!ff4DriverImageInAram(spc.value.aram)) {
    return fail<Sequence>(
        base::Code::BadSignature,
        "not an FF4 snapshot: the FF4 V1 driver image is absent from ARAM $0C71 (the fingerprint every one "
        "of the 67 FF4 snapshots in this tree carries and none of the 802 other snapshots does), so this "
        "image is another driver's -- reading its data as FF4 track pointers would play a foreign machine's "
        "state as music");
  }

  // THE SNAPSHOT'S OWN ECHO DELAY WINS OVER THE DEFAULT, and it is read from the register the hardware
  // actually uses.
  //
  // EDL is DSP register $7D, low nibble, in 16 ms units. $4D is EON - the per-voice echo ENABLE mask -
  // and its low nibble is 15 whenever voices 0..3 have echo on, which is 37 of the 67 FF4 snapshots on
  // this machine. Reading $4D as the delay is therefore a register mix-up that produces a confident
  // "240 ms" out of an enable mask, and it is recorded here because it was made: measured on all 67
  // snapshots, EDL is 5 in 67 of 67 - 80 ms - which is also what the user said FF4's echo usually is.
  SnesConvertOptions effective = options;
  const std::uint8_t edl = static_cast<std::uint8_t>(spc.value.dsp[0x7D] & 0x0Fu);
  const double snapshotDelayMs = static_cast<double>(edl) * 16.0;
  const bool delayFromSnapshot = options.deriveReverbFromEcho && snapshotDelayMs > 0.0;
  if (delayFromSnapshot) effective.echoDelayMs = snapshotDelayMs;

  Sequence seq;
  Result<Ff4Song> song = decodeAram(spc.value.aram, effective, options.songSampleIds,
                                    options.songId, &seq, romBytes);
  if (!song.ok()) return fail<Sequence>(song.error.code, song.error.detail, song.error.offset);
  seq.diagnostics.push_back("SPC title: '" + spc.value.title + "' (the title field at 0x2E)");
  if (delayFromSnapshot && snapshotDelayMs != options.echoDelayMs) {
    char line[192];
    std::snprintf(line, sizeof(line),
                  "echo delay: %.1f ms from the snapshot's own EDL register ($7D = %u, 16 ms units), "
                  "not the caller's %.1f ms",
                  snapshotDelayMs, static_cast<unsigned>(edl), options.echoDelayMs);
    seq.diagnostics.push_back(line);
  }
  // THE S-DSP ECHO STATE: THE SONG'S OWN $D4/$D5 WIN OVER THE CAPTURED BLOCK, AND THE CAPTURE FILLS IN
  // WHAT NO FF4 COMMAND STATES.
  //
  // docs/31 sections 1 and 5.2 read EON $4D, EDL $7D, EFB $0D, EVOL $2C/$3C, FIR $0F..$7F and FLG $6C,
  // and for EDL and the FIR coefficients the capture IS the only source (the driver has no command for
  // them). But the driver does have commands for the echo's VOLUME and FEEDBACK, and it REWRITES the
  // captured registers when the song starts - measured 2026-11-21 with the spcplay oracle: a copy of
  // "01 The Prelude" whose DSP block had EON/EVOL zeroed and FLG's echo-write bit set rendered a
  // BYTE-IDENTICAL WAV to the original (peak 8603.0, RMS 1387.9), while zeroing one sample's BRR in ARAM
  // changed the render (peak 7613.5). On the corpus EDL is 5 in 67 of 67 snapshots, EVOL is 35 in 62 and
  // EFB is 70 in 61 - i.e. the driver's own defaults - and the snapshots that disagree with the default
  // are moments when the echo was somewhere else (a fade), not the song's setting.
  //
  // So: a commanded $D4/$D5 sets the model's EVOL/EFB; a song that carries NEITHER keeps the capture
  // (nothing better exists) but SAYS SO when the capture routes echo with a zero volume, which is a
  // wired-but-inaudible state worth reporting rather than silently sounding dry.
  seq.snesEcho = chip::snesEchoStateFromDsp(spc.value.dsp, "FF4 snapshot DSP registers (docs/31)");
  if (song.value.commandedEchoVolume >= 0) {
    seq.snesEcho.volume = static_cast<std::uint8_t>(song.value.commandedEchoVolume);
    seq.snesEcho.source += "; EVOL from the song's own $D4 (the driver writes it at run time)";
  }
  if (song.value.commandedEchoFeedback >= 0) {
    seq.snesEcho.feedback = static_cast<std::uint8_t>(song.value.commandedEchoFeedback);
    seq.snesEcho.source += "; EFB from the song's own $D5";
  }
  if (seq.snesEcho.routingMask == 0) seq.snesEcho.routingMask = echoRoutingMaskFromTracks(seq);
  // A WIRED-BUT-INAUDIBLE CAPTURE IS NAMED. EON routes voices and EVOL/EFB are zero: the chip would send
  // them into a unit with no wet level. That is either a dry song or a capture taken before the driver
  // set the echo up, and the two cannot be told apart from the file - so it is stated, not hidden.
  if (seq.snesEcho.enabled && seq.snesEcho.routingMask != 0 && seq.snesEcho.volume == 0 &&
      song.value.commandedEchoVolume < 0) {
    int routed = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
      if (((seq.snesEcho.routingMask >> bit) & 1u) != 0u) ++routed;
    }
    seq.diagnostics.push_back(
        "echo: the snapshot's captured EVOL is 0 while its EON routes " + std::to_string(routed) +
        " voice(s), and the song carries no $D4 to set it - so this model plays DRY. The capture may be a "
        "moment before the driver's own echo init; the corpus default EVOL is 35 (62 of 67 snapshots) and "
        "EFB 70, but neither is written here because a snapshot's captured state is the only evidence this "
        "file gives");
  }
  return ok(std::move(seq));
}

// ---------------------------------------------------------------------------
// Public: the ROM catalog and the ROM entry point
// ---------------------------------------------------------------------------
std::string defaultTitleForFf4Song(int songIndex) {
  // docs/24 section 4.1: the ROM song index is NOT the soundtrack number. These titles were read
  // from each .spc's own title field (offset 0x2E) for the snapshot whose ARAM header matches that
  // ROM index byte-for-byte (scratch/rom-probe/spc_to_song.json), and the twelve rows listed in
  // docs/24 section 4.1 agree with every one of them. Indices 56-62, 64-66 and 68-70 have no
  // snapshot on this machine, so they keep a neutral name rather than an invented one.
  static const std::map<int, const char*> kTitles = {
      // Index 0 is the catalog's empty entry, and that is a measurement rather than a convention:
      // its script pointer resolves to ROM 0x0372EF with a length of 16, those 16 bytes are ALL
      // ZERO, and all eight track pointers read 0x0000 - there is no music to play and
      // decodeSnesSongToFf7 refuses it ("no track pointers at ARAM $2000"). It is listed because the
      // catalog has 70 slots and the UI shows them all, so it needs a label that says what it is.
      {0, "Empty / Unused"},
      {1, "Prologue"},
      {2, "Long Way to Go"},
      {3, "The Porno Magazine!"},
      {4, "Chocobo ~ Chocobo"},
      {5, "Samba de Chocobo!"},
      {6, "Land of Dwarves"},
      {7, "The Final Battle"},
      {8, "Fanfare"},
      {9, "Welcome to Our Town!"},
      {10, "Rydia"},
      {11, "The Dreadful Fight"},
      {12, "Mt. Ordeals"},
      {13, "Main Theme"},
      {14, "The Big Whale"},
      {15, "Cry in Sorrow (part 2)"},
      {16, "Good Night"},
      {17, "Golbez, Clad in Dark"},
      {18, "Melody of Lute"},
      {19, "Theme of Love"},
      {20, "Kingdom Baron"},
      {21, "The Prelude"},
      {22, "Somewhere in the World"},
      {23, "The Tower of Babel"},
      {24, "The Airship"},
      {25, "Tower of Zot"},
      {26, "Fight 2"},
      {27, "Within the Giant"},
      {28, "Illusionary World"},
      {29, "Ring of Bomb"},
      {30, "The Lunarians"},
      {31, "Surprise"},
      {32, "Giott, the Great King"},
      {33, "Palom and Porom"},
      {34, "Dancing Calcobrina"},
      {35, "Run!!!"},
      {36, "Hey, Cid!"},
      {37, "Into the Darkness"},
      {38, "Dancing Girls"},
      {39, "Fight 1"},
      {40, "Castle Damcyan"},
      {41, "Join the Party!"},
      {42, "Cry in Sorrow (part 1)"},
      {43, "Chocobo Forest"},
      {44, "Red Wings"},
      {45, "Suspicion"},
      {46, "Fabul"},
      {47, "The Paladin"},
      {48, "Hello! Big Chocobo!"},
      {49, "Another Moon"},
      {50, "Toroian Beauty"},
      {51, "Mystic Mysidia"},
      {52, "Lunar Subterrane"},
      {53, "Epilogue (part 1)"},
      {54, "Epilogue (part 2)"},
      {55, "Epilogue (part 3)"},
      {63, "Ship Ahoy"},
      {67, "Down the Well"},
  };
  const auto found = kTitles.find(songIndex);
  if (found != kTitles.end()) return found->second;
  return "FF4 Song " + std::to_string(songIndex);
}

SnesRomInfo probeSnesRom(std::span<const std::uint8_t> romBytes) {
  SnesRomInfo info{};
  bool wasHeadered = false;
  const auto clean = cleanRom(romBytes, &wasHeadered);
  info.isHeadered = wasHeadered;
  if (clean.size() < 0x80000) return info;

  info.crc32 = calcCrc32(clean);
  if (clean.size() >= 0x7FC0 + 21) {
    info.title.assign(reinterpret_cast<const char*>(clean.data() + 0x7FC0), 21);
  }

  // THE DRIVER IS THE IDENTITY, NOT THE GAME'S NAME.
  //
  // WHAT WAS HERE, AND WHY IT IS GONE. Acceptance used to be `title contains "FINAL FANTASY 4"/"IV"/"2"/"II"
  // OR crc32 is one of four numbers`. Both halves are GAME IDENTITY rather than facts about the music
  // system: the title test refused a translated, renamed or differently-dumped image of the same game, and
  // both tests refused any other cartridge carrying the same AKAO SNES V1 driver -- a music system this
  // build can already read. The CRC list also has to be extended by hand for every dump anyone owns, which
  // is the same gate wearing a different hat.
  //
  // WHAT REPLACES IT, and why each half is the right question:
  //
  //   * THE DRIVER'S OWN CODE must be in the image. `kDriverPattern` is the 20-byte VCmdExec fingerprint
  //     this file already uses to place the driver in ARAM (`buildAramImageFromRom`), and its ARAM address
  //     is documented (docs/24 section 1.2). MEASURED over the three SNES images in this tree: the pattern
  //     occurs exactly once in the FF4 image (0x20AF8) and NOT AT ALL in FF5's or FF6's. So this is a
  //     driver test that also happens to be the strongest discriminator available.
  //   * THE SONG CATALOG must resolve. The catalog pointer and the 70 three-byte entries are the structure
  //     the import reads, so a song count is the honest statement that this is an image it can serve.
  //     MEASURED: 70 of 70 resolve for the FF4 image, 0 for FF5's and 0 for FF6's.
  //
  // THE TITLE AND CRC REMAIN AS REPORTED FACTS -- `info.title` still labels the Song List and the status
  // bar -- they are simply no longer the gate.
  std::size_t driverAt = 0;
  if (!findPattern(clean, kDriverPattern, &driverAt)) {
    return info;
  }
  info.valid = true;

  // MEASURED, not asserted: walk the catalog and count the entries that resolve to a non-empty
  // script. The previous version of this function set 70 unconditionally, which made the test's
  // assertion on it a tautology.
  const std::uint32_t catalog = addPtrOffset(read24(clean, kSongCatalogPointer));
  std::size_t songs = 0;
  if (catalog != 0) {
    for (int i = 0; i < kRomSongCount; ++i) {
      const std::uint32_t script =
          addPtrOffset(read24(clean, static_cast<std::size_t>(catalog) +
                                         static_cast<std::size_t>(i) * 3));
      if (script == 0) continue;
      if (static_cast<std::size_t>(script) + 2 > clean.size()) continue;
      if (readU16(clean, script) == 0) continue;
      ++songs;
    }
  }
  if (songs < kMinPlausibleRomSongs) {
    // Not a song catalog this build can serve. The driver pattern alone is not enough: an image can carry
    // the driver's code and no readable catalog, and that is a refusal rather than a decode of noise.
    info.valid = false;
    info.songCount = songs;
    return info;
  }
  info.songCount = songs;
  // The documented instrument count: tools/snes_sample_extract.py enumerates indices 1..22 of the
  // BRR pointer table at 0x024003. The table itself has no length field, so this is the extractor's
  // established enumeration rather than a measurement.
  info.sampleCount = kRomSampleCount;
  return info;
}

std::vector<SnesSongEntry> listSnesSongs(std::span<const std::uint8_t> romBytes) {
  std::vector<SnesSongEntry> out;
  const auto rom = cleanRom(romBytes);
  if (rom.size() < kSoundDataBase + 0x20) return out;

  const std::uint32_t catalog = addPtrOffset(read24(rom, kSongCatalogPointer));
  if (catalog == 0) return out;

  for (int i = 0; i < kRomSongCount; ++i) {
    const std::size_t pointerAt = static_cast<std::size_t>(catalog) +
                                  static_cast<std::size_t>(i) * 3;
    const std::uint32_t script = addPtrOffset(read24(rom, pointerAt));
    if (script == 0) continue;
    if (static_cast<std::size_t>(script) + 2 > rom.size()) continue;

    // The ROM copy of a song carries a leading u16 length that the SPC copy does not (docs/24
    // section 1.1), and the track pointers follow it.
    const std::uint16_t scriptLength = readU16(rom, script);
    if (scriptLength == 0) continue;

    SnesSongEntry entry;
    entry.index = i;
    entry.title = defaultTitleForFf4Song(i);
    entry.romOffset = script + 2;
    entry.length = scriptLength;
    const std::vector<int> manifest = readRomManifest(rom, i);
    // BOTH SHAPES, because two kinds of consumer want two different things. `sampleIds` is the USED set
    // the mapping UI lists and the scorer maps (zeros are not samples); `sampleSlots` is the raw
    // 16-slot manifest with the zeros kept, which is the array `0xDB 0x40+k` actually indexes. The list
    // used to be pre-filtered for everyone, which silently broke the positional contract for the one
    // consumer that speaks in `0x40+k` - a song whose manifest had a zero before a used slot would have
    // shifted every later slot by one. Measured over the USA ROM: no song has that shape, so nothing was
    // audibly wrong, but the contract is the contract (docs/17 17.9.63).
    entry.sampleSlots = manifest;
    for (int id : manifest) {
      if (id != 0) entry.sampleIds.push_back(id);
    }
    out.push_back(std::move(entry));
  }
  return out;
}

base::Result<akseq::codec::akao::Sequence> decodeSnesSongToFf7(
    std::span<const std::uint8_t> romBytes, int songIndex, const SnesConvertOptions& options) {
  const auto rom = cleanRom(romBytes);
  const std::vector<SnesSongEntry> songs = listSnesSongs(rom);
  const SnesSongEntry* entry = nullptr;
  for (const SnesSongEntry& candidate : songs) {
    if (candidate.index == songIndex) {
      entry = &candidate;
      break;
    }
  }
  if (entry == nullptr) {
    return fail<Sequence>(Code::NoSequence, "FF4 song index " + std::to_string(songIndex) +
                                                " is not in the ROM's song catalog");
  }

  std::array<std::uint8_t, kAramSize> image{};
  std::vector<std::string> diagnostics;
  const Result<bool> built = buildAramImageFromRom(rom, *entry, image, diagnostics);
  if (!built.ok()) return fail<Sequence>(built.error.code, built.error.detail, built.error.offset);

  const std::vector<int> manifest = readRomManifest(rom, songIndex);
  Sequence seq;
  Result<Ff4Song> song = decodeAram(image, options, manifest,
                                    static_cast<std::uint16_t>(songIndex), &seq, rom);
  if (!song.ok()) return fail<Sequence>(song.error.code, song.error.detail, song.error.offset);
  seq.diagnostics.insert(seq.diagnostics.begin(), diagnostics.begin(), diagnostics.end());
  seq.diagnostics.push_back("song title: '" + entry->title + "' (" +
                            std::to_string(entry->sampleIds.size()) +
                            " manifest entries; the ROM copy of a song carries the u16 length the "
                            "SPC copy does not)");
  // THE ECHO STATE FOR THE ROM PATH, which has no DSP snapshot to read: the measured FF4 house setting
  // (see `snesEchoDefaultsForFf4`) with the routing union from the song's own echo commands. Honest
  // rather than absent: the model must carry an S-DSP echo for the Player to play one, and the values are
  // the documented measurements with the limitation stated in `source`.
  seq.snesEcho = snesEchoDefaultsForFf4(seq);
  return ok(std::move(seq));
}

}  // namespace akseq::codec::snes
