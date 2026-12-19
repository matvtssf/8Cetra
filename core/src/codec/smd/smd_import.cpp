// Akao Sequencer — Square SMD/WDS (Xenogears / VGMTrans "FFT") input driver.
//
// The measured format reference is docs/118-smd-wds-fft-engine.md. Everything here is a direct port of
// that round's probes (`scratch/smdwds/`), with the same rules:
//
//   * the SMD bank is little-endian and its track pointers are bank-relative;
//   * a status byte < 0x80 is a NOTE whose velocity is the status byte and whose next byte `d` carries
//     key = octave*12 + d/19, duration = deltaTimeTable[d % 19] (an explicit byte follows when 0);
//   * the 128 entry dispatch table gives each command's operand width (62/39/12/15 for none/one/two/
//     three bytes; 0x9E is the only conditional one and is treated as three);
//   * finite repeats (`0x98`/`0x99`, with `0x9A` breaking on the last pass) are UNROLLED, so the model
//     timeline is the driver's own execution order; the infinite loop (`0x91` … `0x90`) becomes the
//     model's `0xC8`/`0xCA` pair;
//   * the WDS sample banks are copied verbatim (PSX ADPCM on both sides) into one synthesised
//     `AkaoBank`, one articulation per used (bank id, program) pair;
//   * the measured effect laws (docs/118 §7) convert each source command into the FF7-shaped model
//     opcode of the same effect; everything else is counted and named in `stats.diagnostics`.
#include "akseq/codec/smd/smd_import.h"

#include "akseq/codec/akao/akao_effect_map.h"  // kFf7TempoDivisor (the measured tempo pair)
#include "akseq/chip/spu_reverb.h"  // the standard PSX preset table the driver writes

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::smd {
namespace {

using base::Code;
using base::Error;

// The measured SMD bank location in the 46-file corpus: text offset 0xF0000 (VMA 0x80100000 on the
// 0x80010000-loaded PS-X EXE text). Detection also accepts a validated bank found anywhere else, so a
// re-based flattening still imports.
constexpr std::uint32_t kSmdExpectedVma = 0x80100000u;
constexpr std::uint32_t kSmdTextOffset = 0xF0000u;

// The bank ids the driver uses for its own template header (docs/118 §5): never a song bank.
constexpr std::uint32_t kTemplateBankId = 251u;
// The shared bank's measured id (13 instruments, byte-identical in 31 files).
constexpr std::uint32_t kSharedBankId = 38u;

// Upper bounds, all far above the measured corpus (max 25 tracks, 2 banks per file, 5067 notes/song).
constexpr int kMaxTracks = 32;
constexpr int kMaxSourceEventsPerTrack = 200000;
constexpr int kMaxWalkSteps = 4000000;
constexpr std::uint32_t kMaxSampleCollection = 0x100000u;

// docs/118 §7.0: the driver's three clocks. The musical-tick base is measured from the PSF-SPU-Player
// oracle's note-onset slopes on TWO songs (216 Awakening, operand 138 → 168.254 BPM; 103 Bonds of Sea
// and Fire, operand 68 → 82.909 BPM): both give C = 45212.4 samples ± 0.3, i.e. 0.36% SLOWER than the
// old 45050 estimate. The old value made every XG song run slightly fast (the user's "tempo is a bit
// too fast compared to the oracle"). The driver's 240 Hz callback + 16-bit accumulator is exactly
// linear in the tempo operand, so one constant fits every operand.
constexpr double kMusicalTickBaseSamples = 45212.5;
constexpr double kTicksPerSecondBase = 55125.0;      // BPM = 55125 * tempo / 45212.5

// The measured duration ladder: deltaTimeTable[] in the model (same table, docs/118 §3).
const std::array<std::uint8_t, 19>& deltaTable() {
  static const std::array<std::uint8_t, 19> kTable{0, 192, 144, 96, 72, 64, 48, 36, 32, 24, 18,
                                                   16, 12,  9,  8,  6,  4,  3,  2};
  return kTable;
}

// docs/118 §6.2: the measured operand widths, indexed by (status - 0x80).
std::uint8_t operandWidth(std::uint8_t status) {
  switch (status) {
    // three
    case 0x8E: case 0x9C: case 0x9E: case 0xB8: case 0xBC: case 0xC1:
    case 0xD8: case 0xD9: case 0xE4: case 0xE5: case 0xEC: case 0xED:
    case 0xF0: case 0xF1: case 0xF8:
      return 3;
    // two
    case 0x97: case 0x9D: case 0xA2: case 0xA7: case 0xC7: case 0xD3:
    case 0xD4: case 0xE2: case 0xEA: case 0xF2: case 0xF9: case 0xFC:
      return 2;
    // one
    case 0x80: case 0x81: case 0x8D: case 0x94: case 0x98: case 0xA0: case 0xA1:
    case 0xA4: case 0xA5: case 0xA6: case 0xA9: case 0xAA: case 0xAC: case 0xAD:
    case 0xB4: case 0xB5: case 0xC2: case 0xC3: case 0xC4: case 0xC5: case 0xC6:
    case 0xC8: case 0xC9: case 0xCA: case 0xD0: case 0xD1: case 0xD2: case 0xD6:
    case 0xD7: case 0xE0: case 0xE1: case 0xE3: case 0xE8: case 0xE9: case 0xEB:
    case 0xF6: case 0xF7: case 0xFD: case 0xFE:
      return 1;
    default:
      return 0;
  }
}

std::string hexByte(int value) {
  constexpr char kDigits[] = "0123456789ABCDEF";
  const int byte = value & 0xFF;
  std::string text = "0x";
  text += kDigits[(byte >> 4) & 0xF];
  text += kDigits[byte & 0xF];
  return text;
}

std::string hex32(std::uint32_t value) {
  char buffer[12];
  std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
  return buffer;
}

int clampKey(int key) { return std::clamp(key, 0, 127); }

// The FF7 model's tempo word for a BPM (the SNTp importer's helper, same law).
std::uint16_t tempoWordForBpm(double bpm) {
  const double word = std::clamp(bpm, 1.0, 1000.0) * codec::akao::kFf7TempoDivisor;
  return static_cast<std::uint16_t>(std::clamp<long>(std::lround(word), 1, 65535));
}

// 0xE8/0xE9 operand for the model from a source tempo operand: BPM = 55125 * t / 45050.
std::uint16_t tempoWordForOperand(int operand) {
  const double bpm = kTicksPerSecondBase * static_cast<double>(std::clamp(operand, 0, 255)) /
                     kMusicalTickBaseSamples;
  return tempoWordForBpm(bpm);
}

// The slide/ramp counters are decremented in the per-TICK updater (0x8003C4C4 is called inside the tick
// loop at 0x8003C2D0, not once per VSync), so their operand is already in musical ticks. Kept for the
// few callers that still pass a frame count; the 0xE2/0xEA/0xF8 handlers use the operand directly.
int framesToTicks(int frames, double bpm) {
  if (frames <= 0) return 0;
  const double ticksPerSecond = std::max(1.0, bpm) * 48.0 / 60.0;
  return std::max(1, static_cast<int>(std::lround(static_cast<double>(frames) * ticksPerSecond / 60.0)));
}

double bpmForOperand(int operand) {
  return kTicksPerSecondBase * static_cast<double>(std::clamp(operand, 0, 255)) / kMusicalTickBaseSamples;
}

// ---------------------------------------------------------------------------------------------------
// SMD / WDS structures
// ---------------------------------------------------------------------------------------------------

struct SmdHeader {
  std::uint32_t vma = 0;
  std::uint32_t offset = 0;  // image offset
  std::uint16_t length = 0;
  std::uint8_t trackCount = 0;
  std::uint8_t percussionCount = 0;
  std::uint16_t associatedBank = 0;
  std::uint16_t titlePtr = 0;
  std::uint16_t percussionPtr = 0;
  std::vector<std::uint16_t> trackOffsets;
  std::string title;
};

struct WdsInstrument {
  std::uint32_t bodyUnits = 0;   // ptBody: sample byte offset = units*8 in the collection
  std::uint16_t loopUnits = 0;   // ptLoop: loop byte offset = units*8 from the sample start
  std::uint8_t fineTune = 0;     // 0..255 = 0..100 cents
  std::int8_t semitoneTune = 0;  // unity key = 0x3C - value
  std::uint32_t rateWord = 0;    // Ar|Dr<<8|Sl<<12|Sr<<16|Rr<<24
  std::uint16_t modeWord = 0;    // Am|Sm<<4|Rm<<8
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
};

struct WdsBank {
  std::uint32_t vma = 0;
  std::uint32_t offset = 0;
  std::uint32_t id = 0;
  std::uint32_t headerSize = 0;   // szHeader1: 0x30 + count*0x10
  std::uint32_t sampleBytes = 0;  // szSampColl
  std::uint32_t lastInstrument = 0;
  std::uint32_t spuBase = 0;  // the SPU RAM byte address the collection is uploaded to (+0x28)
  // FFT's `dwds` variant (VGMTrans `WdsInstrSet::VERSION_DWDS`, FFTInstr.cpp): same 0x30 header and
  // record table, but ptBody/ptLoop are BYTE offsets (not 8-byte units) and the envelope is six
  // individual bytes (Ar, Dr, Sr, Rr, Sl, Am) instead of the packed rate/mode words.
  bool dwds = false;
  std::vector<WdsInstrument> instruments;

  [[nodiscard]] std::uint32_t sampleCollectionVma() const noexcept { return vma + headerSize; }
};

struct PercussionTable {
  std::uint32_t vma = 0;
  std::uint8_t count = 0;
  struct Record {
    std::uint8_t note = 0;
    std::uint8_t instrument = 0;
    std::uint8_t pitchKey = 0;
    // THE DRIVER'S NOTE-ON READS ONLY BYTES 1, 2 AND 4 OF THE 5-BYTE RECORD (0x8003CC84):
    //   0x8003CCA4  lbu  a0, 0(entry)  ; instrument
    //   0x8003CCB0  lbu  v0, 1(entry)  ; pitch key
    //   0x8003CCD4  lbu  v1, 3(entry)  ; -> T+0x74 (pan), shifted << 8 by 0x8003CCDC
    // Byte 3 (the record's 4th byte, 0x78 in all 147 corpus records) is never loaded at all.
    // The note's status byte is its velocity (stored at T+0x76 by 0x8003C780 before the percussion path),
    // and the percussion path does not overwrite T+0x76.
    std::uint8_t volumeByte = 0;  // +3: 0x78 in every corpus record; unread by the driver
    std::uint8_t pan = 0;         // +4: runtime entry byte 3 -> T+0x74 (pan) << 8
  };
  std::vector<Record> records;
};

// THE 8.24 CHANNEL-VOLUME BYTE THE DRIVER'S MIXER ACTUALLY SEES. 0xE0 stores v<<24 and the mixer loads
// the high signed halfword ((s16)(v<<8), 0x8003EC58): 0x80..0xFF are negative and clamp to zero
// (0x8003EC88-0x8003EC90). A source operand >= 0x80 is therefore SILENCE, not 127.
int sourceVolumeByte(int byte) { return byte < 0x80 ? byte : 0; }

// THE PERCUSSION KIT IS INDEXED BY THE NOTE, NOT BY THE RECORD'S POSITION IN THE TABLE.
//
// The driver's loader (0x8003B0AC) stores each 5-byte record at `runtime_table + record.note*4`, and the
// percussion note-on (0x8003CC84) reads `runtime_table + note*4`, where `note` is the note's KEY: the
// note handler computes `octave*12 + data/19` (0x8003C79C-0x8003C7D0) and passes it to the percussion
// path in `$a2` (0x8003CC90 masks it and shifts by 2). Byte 0 of a record is therefore the MIDI note the
// drum answers to, and the records are NOT stored in note order (measured: 104's kit is
// 52,51,55,53,50,49,47,45; docs/118 §6.3). A positional lookup (the first version used
// `min(velocity, count-1)`) collapses many keys onto one record — measured on XGPSX/119 Stage of Death:
// all 749 percussion notes became the kit's LAST record (note 55 = bank 38 program 10), which is the
// user's "bank 38 program 10 is playing for all the drums".
//
// A key the kit has no record for reads the zeroed runtime slot: instrument 0, pitch byte 0, volume 0 —
// a key-on at volume 0, i.e. silence (measured: docs/118 §7.10's constant-status synthetic notes all
// produced the same SSA and an inaudible level).
const PercussionTable::Record* percussionRecordFor(const PercussionTable& kit, int noteKey) {
  for (const PercussionTable::Record& record : kit.records) {
    if (record.note == noteKey) return &record;
  }
  return nullptr;
}

void composeAdsr(WdsInstrument& instrument) {
  const std::uint8_t ar = static_cast<std::uint8_t>(instrument.rateWord & 0x7F);
  const std::uint8_t dr = static_cast<std::uint8_t>((instrument.rateWord >> 8) & 0x0F);
  const std::uint8_t sl = static_cast<std::uint8_t>((instrument.rateWord >> 12) & 0x0F);
  const std::uint8_t sr = static_cast<std::uint8_t>((instrument.rateWord >> 16) & 0x7F);
  const std::uint8_t rr = static_cast<std::uint8_t>((instrument.rateWord >> 24) & 0x1F);
  const std::uint8_t am = static_cast<std::uint8_t>(instrument.modeWord & 0x07);
  const std::uint8_t sm = static_cast<std::uint8_t>((instrument.modeWord >> 4) & 0x07);
  const std::uint8_t rm = static_cast<std::uint8_t>((instrument.modeWord >> 8) & 0x07);
  instrument.adsr1 = static_cast<std::uint16_t>(((am >> 2) & 1) << 15 | ar << 8 | dr << 4 | sl);
  instrument.adsr2 = static_cast<std::uint16_t>(((sm >> 1) & 3) << 14 | sr << 6 | ((rm >> 2) & 1) << 5 | rr);
}

// Read a little-endian SMD header at `vma`, validating every field the walk depends on.
bool parseSmd(const psx::Image& image, std::uint32_t vma, SmdHeader& out) {
  if (!image.contains(vma, 0x30)) return false;
  if (image.u8(vma) != 's' || image.u8(vma + 1) != 'm' || image.u8(vma + 2) != 'd' ||
      image.u8(vma + 3) != 's') {
    return false;
  }
  out.vma = vma;
  out.offset = image.offsetOf(vma);
  out.length = image.u16(vma + 0x08);
  out.trackCount = image.u8(vma + 0x14);
  out.percussionCount = image.u8(vma + 0x15);
  out.associatedBank = image.u16(vma + 0x16);
  out.titlePtr = image.u16(vma + 0x1E);
  out.percussionPtr = image.u16(vma + 0x20);
  if (out.length < 0x30 || out.trackCount == 0 || out.trackCount > kMaxTracks) return false;
  if (!image.contains(vma, out.length)) return false;
  const std::uint32_t tableBytes = 0x22u + 2u * out.trackCount;
  if (tableBytes > out.length) return false;
  out.trackOffsets.clear();
  out.trackOffsets.reserve(out.trackCount);
  for (std::uint8_t i = 0; i < out.trackCount; ++i) {
    const std::uint16_t pointer = image.u16(vma + 0x22 + 2 * i);
    if (pointer < tableBytes || pointer >= out.length) return false;
    out.trackOffsets.push_back(pointer);
  }
  if (out.titlePtr < tableBytes || out.titlePtr >= out.length) return false;
  if (out.percussionPtr < out.titlePtr || out.percussionPtr >= out.length) return false;
  const std::uint32_t titleBytes = out.percussionPtr - out.titlePtr;
  out.title.clear();
  for (std::uint32_t i = 0; i < titleBytes; ++i) {
    const std::uint8_t c = image.u8(vma + out.titlePtr + i);
    if (c == 0) break;
    if (c >= 0x20 && c < 0x7F) out.title.push_back(static_cast<char>(c));
  }
  return true;
}

// Validate a candidate "wds " (Xenogears) or "dwds" (FFT) bank against the driver's own record layout
// (docs/118 §5/§6.3; FFT's variant from VGMTrans FFTInstr.cpp's VERSION_DWDS branch).
bool parseWds(const psx::Image& image, std::uint32_t vma, WdsBank& out) {
  if (!image.contains(vma, 0x30)) return false;
  const bool wds = image.u8(vma) == 'w' && image.u8(vma + 1) == 'd' && image.u8(vma + 2) == 's' &&
                   image.u8(vma + 3) == ' ';
  const bool dwds = image.u8(vma) == 'd' && image.u8(vma + 1) == 'w' && image.u8(vma + 2) == 'd' &&
                    image.u8(vma + 3) == 's';
  if (!wds && !dwds) return false;
  WdsBank bank;
  bank.dwds = dwds;
  bank.vma = vma;
  bank.offset = image.offsetOf(vma);
  bank.headerSize = image.u32(vma + 0x10);
  bank.sampleBytes = image.u32(vma + 0x14);
  bank.lastInstrument = image.u32(vma + 0x1C);
  bank.id = image.u32(vma + 0x20);
  bank.spuBase = image.u32(vma + 0x28);
  if (bank.headerSize < 0x30 || bank.headerSize > 0x2000) return false;
  if (bank.lastInstrument > 255) return false;
  if (bank.headerSize != 0x30u + (bank.lastInstrument + 1u) * 0x10u) return false;
  if (bank.sampleBytes > kMaxSampleCollection) return false;
  const std::uint64_t end = static_cast<std::uint64_t>(bank.headerSize) + bank.sampleBytes;
  if (end == 0 || end > 0x200000u) return false;
  if (!image.contains(vma, static_cast<std::size_t>(end))) return false;
  // VGMTrans's structural check: the first sixteen bytes of the sample section are zero.
  for (int i = 0; i < 16; ++i) {
    if (image.u8(vma + bank.headerSize + static_cast<std::uint32_t>(i)) != 0) return false;
  }
  bank.instruments.clear();
  for (std::uint32_t i = 0; i <= bank.lastInstrument; ++i) {
    const std::uint32_t recordVma = vma + 0x30 + i * 0x10;
    WdsInstrument instrument;
    instrument.bodyUnits = image.u32(recordVma + 0x00);
    instrument.loopUnits = image.u16(recordVma + 0x04);
    instrument.fineTune = image.u8(recordVma + 0x06);
    instrument.semitoneTune = static_cast<std::int8_t>(image.u8(recordVma + 0x07));
    if (dwds) {
      // FFT: Ar, Dr, Sr, Rr, Sl, Am are individual bytes at +0x08..+0x0D (FFTInstr.cpp VERSION_DWDS).
      const std::uint8_t ar = image.u8(recordVma + 0x08);
      const std::uint8_t dr = image.u8(recordVma + 0x09);
      const std::uint8_t sr = image.u8(recordVma + 0x0A);
      const std::uint8_t rr = image.u8(recordVma + 0x0B);
      const std::uint8_t sl = image.u8(recordVma + 0x0C);
      const std::uint8_t am = image.u8(recordVma + 0x0D);
      instrument.adsr1 = static_cast<std::uint16_t>(((am > 1) ? 0x8000u : 0u) | ((ar & 0x7Fu) << 8) |
                                                    ((dr & 0x0Fu) << 4) | (sl & 0x0Fu));
      instrument.adsr2 = static_cast<std::uint16_t>(((sr & 0x7Fu) << 6) | (rr & 0x1Fu));
    } else {
      instrument.rateWord = image.u32(recordVma + 0x08);
      instrument.modeWord = image.u16(recordVma + 0x0C);
      composeAdsr(instrument);
    }
    bank.instruments.push_back(instrument);
  }
  out = std::move(bank);
  return true;
}

// The sample body of instrument `index`: from its ptBody to the next instrument's (or the collection
// end), in the image's coordinate space. The 16-byte zero marker block is part of the body.
struct SampleSpan {
  std::uint32_t imageOffset = 0;
  std::uint32_t bytes = 0;
  std::uint32_t loopOffset = 0;
  bool loops = false;
};

SampleSpan instrumentSampleSpan(const psx::Image& image, const WdsBank& bank, std::size_t index) {
  SampleSpan span;
  const WdsInstrument& instrument = bank.instruments[index];
  // Xenogears' `wds ` stores ptBody/ptLoop in 8-byte units; FFT's `dwds` stores byte offsets.
  const std::uint64_t unit = bank.dwds ? 1u : 8u;
  const std::uint64_t collectionStart = bank.offset + bank.headerSize;
  const std::uint64_t start = collectionStart + static_cast<std::uint64_t>(instrument.bodyUnits) * unit;
  const std::uint64_t collectionEnd = collectionStart + bank.sampleBytes;
  if (start >= collectionEnd) return span;
  std::uint64_t next = collectionEnd;
  for (std::size_t i = 0; i < bank.instruments.size(); ++i) {
    if (i == index) continue;
    const std::uint64_t other = collectionStart + static_cast<std::uint64_t>(bank.instruments[i].bodyUnits) * unit;
    if (other > start && other < next) next = other;
  }
  std::uint64_t length = std::min(next, collectionEnd) - start;
  length -= length % 16u;  // ADPCM blocks are 16 bytes
  if (length < 16) return span;
  span.imageOffset = static_cast<std::uint32_t>(start);
  span.bytes = static_cast<std::uint32_t>(length);
  const std::uint64_t loop = static_cast<std::uint64_t>(instrument.loopUnits) * unit;
  if (instrument.loopUnits != 0 && loop + 16 <= length) {
    // The loop must land on a block whose flags carry LOOP START (the driver uses ptLoop directly).
    const std::uint8_t flags = image.u8(bank.vma + bank.headerSize +
                                        static_cast<std::uint32_t>(static_cast<std::uint64_t>(instrument.bodyUnits) * unit + loop) + 1u);
    if ((flags & 0x04u) != 0) {
      span.loopOffset = static_cast<std::uint32_t>(loop);
      span.loops = true;
    }
  }
  return span;
}

// THE GAME-WIDE SHARED BANK 38, AS A FINGERPRINT TABLE.
//
// The driver's initialisation registers the bank at 0x800B0000 (bank 38 in 31 of the 46 corpus files)
// BEFORE the song's own bank, so the loaded-bank list head is the shared bank. 0xFE looks a requested
// id up in that list and on a miss stores the LIST HEAD into the track's bank pointer (0x8003E4F0):
// `0xFE 00` in 216 Awakening therefore means "the shared bank 38", not "the song bank". In 15 PSFs the
// ripper did not embed the shared bank at 0x800B0000 (the bytes are zero), so the PSF emulator
// registers a bogus id-0 bank there and plays the wrong zero-bank program. The shared bank's sample
// bodies are the standard game-wide collection and most are duplicated byte-for-byte in the song's own
// bank; Awakening's shared program 2 (= 25280 bytes, 0xC7FFF00/0x0771) is exactly bank 68 program 15.
// These fingerprints let the importer recover the intended shared-bank instrument from a duplicate
// embedded sample instead of silently falling back to the song's current program. The table is derived
// from the standard bank's 13 records (docs/242); the sample fingerprint is FNV-1a 64 over the body.
struct SharedBankFingerprint {
  std::uint32_t sampleBytes;
  std::uint16_t loopUnits;
  std::uint8_t fineTune;
  std::uint8_t semitoneTune;
  std::uint32_t rateWord;
  std::uint16_t modeWord;
  std::uint64_t sampleHash;
};

const std::array<SharedBankFingerprint, 13>& sharedBank38Fingerprints() {
  static const std::array<SharedBankFingerprint, 13> kTable{{
      {2240u, 274u, 243, 243, 0x0A7FFF00u, 0x0331u, 0xDE35AB94909D8CABull},
      {7248u, 884u, 122, 254, 0x0A7FFF00u, 0x0331u, 0xECC29556E387826Full},
      {25280u, 1282u, 251, 251, 0x0C7FFF00u, 0x0771u, 0x60BA20D70E211CEDull},
      {18336u, 284u, 231, 246, 0x0B7FFF00u, 0x0731u, 0xDBDC60F88E12D2B7ull},
      {21760u, 868u, 18, 19, 0x0B7FFF00u, 0x0731u, 0xD49BD499F42EACBAull},
      {5712u, 708u, 241, 243, 0x0D38FF00u, 0x0771u, 0x222825E1A84BC037ull},
      {21920u, 2738u, 202, 255, 0x0B7FFF00u, 0x0731u, 0x5F8F1A5C227CE7BCull},
      {9376u, 1170u, 0, 0, 0x0C7FFF00u, 0x0731u, 0xF3A12D53709F5242ull},
      {16448u, 2054u, 192, 255, 0x0C7FFF00u, 0x0731u, 0x12E7B909EA9D0E47ull},
      {7472u, 932u, 213, 255, 0x0C7FFF00u, 0x0731u, 0x110C95ABEA8B0BD7ull},
      {13216u, 1650u, 157, 237, 0x0C7FFF00u, 0x0775u, 0x304196143C7DC530ull},
      {688u, 82u, 239, 236, 0x0C7FFF00u, 0x0731u, 0x590C96F6966A3E58ull},
      {5168u, 644u, 0, 0, 0x047FFF00u, 0x0331u, 0x4050DDCBED4231BCull},
  }};
  return kTable;
}

std::uint64_t fnv1a64(const psx::Image& image, std::uint32_t vma, std::uint32_t bytes) {
  const auto data = image.spanAt(vma, bytes);
  std::uint64_t hash = 0xCBF29CE484222325ull;
  for (const std::uint8_t byte : data) {
    hash ^= byte;
    hash *= 0x100000001B3ull;
  }
  return hash;
}

const WdsBank* bankById(const std::map<std::uint32_t, WdsBank>& banks, std::uint32_t id) {
  const auto it = banks.find(id);
  return it == banks.end() ? nullptr : &it->second;
}

std::string bankLabelText(const std::map<std::uint32_t, WdsBank>& banks, bool usedShared, bool fft) {
  std::string text = fft ? "Final Fantasy Tactics WDS (dwds) bank" : "Xenogears WDS bank";
  if (banks.size() == 1) {
    text += " (bank " + std::to_string(banks.begin()->first) + ", " +
            std::to_string(banks.begin()->second.instruments.size()) + " instruments)";
  } else {
    text += " (" + std::to_string(banks.size()) + " banks";
    if (usedShared) text += ", shared bank " + std::to_string(kSharedBankId) + " included";
    text += ")";
  }
  return text;
}

// ---------------------------------------------------------------------------------------------------
// Raw walk (execution order: finite repeats unrolled, infinite loop located)
// ---------------------------------------------------------------------------------------------------

enum class RawKind : std::uint8_t { Note, Rest, Control };

struct RawEvent {
  int tick = 0;
  RawKind kind = RawKind::Control;
  std::uint8_t opcode = 0;   // source byte for Control
  std::uint8_t operands[3] = {0, 0, 0};
  std::uint8_t operandBytes = 0;
  int key = 0;        // Note: absolute key at the walk's octave
  int duration = 0;   // Note: ticks (ties folded in); Rest: ticks
  int velocity = 0;   // Note: the status byte
};

struct RawTrack {
  std::vector<RawEvent> events;
  int endTick = 0;
  int loopPointTick = -1;  // the last-executed 0x91's tick, -1 when the track never sets one
  bool infiniteLoop = false;
  bool malformed = false;
  int notes = 0;
  int rests = 0;
  int ties = 0;
  int repeats = 0;  // loop-back iterations walked (finite repeats are unrolled)
};

struct LoopPair {
  std::uint32_t startCursor = 0;  // position after 0x98's operand
  std::uint32_t endCursor = 0;    // position after the matching 0x99
};

// Structural pre-scan: pair every 0x98 with its matching 0x99, so the walk can honour 0x9A (break on the
// last pass) by jumping past the pair's end. The scan uses the same width table and note lengths, so it
// cannot disagree with the walk.
bool prescanLoops(const psx::Image& image, std::uint32_t start, std::uint32_t end,
                  std::vector<LoopPair>& pairs, std::map<std::uint32_t, std::size_t>& pairAtStart) {
  std::vector<std::size_t> open;
  std::uint32_t cursor = start;
  int steps = 0;
  while (cursor < end && steps++ < kMaxWalkSteps) {
    const std::uint8_t status = image.u8(cursor);
    ++cursor;
    if (status < 0x80) {
      const std::uint8_t data = image.u8(cursor++);
      if (deltaTable()[data % 19] == 0) ++cursor;
      if (cursor > end) return false;
      continue;
    }
    const std::uint8_t width = operandWidth(status);
    if (status == 0x98) {
      // The pair's start is after the count operand; it is closed by the matching 0x99.
      LoopPair pair;
      pair.startCursor = cursor + width;
      const std::size_t index = pairs.size();
      pairs.push_back(pair);
      pairAtStart[pairs.back().startCursor] = index;
      open.push_back(index);
    } else if (status == 0x99) {
      if (open.empty()) return false;
      pairs[open.back()].endCursor = cursor + width;
      open.pop_back();
    } else if (status == 0x90) {
      break;
    }
    cursor += width;
    if (cursor > end) return false;
  }
  return true;
}

bool walkTrack(const psx::Image& image, std::uint32_t start, std::uint32_t end, RawTrack& out) {
  std::vector<LoopPair> pairs;
  std::map<std::uint32_t, std::size_t> pairAtStart;
  if (!prescanLoops(image, start, end, pairs, pairAtStart)) {
    out.malformed = true;
  }
  struct LoopFrame {
    std::uint32_t startCursor = 0;
    int remaining = 0;
    std::size_t pairIndex = 0;
    // THE DRIVER SAVES THE OCTAVE STATE IN THE LOOP RECORD. `0x98 REPBEGIN` stores the octave base in
    // record byte +2 (`sb $a0, 2($v1)` at 0x8003CF2C-0x8003CF34), and `0x99 REPEND` restores it on
    // EVERY loop-back (`lbu $v1, 2($a1)` / `sh $v1, 102($a2)` at 0x8003CF74-0x8003CF88). The driver's
    // exit pass does NOT restore it (the pop path only decrements the depth), which is why `exitOctave`
    // is captured on the first pass: `0x9A` breaks to the loop end with that value in force. Without
    // this, a body that steps the octave (`0x94`/`0x95`/`0x96`) climbed or fell once per repeat — the
    // user's "octaves progressively get higher or lower" bug.
    int savedOctave = 0;   // octave base at the 0x98, restored on each repeat
    int exitOctave = -1;   // octave base at the matching 0x99 on the first pass (for 0x9A)
  };
  std::vector<LoopFrame> frames;
  std::uint32_t cursor = start;
  int tick = 0;
  int octave = 3;
  int steps = 0;
  std::size_t lastNoteIndex = static_cast<std::size_t>(-1);
  while (cursor < end && steps++ < kMaxWalkSteps) {
    if (out.events.size() >= static_cast<std::size_t>(kMaxSourceEventsPerTrack)) {
      out.malformed = true;
      break;
    }
    const std::uint8_t status = image.u8(cursor);
    ++cursor;
    if (status < 0x80) {
      const std::uint8_t data = image.u8(cursor++);
      int duration = deltaTable()[data % 19];
      if (duration == 0) duration = image.u8(cursor++);
      RawEvent event;
      event.tick = tick;
      event.kind = RawKind::Note;
      event.key = octave * 12 + data / 19;
      event.duration = duration;
      event.velocity = status;
      tick += duration;
      lastNoteIndex = out.events.size();
      out.events.push_back(event);
      ++out.notes;
      continue;
    }
    if (cursor + operandWidth(status) > end) {
      out.malformed = true;
      break;
    }
    std::uint8_t operands[3] = {0, 0, 0};
    const std::uint8_t width = operandWidth(status);
    for (std::uint8_t i = 0; i < width; ++i) operands[i] = image.u8(cursor++);
    switch (status) {
      case 0x80: {  // rest
        RawEvent event;
        event.tick = tick;
        event.kind = RawKind::Rest;
        event.duration = operands[0];
        tick += operands[0];
        out.events.push_back(event);
        ++out.rests;
        break;
      }
      case 0x81: {  // tie: extend the preceding note
        tick += operands[0];
        ++out.ties;
        if (lastNoteIndex < out.events.size()) out.events[lastNoteIndex].duration += operands[0];
        break;
      }
      case 0x90: {  // end of track / infinite loop
        out.endTick = tick;
        if (out.loopPointTick >= 0) out.infiniteLoop = true;
        return true;
      }
      case 0x91: {
        out.loopPointTick = tick;  // the last executed 0x91 is the jump target
        break;
      }
      case 0x94: octave = operands[0]; break;
      case 0x95: ++octave; break;
      case 0x96: --octave; break;
      case 0x98: {  // repeat begin: the body plays `count` times
        LoopFrame frame;
        frame.startCursor = cursor;
        frame.remaining = std::max(0, static_cast<int>(operands[0]) - 1);
        frame.savedOctave = octave;
        const auto at = pairAtStart.find(cursor);
        frame.pairIndex = at == pairAtStart.end() ? static_cast<std::size_t>(-1) : at->second;
        frames.push_back(frame);
        break;
      }
      case 0x99: {  // repeat end
        if (frames.empty()) {
          out.malformed = true;
          return true;
        }
        LoopFrame& frame = frames.back();
        if (frame.exitOctave < 0) frame.exitOctave = octave;
        if (frame.remaining > 0) {
          --frame.remaining;
          cursor = frame.startCursor;
          octave = frame.savedOctave;  // the driver restores the octave its loop record saved
          ++out.repeats;
        } else {
          frames.pop_back();  // the driver's exit pass leaves the last pass's octave in force
        }
        break;
      }
      case 0x9A: {  // break on the last pass: jump to after the matching repeat-end
        if (!frames.empty() && frames.back().remaining == 0 &&
            frames.back().pairIndex != static_cast<std::size_t>(-1)) {
          if (frames.back().exitOctave >= 0) octave = frames.back().exitOctave;
          cursor = pairs[frames.back().pairIndex].endCursor;
          frames.pop_back();
        }
        break;
      }
      default: {
        RawEvent event;
        event.tick = tick;
        event.kind = RawKind::Control;
        event.opcode = status;
        event.operandBytes = width;
        for (std::uint8_t i = 0; i < width; ++i) event.operands[i] = operands[i];
        out.events.push_back(event);
        break;
      }
    }
  }
  if (out.endTick < tick) out.endTick = tick;
  out.malformed = out.malformed || (cursor < end);
  return true;
}

// ---------------------------------------------------------------------------------------------------
// Conversion plan: the (bank, program) pairs the sequence plays, and the percussion kits
// ---------------------------------------------------------------------------------------------------

using ProgramKey = std::pair<std::uint32_t, int>;  // (bank id, program index inside the bank)

struct PlanNote {
  int key = 0;
  int velocity = 0;
  int program = -1;  // model program (articulation index); -1 = resolve from the track state
};

struct BankUse {
  std::map<ProgramKey, int> artForProgram;  // filled after the bank is built
};

// Resolve a bank id to the real bank, or null; the default fallback is the SMD's associated bank.
const WdsBank* resolveBank(const std::map<std::uint32_t, WdsBank>& banks, std::uint32_t id,
                           std::uint32_t defaultId) {
  if (const WdsBank* bank = bankById(banks, id)) return bank;
  return bankById(banks, defaultId);
}

// The model program (articulation index) for a used (bank, program) pair. `arts` maps a pair to the
// articulation the bank builder will create, in first-use order.
int artFor(const std::map<ProgramKey, int>& arts, std::uint32_t bankId, int program) {
  const auto it = arts.find(ProgramKey{bankId, program});
  return it == arts.end() ? 0 : it->second;
}

// ---------------------------------------------------------------------------------------------------
// Model event helpers
// ---------------------------------------------------------------------------------------------------

codec::akao::Event makeControl(int tick, std::uint8_t opcode, codec::akao::Category category,
                               const char* mnemonic, std::initializer_list<int> operands) {
  codec::akao::Event event;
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
  return event;
}

// The model's VERSION_1_0 note byte for a key and a written span (the SNTp importer's encoder: pitch
// class * 11 + the largest duration-ladder index not exceeding the span).
std::uint8_t noteOpcodeFor(int key, int durationTicks) {
  // THE MODEL'S NOTE BYTE LADDER, NOT THE SOURCE'S. XG's own duration table has 19 entries, but the
  // FF7-shaped model's note byte is pitchClass * 11 + index into ITS 11-entry table
  // (`codec::akao::deltaTimeTable()`); using the source table overflowed 0x83 and put the pitch class in
  // the wrong place once clamped (measured by the FF7 conversion chain: keys 76/84/53 decoded as 5/1/6).
  const auto& table = codec::akao::deltaTimeTable();
  int durationIndex = 0;
  for (int i = 0; i < static_cast<int>(table.size()); ++i) {
    if (static_cast<int>(table[static_cast<std::size_t>(i)]) <= std::max(durationTicks, 1)) {
      durationIndex = i;
    }
  }
  const int pitchClass = ((key % 12) + 12) % 12;
  return static_cast<std::uint8_t>(std::clamp(pitchClass * 11 + durationIndex, 0, 0x83));
}

// AKAO's 16 LFO forms by family. The source's waveform table (0x800508A4) has eight shapes; forms are
// chosen by class (docs/118 §11's shape-class mapping, docs/109 §9's approach for FF9 bases).
int akaoFormForSourceWave(int wave) {
  switch (wave & 0x0F) {
    case 0x1: return 1;  // sign-flip square
    case 0x2: return 9;  // triangle
    case 0x3: return 4;  // ramp with doubling period -> square with amplitude ramp
    case 0x4:
    case 0x5: return 6;  // saw/accumulate -> sine class
    default: return 1;   // one-shot / unknown fixed shapes: square class (counted as approximation)
  }
}

// Model B4/B8 rate operand from the measured source rate law (tremolo: hz = 120 / P, P = op0 + op0^2/64)
// and the Player's own rate law `hz = 243.75 / (code * loopLength(form))`.
int rateCodeForSourceLfo(int op0, int form) {
  const double period = static_cast<double>(op0) + static_cast<double>(op0) * op0 / 64.0;
  const double hz = 120.0 / std::max(1.0, period);
  const int loopLength = form == 1 ? 2 : (form == 9 ? 16 : 39);
  const double code = 243.75 / std::max(0.1, hz * loopLength);
  return std::clamp(static_cast<int>(std::lround(code)), 1, 255);
}

// Pan LFO (0xEC/0xED) cycles at half the tremolo formula rate: measured on 207 (op0=22 -> 2.10 Hz,
// 60/P=2.03 Hz) and 216 (op0=24 -> 1.89 Hz, 60/P=1.82 Hz).
int rateCodeForSourcePanLfo(int op0, int form) {
  const double period = static_cast<double>(op0) + static_cast<double>(op0) * op0 / 64.0;
  const double hz = 60.0 / std::max(1.0, period);
  const int loopLength = form == 1 ? 2 : (form == 9 ? 16 : 40);
  const double code = 243.75 / std::max(0.1, hz * loopLength);
  return std::clamp(static_cast<int>(std::lround(code)), 1, 255);
}

// Model vibrato/tremolo/pan-LFO depth operand: the source depth byte `op` sets an internal scale
// 256/(op+1) (smaller operand = deeper), so invert it onto the model's 0..127 depth range.
int depthCodeForSourceLfo(int op) {
  const double internal = 256.0 / (static_cast<double>(std::clamp(op, 0, 255)) + 1.0);
  const double scaled = internal * 127.0 / 128.0 * 4.0;
  return std::clamp(static_cast<int>(std::lround(scaled)), 1, 127);
}

// XG 0xEB (disassembled at 0x8003DF3C) computes the per-tick depth-ramp step:
//   step = 1024 / (4 * ((op + 1) & 0xFF))   at 240 Hz
// so depth accumulates linearly from 0 to 1024 in (1024 / step) / 240 s and resets on each note-on.
// For 216 Awakening `EB 48` (op=72): step=3 -> 341 ticks = 1.42 s (oracle ramps 0.7485 s -> 2.20 s).
// Encoded as the optional second operand of 0xBD in 10 ms units (142 for EB 48).
int panLfoFadeCsForSource(int op) {
  const int denom = 4 * ((op + 1) & 0xFF);
  if (denom <= 0) return 0;
  const int step = std::max(1, 1024 / denom);
  const double seconds = (1024.0 / static_cast<double>(step)) / 240.0;
  return std::clamp(static_cast<int>(std::lround(seconds * 100.0)), 1, 255);
}

// ---------------------------------------------------------------------------------------------------
// Tempo map (for the slide conversions and the duration report)
// ---------------------------------------------------------------------------------------------------

struct TempoPoint {
  int tick = 0;
  double bpm = 120.0;
  int operand = 0;
  bool slide = false;
  int slideTicks = 0;
  int slideTarget = 0;
};

double bpmAtTick(const std::vector<TempoPoint>& tempo, int tick) {
  double bpm = tempo.empty() ? bpmForOperand(96) : tempo.front().bpm;
  for (const TempoPoint& point : tempo) {
    if (point.tick > tick) break;
    if (!point.slide) {
      bpm = point.bpm;
    } else {
      const double span = std::max(1, point.slideTicks);
      const double progress = std::clamp((static_cast<double>(tick) - point.tick) / span, 0.0, 1.0);
      bpm = point.bpm + (bpmForOperand(point.slideTarget) - point.bpm) * progress;
    }
  }
  return std::max(1.0, bpm);
}

int tickAtSeconds(const std::vector<TempoPoint>& tempo, double seconds) {
  if (tempo.empty()) return static_cast<int>(seconds * 120.0 * 48.0 / 60.0);
  double elapsed = 0.0;
  double bpm = tempo.front().bpm;
  int tick = tempo.front().tick;
  for (std::size_t i = 0; i < tempo.size(); ++i) {
    const int next = i + 1 < tempo.size() ? tempo[i + 1].tick : std::numeric_limits<int>::max();
    if (next <= tick) continue;
    const double ticksPerSecond = bpm * 48.0 / 60.0;
    const double spanSeconds = static_cast<double>(next - tick) / ticksPerSecond;
    if (elapsed + spanSeconds >= seconds) {
      return tick + static_cast<int>(std::lround((seconds - elapsed) * ticksPerSecond));
    }
    elapsed += spanSeconds;
    tick = next;
    bpm = tempo[i + 1 < tempo.size() ? i + 1 : i].bpm;
  }
  return tick + static_cast<int>(std::lround((seconds - elapsed) * bpm * 48.0 / 60.0));
}

}  // namespace

// ---------------------------------------------------------------------------------------------------
// Public surface
// ---------------------------------------------------------------------------------------------------

void XgImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

bool looksLikeXgImage(std::span<const std::uint8_t> image, std::uint32_t imageVma) noexcept {
  if (image.size() < 0x40) return false;
  try {
    const psx::Image view(image, imageVma);
    SmdHeader smd;
    bool found = false;
    if (image.size() > kSmdTextOffset + 0x30 &&
        (imageVma + kSmdTextOffset == kSmdExpectedVma || imageVma + kSmdTextOffset >= 0x80010000u)) {
      found = parseSmd(view, imageVma + kSmdTextOffset, smd);
    }
    if (!found) {
      // Fallback: a validated bank anywhere in the first 2 MB (a re-based flattening).
      const std::uint32_t limit = static_cast<std::uint32_t>(std::min<std::size_t>(image.size(), 0x200000));
      for (std::uint32_t offset = 0; offset + 4 <= limit; ++offset) {
        if (image[offset] != 's' || image[offset + 1] != 'm' || image[offset + 2] != 'd' ||
            image[offset + 3] != 's') {
          continue;
        }
        if (parseSmd(view, imageVma + offset, smd)) {
          found = true;
          break;
        }
      }
    }
    if (!found) return false;
    // At least one real WDS bank (the driver's bank-251 template does not count).
    const std::uint32_t limit = static_cast<std::uint32_t>(std::min<std::size_t>(image.size(), 0x200000));
    for (std::uint32_t offset = 0; offset + 0x30 <= limit; offset += 4) {
      const bool wds = image[offset] == 'w' && image[offset + 1] == 'd' && image[offset + 2] == 's' &&
                       image[offset + 3] == ' ';
      const bool dwds = image[offset] == 'd' && image[offset + 1] == 'w' && image[offset + 2] == 'd' &&
                        image[offset + 3] == 's';
      if (!wds && !dwds) {
        continue;
      }
      WdsBank bank;
      if (parseWds(view, imageVma + offset, bank) && (bank.dwds || bank.id != kTemplateBankId)) return true;
    }
  } catch (...) {
    return false;
  }
  return false;
}

std::string xgGameId(std::span<const std::uint8_t> image, std::uint32_t imageVma) noexcept {
  return looksLikeXgImage(image, imageVma) ? std::string("xgpsx") : std::string();
}

// FFT's `dwds` bank is the family's other member (the engine Square also used for Xenogears; the
// sequence language and dispatch table are the same). The bank variant is the structural game id.
std::string smdGameId(std::span<const std::uint8_t> image, std::uint32_t imageVma) noexcept {
  if (!looksLikeXgImage(image, imageVma)) return std::string();
  try {
    const psx::Image view(image, imageVma);
    const std::uint32_t limit = static_cast<std::uint32_t>(std::min<std::size_t>(image.size(), 0x200000));
    for (std::uint32_t offset = 0; offset + 0x30 <= limit; offset += 4) {
      if (image[offset] != 'd' || image[offset + 1] != 'w' || image[offset + 2] != 'd' ||
          image[offset + 3] != 's') {
        continue;
      }
      WdsBank bank;
      if (parseWds(view, imageVma + offset, bank) && bank.dwds) return std::string("fftpsx");
    }
  } catch (...) {
  }
  return std::string("xgpsx");
}

std::string xgInternalTitle(std::span<const std::uint8_t> image, std::uint32_t imageVma) noexcept {
  if (image.size() < 0x40) return {};
  try {
    const psx::Image view(image, imageVma);
    SmdHeader smd;
    if (parseSmd(view, imageVma + kSmdTextOffset, smd)) return smd.title;
    const std::uint32_t limit = static_cast<std::uint32_t>(std::min<std::size_t>(image.size(), 0x200000));
    for (std::uint32_t offset = 0; offset + 4 <= limit; ++offset) {
      if (image[offset] == 's' && image[offset + 1] == 'm' && image[offset + 2] == 'd' &&
          image[offset + 3] == 's' && parseSmd(view, imageVma + offset, smd)) {
        return smd.title;
      }
    }
  } catch (...) {
  }
  return {};
}

namespace {

// THE STANDARD PSX PRESET'S 32 REGISTER WORDS, in the order the table stores them (the same order the
// driver writes 0x1F801DC0..0x1F801DFE). `ReverbPreset` keeps the name pointer first, so the words are
// listed field by field rather than memcpy'd.
std::array<std::uint16_t, 32> presetWords(const chip::spu::ReverbPreset& preset) {
  return {preset.dAPF1,   preset.dAPF2,   preset.vIIR,    preset.vCOMB1,  preset.vCOMB2,
          preset.vCOMB3,  preset.vCOMB4,  preset.vWALL,   preset.vAPF1,   preset.vAPF2,
          preset.mLSAME,  preset.mRSAME,  preset.mLCOMB1, preset.mRCOMB1, preset.mLCOMB2,
          preset.mRCOMB2, preset.dLSAME,  preset.dRSAME,  preset.mLDIFF,  preset.mRDIFF,
          preset.mLCOMB3, preset.mRCOMB3, preset.mLCOMB4, preset.mRCOMB4, preset.dLDIFF,
          preset.dRDIFF,  preset.mLAPF1,  preset.mRAPF1,  preset.mLAPF2,  preset.mRAPF2,
          preset.vLIN,    preset.vRIN};
}

// A room preset has no AKAO index of its own (the model's 0 is "none"), so — exactly as the Sony host
// mapping does — it lands on the smallest AKAO room rather than leaving the song dry.
int akaoTypeForPresetIndex(std::size_t index) noexcept {
  if (index == 0) return 1;  // Room -> Studio Small
  return static_cast<int>(index);  // Studio Small..Half Echo are AKAO templates 1..6 by name
}

}  // namespace

std::vector<int> xgSourceNoteKeys(std::span<const std::uint8_t> imageBytes,
                                    std::uint32_t imageVma) {
  std::vector<int> keys;
  if (imageBytes.empty()) return keys;
  const psx::Image image(imageBytes, imageVma);
  SmdHeader smd;
  bool found = imageBytes.size() > kSmdTextOffset + 0x30 &&
               parseSmd(image, imageVma + kSmdTextOffset, smd);
  if (!found) {
    const std::uint32_t limit =
        static_cast<std::uint32_t>(std::min<std::size_t>(imageBytes.size(), 0x200000));
    for (std::uint32_t offset = 0; offset + 4 <= limit && !found; ++offset) {
      if (imageBytes[offset] == 's' && imageBytes[offset + 1] == 'm' && imageBytes[offset + 2] == 'd' &&
          imageBytes[offset + 3] == 's' && parseSmd(image, imageVma + offset, smd)) {
        found = true;
      }
    }
  }
  if (!found) return keys;
  for (std::uint8_t ti = 0; ti < smd.trackCount; ++ti) {
    RawTrack track;
    const std::uint32_t start = smd.vma + smd.trackOffsets[ti];
    const std::uint32_t end = smd.vma + smd.length;  // streams are not delimited by the next pointer
    if (!image.contains(start, end - start) || !walkTrack(image, start, end, track)) break;
    for (const RawEvent& event : track.events) {
      if (event.kind == RawKind::Note) keys.push_back(event.key);
    }
  }
  return keys;
}

XgReverbProfile xgReverbProfile(std::span<const std::uint8_t> image) noexcept {
  XgReverbProfile profile;
  if (image.size() < 64) return profile;
  // THE IMAGE CARRIES THE STANDARD SEVEN-PRESET TABLE (Room, Studio Small/Medium/Large, Hall, Space
  // Echo, Half Echo), the same bytes AKAO's driver ships — so scanning for one preset block cannot name
  // the active one. What the driver's INIT writes is the measured fact: a PSF-SPU-Player register trace
  // of 103 shows the 32 words written to 0x1F801DC0..0x1F801DFE are exactly the table's Studio Large
  // entry, and docs/118 §7.7 established that this init block is identical in all 46 images. This
  // driver revision therefore maps to AKAO template 3; `found` says the standard table is present at
  // all, so a future variant without it is reported rather than silently inheriting the mapping.
  constexpr std::size_t kPresetCount = chip::spu::kReverbPresetCount;
  bool found[kPresetCount] = {};
  int foundCount = 0;
  for (std::size_t table = 0; table < chip::spu::kReverbPresetCount; ++table) {
    const std::array<std::uint16_t, 32> words = presetWords(chip::spu::kReverbPresets[table]);
    for (std::size_t offset = 0; offset + 64 <= image.size(); offset += 2) {
      if (image[offset] != (words[0] & 0xFF) || image[offset + 1] != (words[0] >> 8)) continue;
      bool match = true;
      for (std::size_t i = 1; i < words.size(); ++i) {
        if (image[offset + i * 2] != (words[i] & 0xFF) ||
            image[offset + i * 2 + 1] != (words[i] >> 8)) {
          match = false;
          break;
        }
      }
      if (match) {
        found[table] = true;
        ++foundCount;
        break;
      }
    }
  }
  if (foundCount == static_cast<int>(kPresetCount)) {
    profile.found = true;
    // The measured active entry for this driver revision (see above).
    constexpr std::size_t kActivePreset = 3;  // Studio Large
    profile.presetName = chip::spu::kReverbPresets[kActivePreset].name;
    profile.akaoType = akaoTypeForPresetIndex(kActivePreset);
  }
  return profile;
}

base::Result<XgImport> importXg(std::span<const std::uint8_t> imageBytes, std::uint32_t imageVma,
                                const XgImportOptions& options) {
  XgImport out;
  // The two options are accepted for the plugin contract and deliberately not used: the measured corpus
  // needs at most 25 tracks (the model's ceiling is 32), so nothing is merged, and the converted timeline
  // is the song's own control flow rather than a tag-clamped span. Recorded here so the contract and the
  // behaviour cannot silently disagree.
  (void)options;
  if (imageBytes.empty()) {
    return base::Result<XgImport>{XgImport{}, Error{Code::TooSmall, "empty image", 0}};
  }
  const psx::Image image(imageBytes, imageVma);

  // ---- the SMD sequence bank ---------------------------------------------------------------------
  SmdHeader smd;
  bool found = false;
  if (imageBytes.size() > kSmdTextOffset + 0x30) {
    found = parseSmd(image, imageVma + kSmdTextOffset, smd);
  }
  if (!found) {
    const std::uint32_t limit = static_cast<std::uint32_t>(std::min<std::size_t>(imageBytes.size(), 0x200000));
    for (std::uint32_t offset = 0; offset + 4 <= limit; ++offset) {
      if (imageBytes[offset] != 's' || imageBytes[offset + 1] != 'm' || imageBytes[offset + 2] != 'd' ||
          imageBytes[offset + 3] != 's') {
        continue;
      }
      if (parseSmd(image, imageVma + offset, smd)) {
        found = true;
        break;
      }
    }
  }
  if (!found) {
    return base::Result<XgImport>{XgImport{},
                                  Error{Code::NoSequence,
                                        "no valid 'smds' sequence bank in the image (Xenogears SMD/WDS)", 0}};
  }
  out.family = "square-smds";

  // ---- the WDS sample banks (the driver's own template bank 251 is not a song bank) --------------
  std::map<std::uint32_t, WdsBank> banks;
  std::optional<WdsBank> templateBank;  // driver's built-in bank 251 (0x80050940): 48-byte 50% square wave
  int templateBanks = 0;
  bool fftFamily = false;
  const std::uint32_t scanLimit =
      static_cast<std::uint32_t>(std::min<std::size_t>(imageBytes.size(), 0x200000));
  for (std::uint32_t offset = 0; offset + 0x30 <= scanLimit; offset += 4) {
    const bool wds = imageBytes[offset] == 'w' && imageBytes[offset + 1] == 'd' &&
                     imageBytes[offset + 2] == 's' && imageBytes[offset + 3] == ' ';
    const bool dwds = imageBytes[offset] == 'd' && imageBytes[offset + 1] == 'w' &&
                      imageBytes[offset + 2] == 'd' && imageBytes[offset + 3] == 's';
    if (!wds && !dwds) {
      continue;
    }
    WdsBank bank;
    if (!parseWds(image, imageVma + offset, bank)) continue;
    if (bank.dwds) fftFamily = true;
    if (!bank.dwds && bank.id == kTemplateBankId) {
      ++templateBanks;
      if (!templateBank.has_value()) templateBank = std::move(bank);
      continue;
    }
    if (banks.count(bank.id) == 0) banks.emplace(bank.id, std::move(bank));
  }
  if (banks.empty()) {
    return base::Result<XgImport>{
        XgImport{}, Error{Code::NoSequence, "the image carries an SMD bank but no valid WDS sample bank", 0}};
  }
  out.stats.banksDecoded = static_cast<int>(banks.size());
  // The game id is the bank variant: FFT's `dwds`, Xenogears' `wds ` (same sequence engine).
  out.game = fftFamily ? "fftpsx" : "xgpsx";

  // The SMD's associated bank id is the per-track default; it must name a real bank (all 46 corpus
  // files satisfy this), otherwise the first bank is the fallback and the divergence is reported.
  std::uint32_t defaultBankId = smd.associatedBank;
  if (banks.count(defaultBankId) == 0) {
    defaultBankId = banks.begin()->first;
    out.stats.note("bank: SMD header names bank " + std::to_string(smd.associatedBank) +
                   " but no such WDS bank is embedded; using bank " + std::to_string(defaultBankId));
  }

  // ---- the percussion kit (5-byte records; count at +0x15, pointer at +0x20) ---------------------
  PercussionTable percussion;
  if (smd.percussionCount > 0) {
    percussion.vma = smd.vma + smd.percussionPtr;
    percussion.count = smd.percussionCount;
    if (!image.contains(percussion.vma, static_cast<std::size_t>(percussion.count) * 5u)) {
      out.stats.note("percussion: the kit pointer/count run past the bank; the kit is ignored");
      percussion.count = 0;
    } else {
      for (std::uint8_t i = 0; i < percussion.count; ++i) {
        const std::uint32_t at = percussion.vma + 5u * i;
        PercussionTable::Record record;
        record.note = image.u8(at + 0);
        record.instrument = image.u8(at + 1);
        record.pitchKey = image.u8(at + 2);
        record.volumeByte = image.u8(at + 3);
        record.pan = image.u8(at + 4);
        percussion.records.push_back(record);
      }
      out.stats.note("percussion: " + std::to_string(percussion.count) +
                     "-record kit decoded (record = note, instrument, pitch key, level, pan; the driver "
                     "keys the kit by the record's NOTE byte and writes record+4 to the track pan; the "
                     "note's status byte stays its velocity, and record+3 is unread)");
    }
  }

  // ---- walk every track in execution order (finite repeats unrolled) ------------------------------
  const std::uint8_t trackCount = smd.trackCount;
  std::vector<RawTrack> tracks(trackCount);
  out.stats.sourceTracks = trackCount;
  for (std::uint8_t i = 0; i < trackCount; ++i) {
    const std::uint32_t start = smd.vma + smd.trackOffsets[i];
    // A track stream is NOT delimited by the next track pointer: in the driver-variant documents
    // (901/903/904) track 8's start lands inside track 7's stream because the streams share code/data
    // regions. The only bound the driver itself has is the SMD bank's declared length, and the stream
    // ends at its own 0x90 (docs/118 §13 U-1).
    const std::uint32_t end = smd.vma + smd.length;
    if (end <= start || !image.contains(start, end - start)) {
      return base::Result<XgImport>{
          XgImport{}, Error{Code::TrackOutOfRange,
                            "track " + std::to_string(i) + " does not lie inside the SMD bank", start}};
    }
    if (!walkTrack(image, start, end, tracks[i]) || tracks[i].malformed) {
      return base::Result<XgImport>{
          XgImport{}, Error{Code::TrackOutOfRange,
                            "track " + std::to_string(i) + " does not decode to a terminating 0x90 within "
                            "its own span", start}};
    }
    out.stats.sourceEvents += static_cast<int>(tracks[i].events.size());
    out.stats.unrolledRepeats += tracks[i].repeats;
  }

  // ---- the global tempo map and time signatures (tempo is sequence state, not per track) ---------
  std::vector<TempoPoint> tempo;
  std::vector<std::pair<int, std::pair<int, int>>> timesigs;
  double currentBpm = bpmForOperand(96);
  for (const RawTrack& track : tracks) {
    for (const RawEvent& event : track.events) {
      if (event.kind != RawKind::Control) continue;
      switch (event.opcode) {
        case 0xA0: {
          currentBpm = bpmForOperand(event.operands[0]);
          TempoPoint point;
          point.tick = event.tick;
          point.bpm = currentBpm;
          point.operand = event.operands[0];
          tempo.push_back(point);
          break;
        }
        case 0xA1: {  // relative tempo: signed operand in tempo units
          const int delta = static_cast<std::int8_t>(event.operands[0]);
          currentBpm = std::max(1.0, currentBpm + static_cast<double>(delta) * 1.2236);
          TempoPoint point;
          point.tick = event.tick;
          point.bpm = currentBpm;
          point.operand = static_cast<int>(std::lround(currentBpm * kMusicalTickBaseSamples / kTicksPerSecondBase));
          tempo.push_back(point);
          break;
        }
        case 0xA2: {  // tempo slide: duration (ticks), target operand
          TempoPoint point;
          point.tick = event.tick;
          point.bpm = currentBpm;
          point.operand = 0;
          point.slide = true;
          point.slideTicks = std::max(1, static_cast<int>(event.operands[0]));
          point.slideTarget = event.operands[1];
          tempo.push_back(point);
          break;
        }
        case 0x97:
          timesigs.emplace_back(event.tick,
                                std::pair<int, int>{event.operands[0], event.operands[1]});
          break;
        default:
          break;
      }
    }
  }
  if (tempo.empty()) {
    TempoPoint point;
    point.tick = 0;
    point.bpm = bpmForOperand(96);
    point.operand = 96;
    tempo.push_back(point);
  }
  std::stable_sort(tempo.begin(), tempo.end(),
                   [](const TempoPoint& a, const TempoPoint& b) { return a.tick < b.tick; });
  std::stable_sort(timesigs.begin(), timesigs.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });
  std::int32_t totalTicks = 0;
  for (const RawTrack& track : tracks) totalTicks = std::max(totalTicks, track.endTick);

  // ---- which (bank, program) pairs the song actually plays ---------------------------------------
  // The driver's loaded-bank list has the shared bank 38 FIRST (registered from 0x800B0000 before the
  // song bank), so a failed 0xFE lookup falls back to the shared bank, not to the song's default bank.
  // Some PSF containers omit the shared bank's bytes; recover its instruments by fingerprinting the
  // duplicate sample bodies in the embedded banks (see sharedBank38Fingerprints above).
  std::map<int, ProgramKey> sharedAlias;  // shared-bank program -> embedded (bank, program)
  if (banks.count(kSharedBankId) == 0) {
    const auto& fingerprints = sharedBank38Fingerprints();
    for (const auto& [bankId, bank] : banks) {
      for (std::size_t i = 0; i < bank.instruments.size(); ++i) {
        const SampleSpan span = instrumentSampleSpan(image, bank, i);
        if (span.bytes == 0) continue;
        const WdsInstrument& ins = bank.instruments[i];
        const std::uint64_t hash = fnv1a64(image, image.baseVma() + span.imageOffset, span.bytes);
        for (int p = 0; p < static_cast<int>(fingerprints.size()); ++p) {
          if (sharedAlias.count(p) != 0) continue;
          const SharedBankFingerprint& want = fingerprints[static_cast<std::size_t>(p)];
          if (span.bytes == want.sampleBytes && ins.loopUnits == want.loopUnits &&
              ins.fineTune == want.fineTune &&
              static_cast<std::uint8_t>(ins.semitoneTune) == want.semitoneTune &&
              ins.rateWord == want.rateWord && ins.modeWord == want.modeWord &&
              hash == want.sampleHash) {
            sharedAlias.emplace(p, ProgramKey{bankId, static_cast<int>(i)});
          }
        }
      }
    }
  }
  const auto resolveProgramKey = [&](std::uint32_t requestedBank, int program) -> ProgramKey {
    const auto requested = banks.find(requestedBank);
    if (requested != banks.end()) {
      const int n = static_cast<int>(requested->second.instruments.size());
      if (program >= 0 && program < n) return ProgramKey{requestedBank, program};
      const auto shared = banks.find(kSharedBankId);
      if (shared != banks.end() && !shared->second.instruments.empty()) {
        return ProgramKey{kSharedBankId,
                          std::clamp(program, 0, static_cast<int>(shared->second.instruments.size()) - 1)};
      }
      return ProgramKey{requestedBank, std::clamp(program, 0, std::max(0, n - 1))};
    }
    // Verified against Xenogears Disc 1 (LBA 108754) & Disc 2 (LBA 173066): retail `bank 0 program 2`
    // is the 48-byte 50%-duty square wave (unityKey=80, fine=238, loop=0x20, adsr=00ff7f0431037f00),
    // which is byte-identical to the driver's resident built-in `bank 251 program 0` at 0x80050940
    // (registered FIRST at the head of bank list 0x80069558 by 0x8003F6E8, present in 46/46 PSFs).
    if (requestedBank == 0 && program == 2 && templateBank.has_value() &&
        !templateBank->instruments.empty()) {
      if (banks.count(kTemplateBankId) == 0) {
        banks.emplace(kTemplateBankId, *templateBank);
      }
      return ProgramKey{kTemplateBankId, 0};
    }
    const auto shared = banks.find(kSharedBankId);
    if (shared != banks.end() && !shared->second.instruments.empty()) {
      return ProgramKey{kSharedBankId,
                        std::clamp(program, 0, static_cast<int>(shared->second.instruments.size()) - 1)};
    }
    const auto alias = sharedAlias.find(program);
    if (alias != sharedAlias.end()) return ProgramKey{kSharedBankId, program};
    const WdsBank& fallback = banks.at(defaultBankId);
    return ProgramKey{defaultBankId,
                      std::clamp(program, 0, static_cast<int>(fallback.instruments.size()) - 1)};
  };
  const auto actualProgramKey = [&](const ProgramKey& key) -> ProgramKey {
    if (banks.count(key.first) != 0) return key;
    const auto alias = sharedAlias.find(key.second);
    return alias != sharedAlias.end() ? alias->second : key;
  };
  std::vector<ProgramKey> programOrder;
  std::map<ProgramKey, int> programIndex;
  const auto addProgram = [&](std::uint32_t bankId, int program) {
    const ProgramKey key = resolveProgramKey(bankId, program);
    if (programIndex.count(key) != 0) return;
    const int index = static_cast<int>(programOrder.size());
    programIndex.emplace(key, index);
    programOrder.push_back(key);
  };
  for (const RawTrack& track : tracks) {
    std::uint32_t bankId = defaultBankId;
    int program = 0;
    bool percussionOn = false;
    for (const RawEvent& event : track.events) {
      if (event.kind == RawKind::Note) {
        if (percussionOn && !percussion.records.empty()) {
          // THE NOTE KEY SELECTS THE KIT RECORD WHOSE NOTE BYTE IT EQUALS: the driver's loader (0x8003B0AC)
          // writes `runtime_table[record.note]` and the percussion note-on (0x8003CC84) reads
          // `runtime_table[key]`. The clamped ordinal read here was the bug: every kit hit folded onto the
          // last record, so one instrument sounded for all drums (119: all 749 notes = bank 38 program 10).
          const PercussionTable::Record* record = percussionRecordFor(percussion, event.key);
          // A key with no record indexes the zeroed runtime slot: instrument 0, pitch key 0, pan 0.
          // The note-on still calls the instrument loader with index 0 (0x8003CC84 -> 0x8003E5BC), so
          // the program it selects is bank program 0, not "no program".
          const int instrument = record == nullptr ? 0 : record->instrument;
          addProgram(bankId, instrument);
        } else {
          addProgram(bankId, program);
        }
        continue;
      }
      if (event.kind != RawKind::Control) continue;
      switch (event.opcode) {
        case 0xAC: {
          const WdsBank* bank = bankById(banks, bankId);
          if (bank == nullptr || event.operands[0] < bank->instruments.size()) {
            program = event.operands[0];
          }
          break;
        }
        case 0xFE: bankId = event.operands[0]; break;
        case 0xFC:
          bankId = event.operands[0];
          program = event.operands[1];
          break;
        case 0xAE: percussionOn = true; break;
        case 0xAF: percussionOn = false; break;
        default: break;
      }
    }
  }
  if (programOrder.empty()) programOrder.push_back(ProgramKey{defaultBankId, 0});
  for (const ProgramKey& key : programOrder) addProgram(key.first, key.second);

  // ---- build the synthesised AkaoBank ------------------------------------------------------------
  std::vector<psx::PsxSampleSpec> sampleSpecs;
  std::map<std::pair<std::uint32_t, std::uint32_t>, int> sampleIndex;  // (bank vma, body units) -> spec
  std::vector<psx::PsxArtSpec> artSpecs;
  std::vector<XgSampleOrigin> origins;
  int sampleBytesTotal = 0;
  for (const ProgramKey& key : programOrder) {
    const ProgramKey actual = actualProgramKey(key);
    const WdsBank& bank = banks.at(actual.first);
    const int program = std::clamp(actual.second, 0, static_cast<int>(bank.instruments.size()) - 1);
    const WdsInstrument& instrument = bank.instruments[static_cast<std::size_t>(program)];
    const SampleSpan span = instrumentSampleSpan(image, bank, static_cast<std::size_t>(program));
    int specIndex = -1;
    const int artNumber = static_cast<int>(artSpecs.size());
    if (span.bytes != 0) {
      const auto sampleKey = std::make_pair(bank.vma, instrument.bodyUnits);
      const auto existing = sampleIndex.find(sampleKey);
      if (existing != sampleIndex.end()) {
        specIndex = existing->second;
      } else {
        psx::PsxSampleSpec spec;
        spec.imageOffset = span.imageOffset;
        spec.bytes = span.bytes;
        spec.loopOffset = span.loopOffset;
        spec.loops = span.loops;
        spec.sourceIndex = program;
        specIndex = static_cast<int>(sampleSpecs.size());
        sampleSpecs.push_back(spec);
        sampleIndex.emplace(sampleKey, specIndex);
        sampleBytesTotal += static_cast<int>(span.bytes) * (bank.vma == banks.begin()->second.vma ? 1 : 1);
      }
    }
    psx::PsxArtSpec art;
    art.sampleIndex = specIndex;
    art.adsr1 = instrument.adsr1;
    // XG KEY-OFF FORCES ADSR2 = (old & 0xFFC0) | 6 on every released voice (0x8003EB5C): release mode
    // bit5 cleared (linear) and release rate 6. The WDS record's own Rr/Rm never survives a key-off; bake
    // the forced release into the articulation so every Player note-off rings exactly as the driver's
    // (Awakening's track-21 triangle sample is the audible case: record Rr=10 exp → forced Rr=6 linear).
    art.adsr2 = static_cast<std::uint16_t>((instrument.adsr2 & 0xFFC0u) | 6u);
    art.unityKey = 0x3C - static_cast<int>(instrument.semitoneTune);
    art.fineTuneCents = static_cast<double>(instrument.fineTune) * 100.0 / 256.0;
    art.label = "bank " + std::to_string(key.first) + " program " + std::to_string(key.second);
    artSpecs.push_back(art);

    XgSampleOrigin origin;
    origin.bankId = static_cast<int>(bank.id);
    origin.program = program;
    origin.sampleIndex = specIndex;
    origin.sourceOffset = instrument.bodyUnits * (bank.dwds ? 1u : 8u);
    origin.bytes = span.bytes;
    origin.loopOffset = span.loopOffset;
    origin.loops = span.loops;
    origin.unityKey = art.unityKey;
    origin.fineTuneCents = art.fineTuneCents;
    origin.adsr1 = instrument.adsr1;
    origin.adsr2 = instrument.adsr2;
    origins.push_back(origin);

    XgInstrumentRow row;
    row.id = artNumber;
    row.bankId = static_cast<int>(key.first);
    row.program = key.second;
    row.label = art.label;
    out.instrumentRows.push_back(std::move(row));
  }
  const psx::PsxBankBuild built = psx::buildPsxBank(image, sampleSpecs, artSpecs);
  out.bank = built.bank;
  out.samples = std::move(origins);
  out.stats.programs = static_cast<int>(artSpecs.size());
  out.stats.samples = static_cast<int>(sampleSpecs.size());
  out.stats.sampleBytes = sampleBytesTotal;
  out.hasBank = !out.bank.articulations.empty();
  // The SOURCE instrument list (the shape the instrument tab and the mapping modal read): one row per
  // (bank, program) the song plays, named by both identities.
  out.programArtIds.clear();
  out.programArtIds.reserve(programOrder.size());
  for (std::size_t i = 0; i < programOrder.size(); ++i) out.programArtIds.push_back(static_cast<int>(i));
  for (std::size_t i = 0; i < programOrder.size(); ++i) {
    codec::akao::SourceInstrument instrument;
    instrument.row = 100 + static_cast<int>(i);
    instrument.program = static_cast<int>(i);
    instrument.directArt = static_cast<int>(i);
    instrument.label = out.instrumentRows[i].label;
    out.sourceInstruments.instruments.push_back(std::move(instrument));
  }
  out.sourceInstruments.hasInstrumentSet = !out.sourceInstruments.instruments.empty();
  if (!percussion.records.empty()) {
    for (std::size_t i = 0; i < percussion.records.size(); ++i) {
      const PercussionTable::Record& record = percussion.records[i];
      const auto it = programIndex.find(resolveProgramKey(defaultBankId, record.instrument));
      codec::akao::SourceDrumRecord drum;
      // THE KEY THE SEQUENCE WRITES TO PLAY THIS PIECE — the record's own note byte, matched against the
      // note KEY by the driver (not a position in the table, and not its index in this vector).
      drum.key = static_cast<int>(record.note);
      drum.art = it == programIndex.end() ? -1 : static_cast<int>(it->second);
      drum.relUnity = record.pitchKey;
      // The driver reads record+4 as the track PAN (0x8003CCD4 -> T+0x74) and never reads record+3.
      // There is therefore no per-record attenuation: 0 is the SourceDrumRecord unity value.
      drum.attenuation = 0;
      drum.panReverb = record.pan & 0x7F;
      out.sourceInstruments.drums.push_back(drum);
    }
    out.sourceInstruments.hasDrumKit = true;
    codec::akao::SourceInstrument kit;
    kit.row = 300;
    kit.program = -1;
    kit.drumKit = true;
    kit.label = "Drum kit (" + std::to_string(percussion.records.size()) + " records)";
    out.sourceInstruments.instruments.push_back(std::move(kit));
  }
  out.bankLabel = bankLabelText(banks, banks.count(kSharedBankId) != 0 &&
                                          programIndex.count(ProgramKey{kSharedBankId, 0}) != 0,
                                fftFamily);
  out.stats.instrumentsPerBank = 0;

  // ---- convert every track ----------------------------------------------------------------------
  std::map<std::uint8_t, int> unknownOpcodeCounts;
  int percussionKitsUsed = 0;
  // WHICH BAKED PROGRAMS THE KIT NOTES SELECTED (distinct arts). The defect this counts: reading the kit as
  // a position table made every drum select the LAST record, so this stayed 1 for every kit song (119 has
  // 4 records and must select 4 distinct programs; it reported 1 before the 2026-11-13 fix).
  std::vector<int> percussionArtsSeen;
  for (std::uint8_t ti = 0; ti < trackCount; ++ti) {
    const RawTrack& raw = tracks[ti];
    codec::akao::Track modelTrack;
    modelTrack.offset = smd.offset + smd.trackOffsets[ti];
    std::vector<codec::akao::Event> events;
    int eventOrder = 0;
    std::uint32_t bankId = defaultBankId;
    int program = 0;
    bool percussionOn = false;
    bool reverb = false;
    bool slur = false;
    int volume = 127;
    int expression = 127;
    int pan = 64;
    int bendUnits = 0;  // 1/256 semitone
    int noiseClock = -1;
    int pitchLfoDepth = 0;
    int volumeLfoDepth = 0;
    int panLfoDepth = 0;
    int panLfoFade = 0;  // 10 ms units for 0xBD's optional second operand
    int vibratoForm = 1;
    int tremoloForm = 1;
    // Default pan LFO shape is smooth bipolar sine (LFO_FORM_07), not the 2-step bipolar pulse
    // (LFO_FORM_01); oracle voice 6 on 216 Awakening sweeps smoothly across stereo L/R (~1.89 Hz).
    int panLfoForm = 7;
    bool vibratoArmed = false;
    bool tremoloArmed = false;
    bool panLfoArmed = false;
    bool panLfoHasAmplitude = false;
    int lastArt = -1;
    // XG 0xD6 (SLIDETOKEY) is a track STATE, not a one-shot: while it is armed every new note starts
    // at the previous note's key and glides to the new key over the operand's tick count (the note
    // still key-ons; oracle 216 Awakening track 13 shows key 53 -> key 40 as PITCH 2733 -> 1878 ->
    // 1290, exactly two glide steps for `D6 02`). Carry it as the model's absolute pitch offset
    // (0xC0) plus a per-note relative glide (0xA4); the offset is cleared when `D6 00` disarms it.
    bool keySlideOn = false;
    int keySlideTicks = 0;
    int previousKey = -1;
    int globalTranspose = 0;

    const auto pushScene = [&](codec::akao::Event event) {
      event.tick = std::max(0, event.tick);
      events.push_back(event);
      ++eventOrder;
    };
    // THE SOURCE'S CHANNEL-VOLUME SLIDES/RAMPS LIVE ON T+0x78 (the mixer's volume high halfword), NOT on
    // the per-note velocity state (T+0x76). The model's 0xA9 ExpressionFade changes 0xA8 Expression, which
    // is the track's velocity/expression multiplier; using it for a 0xE2/0xF8 slide left 0xA3 stale and
    // multiplied the ramp by the note velocity at the end (e.g. a volume-39 track with velocity 100 sliding
    // to 36 ended at 39*36 instead of 36*100). Emit the source ramp as tick-stepped 0xA3 Volume events,
    // preserving 0xA3/0xA8 independence.
    //
    // THE RAMP IS ADVANCED ONLY UP TO THE NEXT SOURCE EVENT. Awakening's track 2 emits four 0xE2 slides
    // 192 ticks apart, each with a 192-frame (432-tick) duration: the driver's handler REPLACES the step
    // state at every new slide, so eagerly writing all 432 future steps would let an older slide's tail
    // overwrite the newer slide after its tick. Generating steps just before the next event means a later
    // 0xE0/0xE1/0xE2/0xF8 simply replaces the ramp state; no stale future events exist to retract.
    struct VolumeRampState {
      bool active = false;
      int startTick = 0;
      int lengthTicks = 0;
      int from = 0;
      int to = 0;
      int steps = 0;
      int nextStep = 1;
    };
    VolumeRampState volumeRamp;
    const auto rampStepTick = [&](int k) {
      return volumeRamp.startTick + (volumeRamp.lengthTicks * k) / volumeRamp.steps;
    };
    const auto advanceVolumeRampTo = [&](int tick) {
      if (!volumeRamp.active) return;
      while (volumeRamp.nextStep <= volumeRamp.steps &&
             rampStepTick(volumeRamp.nextStep) < tick) {
        const int k = volumeRamp.nextStep++;
        const int value = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(volumeRamp.from) +
                                         static_cast<double>(volumeRamp.to - volumeRamp.from) * k /
                                             volumeRamp.steps)),
            0, 127);
        volume = value;
        pushScene(makeControl(rampStepTick(k), 0xA3, codec::akao::Category::Control, "Volume",
                              {value}));
      }
      if (volumeRamp.nextStep > volumeRamp.steps) volumeRamp.active = false;
    };
    const auto startVolumeRamp = [&](int atTick, int from, int to, int lengthTicks) {
      if (lengthTicks <= 0 || from == to) {
        volumeRamp.active = false;
        return;
      }
      volumeRamp.active = true;
      volumeRamp.startTick = atTick;
      volumeRamp.lengthTicks = lengthTicks;
      volumeRamp.from = from;
      volumeRamp.to = to;
      volumeRamp.steps = std::clamp(lengthTicks, 1, 512);
      volumeRamp.nextStep = 1;
    };
    const auto bpmHere = [&](int tick) { return bpmAtTick(tempo, tick); };

    for (const RawEvent& event : raw.events) {
      const int tick = event.tick;
      advanceVolumeRampTo(tick);
      if (event.kind == RawKind::Rest) {
        ++out.stats.rests;
        continue;
      }
      if (event.kind == RawKind::Note) {
        ++out.stats.notes;
        const int sourceKey = event.key;  // the key the track state carries for 0xD6 (not a kit pitch key)
        int art = -1;
        int key = event.key;
        int velocity = event.velocity;
        if (percussionOn && !percussion.records.empty()) {
          // THE NOTE KEY IS THE KIT SELECTOR, matched against the record's note byte. A key the kit has no
          // record for reads the driver's ZEROED runtime slot (instrument 0, pitch key 0, pan 0). The
          // note still keeps its status-byte velocity and selects bank program 0; the slot has no velocity
          // field (T+0x76 is untouched by 0x8003CC84), so the old "silent key-on" was a misread of the
          // kit's varying byte 4 as volume.
          const PercussionTable::Record* record = percussionRecordFor(percussion, event.key);
          if (record == nullptr) {
            ++out.stats.percussionUnmatched;
            ++out.stats.percussionNotes;
            key = 0;
            const auto it = programIndex.find(resolveProgramKey(bankId, 0));
            art = it == programIndex.end()
                      ? 0
                      : static_cast<int>(std::distance(
                            programOrder.begin(),
                            std::find(programOrder.begin(), programOrder.end(), it->first)));
            if (pan != 0) {
              pan = 0;
              pushScene(makeControl(tick, 0xAA, codec::akao::Category::Control, "Pan", {pan}));
              ++out.stats.panEvents;
            }
          } else {
            const auto it = programIndex.find(resolveProgramKey(bankId, record->instrument));
            art = it == programIndex.end()
                      ? 0
                      : static_cast<int>(std::distance(
                            programOrder.begin(),
                            std::find(programOrder.begin(), programOrder.end(), it->first)));
            key = static_cast<int>(record->pitchKey);
            // The driver's percussion note-on writes record+4 to the PAN field (0x8003CCD4); the note's
            // own status byte remains its velocity at T+0x76. (The old code used record+4 as velocity.)
            if (record->pan != pan) {
              pan = static_cast<int>(record->pan);
              pushScene(makeControl(tick, 0xAA, codec::akao::Category::Control, "Pan", {pan}));
              ++out.stats.panEvents;
            }
            ++out.stats.percussionNotes;
            if (std::find(percussionArtsSeen.begin(), percussionArtsSeen.end(), art) ==
                percussionArtsSeen.end()) {
              percussionArtsSeen.push_back(art);
            }
          }
        } else {
          const auto it = programIndex.find(resolveProgramKey(bankId, std::clamp(program, 0, 255)));
          art = it == programIndex.end() ? 0 : static_cast<int>(std::distance(
                                                    programOrder.begin(),
                                                    std::find(programOrder.begin(), programOrder.end(),
                                                              it->first)));
        }
        const int bendSemitones = static_cast<int>(std::lround(static_cast<double>(bendUnits) / 256.0));
        const int rawKey = key + bendSemitones;
        key = clampKey(rawKey);
        if (key != rawKey) ++out.stats.clampedKeys;
        if (keySlideOn && keySlideTicks > 0 && previousKey >= 0) {
          const int offset = previousKey - sourceKey;
          const int absolute = std::clamp(globalTranspose + offset, -128, 127);
          pushScene(makeControl(tick, 0xC0, codec::akao::Category::Control, "Transpose",
                                {(absolute & 0xFF)}));
          if (offset != 0) {
            pushScene(makeControl(tick, 0xA4, codec::akao::Category::Control, "PitchSlide",
                                  {keySlideTicks, ((-offset) & 0xFF)}));
            ++out.stats.pitchSlides;
          }
        }
        previousKey = sourceKey;
        if (art != lastArt) {
          pushScene(makeControl(tick, 0xA1, codec::akao::Category::Control, "ProgramChange", {art}));
          lastArt = art;
          ++out.stats.programSwitches;
        }
        if (velocity != expression) {
          pushScene(makeControl(tick, 0xA8, codec::akao::Category::Control, "Expression", {velocity}));
          expression = velocity;
          ++out.stats.expressionEvents;
        }
        codec::akao::Event note;
        note.tick = tick;
        note.opcode = noteOpcodeFor(key, event.duration);
        note.category = codec::akao::Category::Note;
        note.mnemonic = "Note";
        note.key = key;
        note.duration = event.duration;
        note.deltaTime = std::max(event.duration, 1);
        note.operandBytes = 0;
        events.push_back(note);
        ++eventOrder;
        continue;
      }
      // ---- control commands ---------------------------------------------------------------------
      switch (event.opcode) {
        case 0x97: case 0xA0: case 0xA1: case 0xA2:  // collected globally
        case 0x94: case 0x95: case 0x96:             // octave is folded into the note keys
        case 0x98: case 0x99: case 0x9A:             // loops are unrolled by the walk
        case 0x90: case 0x91:                        // track end / loop point
          break;
        case 0xAC: {  // program change inside the current bank
          // FFT's single 176-instrument bank indexes the operand DIRECTLY (there is no 0xFE bank
          // select in its corpus). An operand past the bank's end is not an instrument; keep the
          // current program rather than clamping onto the last record (the 255 case, 1,267 uses).
          const WdsBank* bank = bankById(banks, bankId);
          if (bank == nullptr || event.operands[0] < bank->instruments.size()) {
            program = event.operands[0];
          }
          break;
        }
        case 0xFE:  // bank select
          bankId = event.operands[0];
          ++out.stats.bankSwitches;
          break;
        case 0xFC:  // bank + program in one command
          bankId = event.operands[0];
          program = event.operands[1];
          ++out.stats.bankSwitches;
          break;
        case 0xAE: percussionOn = true; ++percussionKitsUsed; break;
        case 0xAF: percussionOn = false; break;
        case 0xB0:
          slur = true;
          pushScene(makeControl(tick, 0xCC, codec::akao::Category::Control, "SlurOn", {}));
          ++out.stats.slurEvents;
          break;
        case 0xB1:
          slur = false;
          pushScene(makeControl(tick, 0xCD, codec::akao::Category::Control, "SlurOff", {}));
          ++out.stats.slurEvents;
          break;
        case 0xBA:
          reverb = true;
          pushScene(makeControl(tick, 0xC2, codec::akao::Category::Control, "ReverbOn", {}));
          ++out.stats.reverbEvents;
          break;
        case 0xBB:
          reverb = false;
          pushScene(makeControl(tick, 0xC3, codec::akao::Category::Control, "ReverbOff", {}));
          ++out.stats.reverbEvents;
          break;
        case 0xE0:  // channel volume (measured law: a linear multiplier with velocity)
          volumeRamp.active = false;  // 0xE0 clears the slide/ramp flags (0x8003DB40/0x8003DB4C)
          volume = sourceVolumeByte(event.operands[0]);
          pushScene(makeControl(tick, 0xA3, codec::akao::Category::Control, "Volume", {volume}));
          ++out.stats.volumeEvents;
          break;
        case 0xE1:  // relative channel volume
        {
          // 0x8003DB58 adds the signed byte at <<24 to the 8.24 volume and ANDs 0x7FFFFFFF, so the
          // effective byte is (volume + delta) & 0x7F (the sign bit is cleared, not clamped).
          volumeRamp.active = false;  // 0xE1 also clears the slide/ramp flags
          const int delta = static_cast<std::int8_t>(event.operands[0]);
          volume = (volume + delta) & 0x7F;
          pushScene(makeControl(tick, 0xA3, codec::akao::Category::Control, "Volume", {volume}));
          ++out.stats.volumeEvents;
          break;
        }
        case 0xE2: {  // volume slide: length operand is in musical ticks (per-tick updater 0x8003C4C4)
          // The handler slides T+0x78 (channel volume) from its current value to the signed target;
          // 0x80..0xFF are negative and end at silence. Keep velocity/Expression untouched.
          const int length = std::max(0, static_cast<int>(event.operands[0]));
          const int target = sourceVolumeByte(event.operands[1]);
          if (length > 0 && target != volume) {
            startVolumeRamp(tick, volume, target, length);
          }
          ++out.stats.volumeSlides;
          break;
        }
        case 0xF8: {  // volume ramp: start volume, duration in musical ticks, target
          const int start = sourceVolumeByte(event.operands[0]);
          const int target = sourceVolumeByte(event.operands[2]);
          const int length = std::max(0, static_cast<int>(event.operands[1]));
          if (length > 0 && target != start) {
            volume = start;
            pushScene(makeControl(tick, 0xA3, codec::akao::Category::Control, "Volume", {volume}));
            startVolumeRamp(tick, start, target, length);
          }
          ++out.stats.volumeSlides;
          break;
        }
        case 0xE3:  // volume-LFO depth
          volumeLfoDepth = depthCodeForSourceLfo(event.operands[0]);
          if (tremoloArmed) {
            pushScene(makeControl(tick, 0xB9, codec::akao::Category::Control, "TremoloDepth",
                                  {volumeLfoDepth}));
          }
          ++out.stats.tremoloCommands;
          break;
        case 0xE4: {  // volume LFO with the driver's fixed waveform (shape not resident in the PSF)
          const int rate = rateCodeForSourceLfo(event.operands[0], tremoloForm);
          pushScene(makeControl(tick, 0xB8, codec::akao::Category::Control, "Tremolo",
                                {0, rate, tremoloForm}));
          pushScene(makeControl(tick, 0xB9, codec::akao::Category::Control, "TremoloDepth",
                                {volumeLfoDepth}));
          tremoloArmed = true;
          break;
        }
        case 0xE5: {  // volume LFO with a selectable waveform
          tremoloForm = akaoFormForSourceWave(event.operands[2]);
          const int rate = rateCodeForSourceLfo(event.operands[0], tremoloForm);
          pushScene(makeControl(tick, 0xB8, codec::akao::Category::Control, "Tremolo",
                                {0, rate, tremoloForm}));
          pushScene(makeControl(tick, 0xB9, codec::akao::Category::Control, "TremoloDepth",
                                {volumeLfoDepth}));
          tremoloArmed = true;
          break;
        }
        case 0xE6:
          ++out.stats.tremoloCommands;
          break;
        case 0xE7:
          pushScene(makeControl(tick, 0xBA, codec::akao::Category::Control, "TremoloOff", {}));
          tremoloArmed = false;
          break;
        case 0xE8:
          pan = std::clamp(static_cast<int>(event.operands[0]), 0, 127);
          pushScene(makeControl(tick, 0xAA, codec::akao::Category::Control, "Pan", {pan}));
          ++out.stats.panEvents;
          break;
        case 0xE9:
          pan = std::clamp(pan + static_cast<std::int8_t>(event.operands[0]), 0, 127);
          pushScene(makeControl(tick, 0xAA, codec::akao::Category::Control, "Pan", {pan}));
          ++out.stats.panEvents;
          break;
        case 0xEA: {  // pan slide
          const int length = static_cast<int>(event.operands[0]);
          pushScene(makeControl(tick, 0xAB, codec::akao::Category::Control, "PanFade",
                                {length, static_cast<int>(event.operands[1]) & 0x7F}));
          pan = static_cast<int>(event.operands[1]) & 0x7F;
          ++out.stats.panSlides;
          break;
        }
        case 0xEB:
          panLfoFade = panLfoFadeCsForSource(event.operands[0]);
          if (!panLfoHasAmplitude) {
            panLfoDepth = depthCodeForSourceLfo(event.operands[0]);
          }
          if (panLfoArmed) {
            pushScene(makeControl(tick, 0xBD, codec::akao::Category::Control, "PanLfoDepth",
                                  {panLfoDepth, panLfoFade}));
          }
          ++out.stats.panLfoCommands;
          break;
        case 0xEC: {
          const int rate = rateCodeForSourcePanLfo(event.operands[0], panLfoForm);
          const int amp = std::abs(static_cast<int>(static_cast<std::int8_t>(event.operands[1])));
          if (amp > 0) {
            panLfoDepth = std::clamp(amp * 2, 1, 127);
            panLfoHasAmplitude = true;
          }
          pushScene(makeControl(tick, 0xBC, codec::akao::Category::Control, "PanLfo", {rate, panLfoForm}));
          pushScene(makeControl(tick, 0xBD, codec::akao::Category::Control, "PanLfoDepth",
                                {panLfoDepth, panLfoFade}));
          panLfoArmed = true;
          break;
        }
        case 0xED: {
          panLfoForm = akaoFormForSourceWave(event.operands[2]);
          const int rate = rateCodeForSourcePanLfo(event.operands[0], panLfoForm);
          const int amp = std::abs(static_cast<int>(static_cast<std::int8_t>(event.operands[1])));
          if (amp > 0) {
            panLfoDepth = std::clamp(amp * 2, 1, 127);
            panLfoHasAmplitude = true;
          }
          pushScene(makeControl(tick, 0xBC, codec::akao::Category::Control, "PanLfo", {rate, panLfoForm}));
          pushScene(makeControl(tick, 0xBD, codec::akao::Category::Control, "PanLfoDepth",
                                {panLfoDepth, panLfoFade}));
          panLfoArmed = true;
          break;
        }
        case 0xEE:
          ++out.stats.panLfoCommands;
          break;
        case 0xEF:
          pushScene(makeControl(tick, 0xBE, codec::akao::Category::Control, "PanLfoOff", {}));
          panLfoArmed = false;
          panLfoHasAmplitude = false;
          panLfoFade = 0;
          break;
        case 0xD7:
          pitchLfoDepth = depthCodeForSourceLfo(event.operands[0]);
          if (vibratoArmed) {
            pushScene(makeControl(tick, 0xB5, codec::akao::Category::Control, "VibratoDepth",
                                  {pitchLfoDepth}));
          }
          ++out.stats.vibratoCommands;
          break;
        case 0xD8: {  // pitch LFO with the driver's fixed waveform (shape not resident)
          const int rate = rateCodeForSourceLfo(event.operands[0], vibratoForm);
          pushScene(makeControl(tick, 0xB4, codec::akao::Category::Control, "Vibrato",
                                {0, rate, vibratoForm}));
          pushScene(makeControl(tick, 0xB5, codec::akao::Category::Control, "VibratoDepth",
                                {pitchLfoDepth}));
          vibratoArmed = true;
          break;
        }
        case 0xD9: {  // pitch LFO with a selectable waveform
          vibratoForm = akaoFormForSourceWave(event.operands[2]);
          const int rate = rateCodeForSourceLfo(event.operands[0], vibratoForm);
          pushScene(makeControl(tick, 0xB4, codec::akao::Category::Control, "Vibrato",
                                {0, rate, vibratoForm}));
          pushScene(makeControl(tick, 0xB5, codec::akao::Category::Control, "VibratoDepth",
                                {pitchLfoDepth}));
          vibratoArmed = true;
          break;
        }
        case 0xDA:
          ++out.stats.vibratoCommands;
          break;
        case 0xDB:
          pushScene(makeControl(tick, 0xB6, codec::akao::Category::Control, "VibratoOff", {}));
          vibratoArmed = false;
          break;
        case 0xD0:  // pitch bend set: 1/8 semitone per unit (32 units = 1/256 semitone)
          bendUnits = static_cast<std::int8_t>(event.operands[0]) * 32;
          ++out.stats.pitchBends;
          break;
        case 0xD1:
          bendUnits += static_cast<std::int8_t>(event.operands[0]) * 32;
          ++out.stats.pitchBends;
          break;
        case 0xD2:
          bendUnits += static_cast<std::int8_t>(event.operands[0]) * 8;
          ++out.stats.pitchBends;
          break;
        case 0xD3:
          bendUnits += static_cast<std::int16_t>((event.operands[0] << 8) | event.operands[1]);
          ++out.stats.pitchBends;
          break;
        case 0xD4: {  // portamento: duration in musical ticks, signed semitone target
          pushScene(makeControl(tick, 0xA4, codec::akao::Category::Control, "PitchSlide",
                                {static_cast<int>(event.operands[0]),
                                 static_cast<int>(event.operands[1])}));
          ++out.stats.pitchSlides;
          break;
        }
        case 0xC0:
          pushScene(makeControl(tick, 0xB3, codec::akao::Category::Control, "ResetAdsr", {}));
          ++out.stats.adsrEvents;
          break;
        case 0xC2:
          pushScene(makeControl(tick, 0xAD, codec::akao::Category::Control, "AdsrAttackRate",
                                {event.operands[0] & 0x7F}));
          ++out.stats.adsrEvents;
          break;
        case 0xC3:
          pushScene(makeControl(tick, 0xAE, codec::akao::Category::Control, "AdsrDecayRate",
                                {event.operands[0] & 0x0F}));
          ++out.stats.adsrEvents;
          break;
        case 0xC4:
          pushScene(makeControl(tick, 0xB1, codec::akao::Category::Control, "AdsrSustainRate",
                                {event.operands[0] & 0x7F}));
          ++out.stats.adsrEvents;
          break;
        case 0xC5:
          // The driver's key-off (0x8003EB5C) overwrites ADSR2's release rate/mode with Rr=6/linear on
          // every released voice, so a sequence release-rate override never reaches the hardware.
          ++out.stats.adsrEvents;
          break;
        case 0xC8:
          pushScene(makeControl(tick, 0xAF, codec::akao::Category::Control, "AdsrSustainLevel",
                                {event.operands[0] & 0x0F}));
          ++out.stats.adsrEvents;
          break;
        case 0xC9:
          pushScene(makeControl(tick, 0xB7, codec::akao::Category::Control, "AdsrAttackMode",
                                {event.operands[0] & 0x07}));
          ++out.stats.adsrEvents;
          break;
        case 0xCA:
          // Same key-off override as 0xC5: the release mode byte is replaced at release.
          ++out.stats.adsrEvents;
          break;
        case 0xB4:  // noise frequency set (0..63): the model's noise clock
          noiseClock = static_cast<int>(event.operands[0]) & 0x3F;
          pushScene(makeControl(tick, 0xAC, codec::akao::Category::Control, "NoiseClock", {noiseClock}));
          break;
        case 0xB5:
          noiseClock = ((noiseClock < 0 ? 0 : noiseClock) + event.operands[0]) & 0x3F;
          pushScene(makeControl(tick, 0xAC, codec::akao::Category::Control, "NoiseClock", {noiseClock}));
          break;
        case 0xB6:
          pushScene(makeControl(tick, 0xC4, codec::akao::Category::Control, "NoiseOn", {}));
          break;
        case 0xB7:
          pushScene(makeControl(tick, 0xC5, codec::akao::Category::Control, "NoiseOff", {}));
          break;
        case 0xA4:  // global transpose (unused by the corpus): carried as the model's absolute transpose
          globalTranspose = static_cast<std::int8_t>(event.operands[0]);
          pushScene(makeControl(tick, 0xC0, codec::akao::Category::Control, "Transpose",
                                {globalTranspose & 0xFF}));
          break;
        case 0xA5:
          globalTranspose =
              std::clamp(globalTranspose + static_cast<int>(static_cast<std::int8_t>(event.operands[0])),
                         -128, 127);
          pushScene(makeControl(tick, 0xC1, codec::akao::Category::Control, "TransposeRel",
                                {event.operands[0]}));
          break;
        case 0xD6: {  // SLIDETOKEY: arm/disarm per-note glide from the previous key
          const int duration = static_cast<int>(event.operands[0]);
          if (duration == 0) {
            keySlideOn = false;
            keySlideTicks = 0;
            // The per-note model Transpose (0xC0) is track state; clear it so a following ordinary
            // note does not inherit the last glide's offset.
            pushScene(makeControl(tick, 0xC0, codec::akao::Category::Control, "Transpose",
                                  {globalTranspose & 0xFF}));
          } else {
            keySlideOn = true;
            keySlideTicks = duration;
          }
          break;
        }
        case 0xF9: {  // song position counters -> a model marker (the Markers tab already draws these)
          codec::akao::SequenceMarker marker;
          marker.tick = tick;
          marker.name = "Position";
          marker.description = "bar " + std::to_string(event.operands[0]) + ", beat " +
                               std::to_string(event.operands[1]);
          out.sequence.markers.push_back(std::move(marker));
          ++out.stats.timesigEvents;
          break;
        }
        case 0xA9:  // SET62: no consumer in the driver (docs/118 §13 U-7) -> reported, not modelled
        case 0xAD:  // DETUNE: writes a track byte with no reader -> reported, not modelled
        case 0xAA:  // explicit voice assignment: the model's tracks are not voices
        case 0xB2:  // manual key-on
        case 0xB3:  // manual key-off
        case 0xB8:  // game-side sequence/SE manager call
        case 0xD5:  // slide-freeze flag
        case 0xDC:  // cancel portamento
        case 0xF0: case 0xF1: case 0xF2:  // game-side LFO setup (unused)
        case 0xF6: case 0xF7:            // generic LFO on/off (unused)
        case 0xFD:                      // tempo scalar (unused)
        case 0xFF:                      // stop gate (unused)
          ++out.stats.droppedEvents;
          ++unknownOpcodeCounts[event.opcode];
          break;
        case 0x8D:  // conditional repeat point (unused)
        case 0x8E:  // 3-byte no-op
        case 0x9C: case 0x9D: case 0x9E:  // game-side bank load/stop/cross-jump
        case 0xA6: case 0xA7:             // sequence master volume (song-level; no model op)
        case 0xC1: case 0xC6: case 0xC7:  // ADSR forms outside the model's field commands
          ++out.stats.droppedEvents;
          ++unknownOpcodeCounts[event.opcode];
          break;
        default:
          ++out.stats.unknownCommands;
          ++out.stats.droppedEvents;
          ++unknownOpcodeCounts[event.opcode];
          break;
      }
    }

    // Flush a channel-volume ramp that is still running at the track end (the driver's VSync step
    // continues until the slide counter expires; the model's last tick is the track's end tick).
    advanceVolumeRampTo(raw.endTick + 1);

    // LFOs left armed at the end of the track are switched off so a converted track cannot leak them.
    if (vibratoArmed) pushScene(makeControl(raw.endTick, 0xB6, codec::akao::Category::Control, "VibratoOff", {}));
    if (tremoloArmed) pushScene(makeControl(raw.endTick, 0xBA, codec::akao::Category::Control, "TremoloOff", {}));
    if (panLfoArmed) pushScene(makeControl(raw.endTick, 0xBE, codec::akao::Category::Control, "PanLfoOff", {}));

    // The infinite loop becomes the model's loop pair; a finite track just ends.
    int loopPointIndex = -1;
    int loopEndIndex = -1;
    if (raw.infiniteLoop && raw.loopPointTick >= 0) {
      codec::akao::Event start = makeControl(raw.loopPointTick, 0xC8, codec::akao::Category::Loop,
                                             "LoopStart", {});
      start.raw[0] = 0;
      const auto at = std::lower_bound(events.begin(), events.end(), raw.loopPointTick,
                                       [](const codec::akao::Event& e, int tick) { return e.tick < tick; });
      loopPointIndex = static_cast<int>(std::distance(events.begin(), at));
      events.insert(at, start);
      codec::akao::Event again = makeControl(raw.endTick, 0xCA, codec::akao::Category::Loop,
                                             "LoopAgain", {});
      events.push_back(again);
      loopEndIndex = static_cast<int>(events.size()) - 1;
      ++out.stats.loops;
    }
    const int endTick = events.empty() ? std::max(1, raw.endTick) : events.back().tick + 1;
    codec::akao::Event end = makeControl(endTick, 0xA0, codec::akao::Category::End, "End", {});
    events.push_back(end);
    // Stable sort by tick: insertion order breaks same-tick ties (a C8 inserted above stays first).
    std::stable_sort(events.begin(), events.end(),
                     [](const codec::akao::Event& a, const codec::akao::Event& b) { return a.tick < b.tick; });
    modelTrack.events = std::move(events);
    modelTrack.endTick = endTick;
    modelTrack.reachedEnd = true;
    modelTrack.loops = raw.infiniteLoop;
    modelTrack.voiceKind = codec::akao::VoiceKind::Melodic;
    if (loopPointIndex >= 0) {
      // Keep the model loop indexes correct after the sort (the C8/CA are unique event kinds).
      for (std::size_t i = 0; i < modelTrack.events.size(); ++i) {
        if (modelTrack.events[i].opcode == 0xC8) loopPointIndex = static_cast<int>(i);
        if (modelTrack.events[i].opcode == 0xCA) loopEndIndex = static_cast<int>(i);
      }
      modelTrack.loopPoint = static_cast<std::uint32_t>(std::max(0, loopPointIndex));
      modelTrack.loopEnd = static_cast<std::uint32_t>(std::max(0, loopEndIndex));
    }
    out.stats.emittedEvents += static_cast<int>(modelTrack.events.size());
    (void)eventOrder;
    out.sequence.tracks.push_back(std::move(modelTrack));
  }

  // ---- the song loop as timeline markers (the measure header and Markers tab read these) -----------
  //
  // The SMD `0x91` … `0x90` back-edge already lands as the model's `C8`/`CA` pair on every looping track,
  // and `edit::loopRegions` draws the blocks from it. The header and the Markers tab, however, draw
  // `Sequence::markers`: the SNES readers, the MIDI importer and the FF6/CT converter all publish their
  // loop there as a Loop Start / Loop End pair, so Xenogears was the one driver whose loop only ever
  // appeared as a `#loop` badge in the row blocks. One pair for the song, at the loop point and the
  // back-edge tick, matches the contract the other drivers already follow.
  {
    int songLoopStart = -1;
    int songLoopEnd = -1;
    for (std::uint8_t ti = 0; ti < trackCount; ++ti) {
      const RawTrack& track = tracks[ti];
      if (!track.infiniteLoop || track.loopPointTick < 0) continue;
      if (songLoopStart < 0 || track.loopPointTick < songLoopStart) songLoopStart = track.loopPointTick;
      if (songLoopEnd < 0 || track.endTick > songLoopEnd) songLoopEnd = track.endTick;
    }
    if (songLoopStart >= 0 && songLoopEnd > songLoopStart) {
      out.sequence.markers.push_back(codec::akao::SequenceMarker{
          songLoopStart, "Loop Start",
          "the driver's 0x91 loop point at tick " + std::to_string(songLoopStart)});
      out.sequence.markers.push_back(codec::akao::SequenceMarker{
          songLoopEnd, "Loop End",
          "the 0x90 back-edge at tick " + std::to_string(songLoopEnd) + " returns to the loop start"});
    }
  }

  // ---- global tempo lane and time signature onto the first track --------------------------------
  out.stats.tempoEvents = static_cast<int>(tempo.size());
  out.stats.timesigEvents = static_cast<int>(timesigs.size());
  if (!out.sequence.tracks.empty()) {
    std::vector<codec::akao::Event>& first = out.sequence.tracks.front().events;
    for (const TempoPoint& point : tempo) {
      codec::akao::Event event;
      event.tick = point.tick;
      event.category = codec::akao::Category::Tempo;
      event.mnemonic = "Tempo";
      if (point.slide) {
        event.opcode = 0xE9;
        event.operandBytes = 3;
        event.raw[0] = static_cast<std::uint8_t>(std::clamp(point.slideTicks, 1, 255));
        const std::uint16_t word = tempoWordForOperand(point.slideTarget);
        event.raw[1] = static_cast<std::uint8_t>(word & 0xFF);
        event.raw[2] = static_cast<std::uint8_t>(word >> 8);
        event.operand = word;
        ++out.stats.tempoSlides;
      } else {
        event.opcode = 0xE8;
        event.operandBytes = 2;
        const std::uint16_t word = tempoWordForBpm(point.bpm);
        event.raw[0] = static_cast<std::uint8_t>(word & 0xFF);
        event.raw[1] = static_cast<std::uint8_t>(word >> 8);
        event.operand = word;
      }
      first.push_back(event);
    }
    for (const auto& sig : timesigs) {
      const int numer = sig.second.first;
      const int denom = std::max(1, sig.second.second);
      const int ticksPerBeat = std::clamp(192 / denom, 1, 255);
      codec::akao::Event event;
      event.tick = sig.first;
      event.opcode = 0xFD;
      event.category = codec::akao::Category::Meter;
      event.mnemonic = "TimeSignature";
      event.operandBytes = 2;
      event.raw[0] = static_cast<std::uint8_t>(ticksPerBeat);
      event.raw[1] = static_cast<std::uint8_t>(std::clamp(numer, 1, 255));
      event.operand = ticksPerBeat | (std::clamp(numer, 1, 255) << 8);
      first.push_back(event);
    }
    std::stable_sort(first.begin(), first.end(),
                     [](const codec::akao::Event& a, const codec::akao::Event& b) {
                       if (a.tick != b.tick) return a.tick < b.tick;
                       // The tempo/meter commands precede the notes they introduce at the same tick.
                       const auto rank = [](const codec::akao::Event& e) {
                         if (e.opcode == 0xE8 || e.opcode == 0xE9 || e.opcode == 0xFD) return 0;
                         if (e.opcode == 0xC8) return 1;
                         return 2;
                       };
                       return rank(a) < rank(b);
                     });
    // The end event must stay last even if the tempo lane pushed events behind it.
    std::stable_sort(first.begin(), first.end(),
                     [](const codec::akao::Event& a, const codec::akao::Event& b) {
                       if (a.opcode == 0xA0) return false;
                       if (b.opcode == 0xA0) return true;
                       return false;
                     });
  }

  // THE KIT'S OWN TALLY, before the report is written: how many distinct programs the drum notes selected
  // (the number the old position-indexed read collapsed to 1) and how many note keys the kit had no record
  // for.
  out.stats.percussionPrograms = static_cast<int>(percussionArtsSeen.size());

  // ---- sequence identity and report --------------------------------------------------------------
  out.sequence.offset = smd.offset;
  out.sequence.vma = smd.vma;
  // IMAGE-LESS: the converted model's events are not backed by this image, so the byte size/length are
  // left 0 for `layoutImageLessSequence` to fill when an output driver writes it (the SNTp/Sony importers'
  // convention). The source offset/vma stay as provenance.
  out.sequence.size = 0;
  out.sequence.length = 0;
  out.sequence.ppqn = codec::akao::kPpqn;
  out.sequence.id = smd.associatedBank;
  // THE DRIVER-WIDE REVERB PROFILE (docs/119 §"Reverb"). The preset block is the standard PSX Studio
  // Large entry in every corpus image, i.e. AKAO template 3; the model carries the template, and the
  // report names both what was mapped and what the AKAO vocabulary cannot carry.
  const XgReverbProfile reverb = xgReverbProfile(imageBytes);
  out.sequence.reverbType =
      reverb.found ? static_cast<std::uint16_t>(reverb.akaoType) : psx::kPsxAkaoDefaultReverbType;
  const std::size_t kept = out.sequence.tracks.size();
  out.sequence.trackBits = kept == 0 ? 0u
                                     : (kept >= 32 ? 0xFFFFFFFFu
                                                   : static_cast<std::uint32_t>((1ull << kept) - 1ull));
  out.sequence.noteCount = static_cast<std::size_t>(out.stats.notes);

  // The converted timeline's seconds, from the tempo map (reported, not used for playback).
  double seconds = 0.0;
  for (std::size_t i = 0; i < tempo.size(); ++i) {
    const int from = tempo[i].tick;
    const int to = i + 1 < tempo.size() ? tempo[i + 1].tick : totalTicks;
    if (to <= from) continue;
    seconds += static_cast<double>(to - from) / (std::max(1.0, tempo[i].bpm) * 48.0 / 60.0);
  }
  out.stats.sequenceSeconds = seconds;
  out.stats.keptTracks = static_cast<int>(kept);
  out.stats.droppedTracks = static_cast<int>(trackCount) - out.stats.keptTracks;

  std::string report = "source: Xenogears SMD/WDS, " + std::to_string(trackCount) + " tracks, " +
                       std::to_string(banks.size()) + " WDS bank(s)";
  if (templateBanks > 0) report += ", driver template header skipped";
  report += "; " + std::to_string(out.stats.notes) + " notes, " + std::to_string(out.stats.rests) +
            " rests, " + std::to_string(out.stats.ties) + " ties";
  out.stats.note(report);
  out.stats.note("banks: " + out.bankLabel);
  if (reverb.found) {
    out.stats.note("reverb: the driver's 32-word preset block is the standard PSX " + reverb.presetName +
                   " preset, mapped to the AKAO template type " + std::to_string(reverb.akaoType) +
                   "; the per-voice EON send (0xBA/0xBB) is carried as C2/C3, while the driver-wide "
                   "return level (REVERB_VOL 0x3C00/0x7FFF) and the preset block itself are "
                   "container-side and are not expressible by AKAO opcodes - the target's header "
                   "template is the closest representation (docs/119)");
  } else {
    out.stats.note("reverb: no standard PSX preset block was found in the image; the model takes the "
                   "AKAO default template (Hall, type " +
                   std::to_string(psx::kPsxAkaoDefaultReverbType) +
                   ") rather than playing dry, and the per-track send still comes from C2/C3");
  }
  out.stats.note("effects carried: volume " + std::to_string(out.stats.volumeEvents) + " / slides " +
                 std::to_string(out.stats.volumeSlides) + ", pan " + std::to_string(out.stats.panEvents) +
                 " / slides " + std::to_string(out.stats.panSlides) + ", ADSR " +
                 std::to_string(out.stats.adsrEvents) + ", reverb " +
                 std::to_string(out.stats.reverbEvents) + ", slur " + std::to_string(out.stats.slurEvents) +
                 ", pitch slide " + std::to_string(out.stats.pitchSlides) + ", bend " +
                 std::to_string(out.stats.pitchBends) + ", vibrato " +
                 std::to_string(out.stats.vibratoCommands) + ", tremolo " +
                 std::to_string(out.stats.tremoloCommands) + ", pan LFO " +
                 std::to_string(out.stats.panLfoCommands) + ", percussion notes " +
                 std::to_string(out.stats.percussionNotes));
  out.stats.note("programs: " + std::to_string(out.stats.programs) + " articulations from " +
                 std::to_string(out.stats.samples) + " sample bodies (" +
                 std::to_string(out.stats.sampleBytes) + " bytes), " +
                 std::to_string(out.stats.programSwitches) + " baked program changes, " +
                 std::to_string(out.stats.bankSwitches) + " bank selections folded into the program map");
  if (!percussion.records.empty()) {
    // THE KIT'S SELECTOR TABLE AND WHAT EACH DRUM SOUNDED, printed because the per-note mapping is the
    // thing that went wrong and was invisible: reading the kit as a position-indexed table made every drum
    // play the last record's instrument (2026-11-13: "bank 38 program 10 is playing for all the drums").
    // "note->instrument" is the record's own two selector bytes; a reader can check a render against it
    // without decoding the SMD again.
    std::string kitSelectors;
    for (const PercussionTable::Record& record : percussion.records) {
      if (!kitSelectors.empty()) kitSelectors += ", ";
      kitSelectors += std::to_string(record.note) + "->" + std::to_string(record.instrument);
    }
    out.stats.note("percussion: " + std::to_string(percussion.records.size()) +
                   "-record kit keyed by note [" + kitSelectors + "]; " +
                   std::to_string(out.stats.percussionNotes) + " note(s) selected " +
                   std::to_string(out.stats.percussionPrograms) + " distinct baked program(s)" +
                     (out.stats.percussionUnmatched > 0
                         ? ", " + std::to_string(out.stats.percussionUnmatched) +
                               " note key(s) had no kit record (zeroed slot: bank program 0, pitch 0, "
                               "pan 0, status velocity; named, not clamped)"
                         : ""));
  }
  if (out.stats.loops > 0) {
    out.stats.note("loops: " + std::to_string(out.stats.loops) +
                   " infinite loop pair(s) emitted as C8/CA (the source's finite repeats were unrolled)");
  }
  if (!timesigs.empty()) {
    out.stats.note("time signature: " + std::to_string(timesigs.size()) +
                   " event(s) converted to 0xFD (ticks/beat, beats/measure)");
  }
  out.stats.note("approximations (measured laws, docs/118 §7/§11): velocity is a linear multiplier baked "
                 "as A8, volume as A3; 0xE2/0xF8 channel-volume slides are tick-stepped 0xA3 events "
                 "(the volume lane, not ExpressionFade); 0xE2/0xEA/0xF8 durations are musical ticks "
                 "(the per-tick updater 0x8003C4C4); key-off forces ADSR2 release Rr=6 linear "
                 "(0x8003EB5C), baked into the articulation; pitch bend "
                 "(1/32-semitone source unit) is baked into note keys; LFO depth/rate units and the "
                 "non-resident fixed waveforms are converted by shape class; ADSR fields are re-encoded; "
                 "the driver-wide SPU reverb preset is mapped to the closest AKAO template (see the reverb "
                 "line above; its return level stays container-side); drums are baked as programs");
  if (!unknownOpcodeCounts.empty()) {
    std::string dropped;
    for (const auto& entry : unknownOpcodeCounts) {
      if (!dropped.empty()) dropped += ", ";
      dropped += hexByte(entry.first) + " x" + std::to_string(entry.second);
    }
    out.stats.note("reported/dropped (no model representation): " + dropped);
  }
  if (out.stats.unknownCommands > 0) {
    out.stats.note("unknown: " + std::to_string(out.stats.unknownCommands) +
                   " opcode byte(s) outside the measured 128-entry table");
  }
  out.sequence.diagnostics = out.stats.diagnostics;
  return base::Result<XgImport>{std::move(out), Error{}};
}


}  // namespace akseq::codec::smd
