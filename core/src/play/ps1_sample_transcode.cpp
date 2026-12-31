// Akao Sequencer -- the PS1 -> SNES sample transcode: used PSX ADPCM samples -> BRR in the target `.spc`.
// See `ps1_sample_transcode.h` for the rule this implements and the operand conventions it resolved.
//
// THE SHAPE OF THE WORK, in order, because each step's decision bounds the next:
//
//   1. WHAT THE EXPORTED SONG WILL NAME. The baked sequence's first `maxTracks` tracks are walked for
//      `0xA1` ProgramChange operands. Those are exactly the numbers the writer will copy into the target
//      driver's operand byte, so they are exactly the set needing a real sample behind them.
//   2. WHICH SOURCE ARTICULATION EACH NAMES. `AkaoBank::articulationForProgram` - the same derivation the
//      Player sounds and the shell labels rows with - so the exported file cannot play a different sample
//      from the one the sequencer plays. Two programs selecting one articulation share one copy.
//   3. WHERE ITS PSX BYTES ARE. An articulation's bytes are `spuStart..next start in the same section` (or
//      the section end). The section is chosen by ADDRESS, latest-uploaded first, because a PSX bank's two
//      collections overlap in SPU RAM and the later upload owns the shared addresses (the mechanism
//      `akao_bank.h` documents for One-Winged Angel's choir).
//   4. THE RATE CONVERSION. Decode PSX ADPCM (`decodeSpuAdpcm`), resample 44.1 kHz -> the S-DSP's 32 kHz with
//      the loop-aware sinc (`resamplePcm`), encode BRR (`encodeBrr` - the one BRR encoder in this build).
//      The loop start is the ARTICULATION's loop address, rounded down to the PSX block that owns it: a PSX
//      repeat address is a 16-byte block address, so 28 samples per block.
//   5. WHERE THE COPIES GO. The target snapshot's own sample-directory window says which spans the driver
//      owns; the base's DEAD song bank (the samples the exported sequence no longer addresses) is the only
//      region large enough, exactly as the cross-SNES transplant measured. The driver image, its tables, the
//      song region, the resident boot samples and the echo ring are never written.
//   6. WRITE NOTHING UNLESS EVERYTHING IS DECIDED. Every refusal - an unsourceable articulation, a window
//      that cannot hold the song's distinct samples, a byte budget that does not fit - returns an EMPTY base
//      and a named reason. Falling back to the target game's samples is the defect this module prevents.
#include "akseq/play/ps1_sample_transcode.h"

#include "akseq/codec/snes/akao_snes_v1.h"       // kSpcAramOffset / kSpcMinSize: the .spc container layout
#include "akseq/codec/snes/snes_spc.h"           // SpcSnapshot
#include "akseq/play/loop_alignment.h"
#include "akseq/play/snes_sample_transplant.h"   // snesTargetDirectoryWindow: the one slot-window derivation

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::play {
namespace {

namespace snes = akseq::codec::snes;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

constexpr std::uint8_t kProgramChange = 0xA1;  // the model's FF7-shaped ProgramChange opcode (docs/77)
constexpr std::uint32_t kBrrBlockBytes = 9;    // one S-DSP block: 16 samples
constexpr std::uint32_t kBrrSamplesPerBlock = 16;  // the S-DSP repeat address is a whole block
constexpr std::uint32_t kDirEntryBytes = 4;    // the S-DSP's own (start, loop) u16 LE, two words per slot
constexpr std::uint32_t kResidentSampleSlots = 8;  // 0..7 in every one of the three drivers
constexpr std::uint32_t kPsxBlockBytes = 16;       // one PSX ADPCM block: 28 samples
constexpr std::uint32_t kAramSize = 0x10000;
constexpr double kSdspRate = 32000.0;
// The absolute-pitch resample is bounded to +/- two octaves around the S-DSP rate (8 kHz..128 kHz). A
// bank record whose natural-rate key would need more than that is not a plausible articulation and is
// refused by name rather than encoded at a guessed pitch.
constexpr double kMinPitchCorrectedRate = 4000.0;
constexpr double kMaxPitchCorrectedRate = 128000.0;
constexpr double kPsxNativeRate = 44100.0;  // the rate a PSF-image bank's rows are stored at
constexpr std::uint32_t kUnsetEntryLow = 0x0000;
constexpr std::uint32_t kUnsetEntryHigh = 0xFFFF;

std::string dec(std::size_t value) { return std::to_string(value); }

std::string aramText(std::uint32_t address) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "$%04X", static_cast<unsigned>(address & 0xFFFFu));
  return std::string(buffer);
}

// THE TARGET DRIVER'S OWN LAYOUT FACTS THE TRANSPLANT DOES NOT EXPORT. The slot WINDOW is asked from
// `snesTargetDirectoryWindow` (the shared derivation, so the two export paths cannot disagree about it);
// these add the printable label and the lowest ARAM address the driver's own zero page / song data occupies,
// which is only a sanity bound on where a sample bank may start. The values are the ones
// `snes_sample_transplant.cpp`'s private `targetFactsFor` measured (docs/24 section 1.3 for FF4, docs/44
// section 6 for FF5, docs/49 for FF6).
struct TargetFacts {
  const char* label = "";
  std::uint32_t songFloor = 0;
  int residentSlotCount = 8;
};

// THE TARGET DRIVER'S NATURAL-RATE KEY (Kref): the note key at which its pitch register reads 4096, so a
// sample stored at 32 kHz plays its recorded pitch there. A source bank's natural-rate key is PER
// ARTICULATION, so writing every sample at 32 kHz and letting the driver pitch it by note key alone
// detunes each instrument by (Kref - sourceNaturalKey) semitones - the reason the absolute-pitch
// correction below exists.
//
// FF4: MEASURED. In headless Mesen, on an exported file whose nine slots carry tuning byte 0x00 (the
// writer's unity write), the live DSP PITCH register for decoded model key 60 was 0x0983 (2435) and for
// key 72 it was 0x1306 (4870): ratio exactly 2.000 (an octave), and 4096*2^((K-69)/12) reproduces both
// within 1 cent (the register write rounds). Kref = 69. That is also the project's own tuning model
// (akao_bank.cpp `ff4Tuning`: tuning byte 0x00 = unity scale -> unity key 69), so the writer's 0x00
// per-slot tuning write and this shift use the same reference.
//
// FF5/FF6: NOT ESTABLISHED. Their drivers load per-slot tuning words out of their own snapshots and this
// module does not write those words; shifting on a guess would be a new unmeasured behaviour. They keep
// the previous 32 kHz-natural-rate output and the report says absolute pitch is unverified for them.
bool targetNaturalRateKey(std::string_view id, double* out) {
  if (id == "ff4") {
    *out = 69.0;
    return true;
  }
  return false;
}

// THE TARGET DRIVER'S PER-SLOT PITCH SCALE AS A BYTE. The FF4 driver reads the byte at `$FF00 + operand`
// and multiplies the note's period register by it: byte 0x00 = unity, 0x01..0x7F = 1 + byte/256 (up to
// 1.496), 0x80..0xFF = byte/256 (down to 0.5). A required scale outside that range has no byte and is
// refused by name rather than rounded to the nearest representable detune.
constexpr double kMaxTuningResidualCents = 100.0;

std::optional<int> tuningByteForScale(double scale) {
  if (!(scale > 0.0) || !std::isfinite(scale)) return std::nullopt;
  int best = -1;
  double bestCents = kMaxTuningResidualCents + 1.0;
  const auto consider = [&](int byte, double candidate) {
    const double errorCents = std::fabs(1200.0 * std::log2(candidate / scale));
    if (errorCents < bestCents) {
      bestCents = errorCents;
      best = byte;
    }
  };
  consider(0, 1.0);
  for (int byte = 1; byte < 256; ++byte) {
    consider(byte, byte <= 0x7F ? 1.0 + byte / 256.0 : byte / 256.0);
  }
  if (best < 0 || bestCents > kMaxTuningResidualCents) return std::nullopt;
  return best;
}

bool targetUsesTuningWord(std::string_view id) noexcept {
  return id == "ct" || id == "ff6" || id == "ff5" || id == "rd";
}

// Exact inverse of `akaoSnesTuningFromWord`:
//   t1 = word & 0xFF, t2 = (word >> 8) & 0xFF
//   scale = (t1 <= 0x7F ? 1.0 + t1/256.0 : t1/256.0) + t2/65536.0
std::uint16_t snesTuningWordForScale(double scale) noexcept {
  const double s = std::clamp(scale, 0.5, 1.4999);
  if (s >= 1.0) {
    const std::uint32_t fixed = static_cast<std::uint32_t>(
        std::clamp<long long>(std::llround((s - 1.0) * 65536.0), 0, 0x7FFF));
    const std::uint8_t t1 = static_cast<std::uint8_t>((fixed >> 8) & 0x7Fu);
    const std::uint8_t t2 = static_cast<std::uint8_t>(fixed & 0xFFu);
    return static_cast<std::uint16_t>(t1 | (static_cast<std::uint16_t>(t2) << 8));
  }
  const std::uint32_t fixed = static_cast<std::uint32_t>(
      std::clamp<long long>(std::llround(s * 65536.0), 0x8000, 0xFFFF));
  const std::uint8_t t1 = static_cast<std::uint8_t>((fixed >> 8) & 0xFFu);
  const std::uint8_t t2 = static_cast<std::uint8_t>(fixed & 0xFFu);
  return static_cast<std::uint16_t>(t1 | (static_cast<std::uint16_t>(t2) << 8));
}

bool targetFactsFor(std::string_view id, TargetFacts* out) {
  if (id == "ff4") {
    *out = {"FF4 (AKAO SNES V1)", 0x2000u, 8};
    return true;
  }
  if (id == "ff5") {
    *out = {"FF5 (AKAO SNES V3)", 0x1C00u, 8};
    return true;
  }
  if (id == "ff6") {
    *out = {"FF6 (AKAO SNES V4)", 0x1C24u, 8};
    return true;
  }
  if (id == "ct") {
    *out = {"Chrono Trigger (AKAO SNES V4-CT)", 0x2024u, 9};
    return true;
  }
  if (id == "rd") {
    *out = {"Radical Dreamers (AKAO SNES V4-BSGAME)", 0x2424u, 8};
    return true;
  }
  return false;
}

// =============================================================================
// 1. WHICH PROGRAMS THE EXPORTED SONG NAMES
// =============================================================================
std::map<int, std::size_t> scanUsedPrograms(const Sequence& sequence, int maxTracks) {
  std::map<int, std::size_t> programs;  // program -> how many ProgramChange events name it
  const int available = static_cast<int>(sequence.tracks.size());
  const int tracks = std::max(0, std::min(maxTracks, available));
  for (int track = 0; track < tracks; ++track) {
    for (const Event& event : sequence.tracks[static_cast<std::size_t>(track)].events) {
      if (event.opcode != kProgramChange) continue;
      ++programs[static_cast<int>(event.raw[0])];
    }
  }
  return programs;
}

// =============================================================================
// 2-3. THE SOURCE SAMPLE BEHIND ONE ARTICULATION
// =============================================================================
// ONE SAMPLE THAT MUST BE ENCODED, before it is placed.
struct SourceSample {
  int firstProgram = 0;
  std::size_t articulation = 0;
  std::uint32_t startOffset = 0;  // byte offset inside the owning section's sample bytes
  std::uint32_t psxBytes = 0;     // PSX ADPCM payload length, a whole number of 16-byte blocks
  std::size_t loopSample = 0;     // loop start in the source's own sample domain (44100 Hz for a PSF bank)
  bool looped = false;
  std::uint32_t storedRateHz = 44100;
  int targetSlot = 0;  // the target S-DSP directory slot, assigned before encoding
  // ABSOLUTE PITCH (see targetNaturalRateKey): the source articulation's own natural-rate key and the
  // resample rate that presents that natural rate to the target driver at the driver's Kref.
  int unityKey = 72;
  int fineTuneCents = 0;
  double targetRateHz = 32000.0;  // 32000 = the old behaviour when no target Kref is established
  int pitchShiftCents = 0;
  double totalPitchCents = 0.0;  // the whole (Kref - source natural key) correction, in cents
  // THE LOOP BODY AND ITS BLOCK-ROUNDING RESIDUAL (see Ps1BrrSample). Only the pitch-corrected path
  // rounds the body explicitly; the old path keeps the previous loop-start arithmetic unchanged.
  double loopBodySamples = 0.0;
  double loopBodyIdealSamples = 0.0;
  double loopPitchErrorCents = 0.0;
  int tuningByte = 0;
  std::uint16_t tuningWord = 0;
  bool hasTuningWord = false;
  bool fromSourcePcm = false;
};

// A section of sample bytes in the source image, and where it says it belongs in SPU RAM.
struct SampleSection {
  std::uint32_t spuDest = 0;
  std::span<const std::uint8_t> samples{};
  const AkaoSampleCollection* collection = nullptr;  // null for a hand-built bank's primary-only section
};

// WHICH SECTION OWNS AN ABSOLUTE SPU ADDRESS. The LAST match wins: two collections can overlap in SPU RAM
// and the later upload owns the shared bytes (`akao_bank.h`'s One-Winged Angel measurement), so "which
// collection was uploaded over this address last" - not "which range starts earliest" - is the question.
bool sectionOwning(const AkaoBank& bank, std::uint32_t address, SampleSection* out) {
  bool found = false;
  for (const AkaoSampleCollection& collection : bank.collections) {
    if (address < collection.spuDest) continue;
    const std::uint64_t end = static_cast<std::uint64_t>(collection.spuDest) + collection.samples.size();
    if (static_cast<std::uint64_t>(address) >= end) continue;
    out->spuDest = collection.spuDest;
    out->samples = std::span<const std::uint8_t>(collection.samples);
    out->collection = &collection;
    found = true;
  }
  if (found) return true;
  // A bank built by hand carries no `collections`; its primary section is the only one there is.
  if (bank.collections.empty() && address >= bank.spuDest) {
    const std::uint64_t end = static_cast<std::uint64_t>(bank.spuDest) + bank.samples.size();
    if (static_cast<std::uint64_t>(address) < end) {
      out->spuDest = bank.spuDest;
      out->samples = std::span<const std::uint8_t>(bank.samples);
      out->collection = nullptr;
      return true;
    }
  }
  return false;
}

// THE END OF AN ARTICULATION'S BYTES: the next articulation's start in the SAME section, or the section end.
// The record gives a start and never an end (docs/24 section 1.2), so the answer is structural.
std::uint32_t sectionEndFor(const AkaoBank& bank, const SampleSection& section, std::uint32_t spuStart) {
  std::uint32_t end = section.spuDest + static_cast<std::uint32_t>(section.samples.size());
  const auto consider = [&end, spuStart](const AkaoArticulation& articulation) {
    if (articulation.spuStart <= spuStart) return;
    end = std::min(end, articulation.spuStart);
  };
  if (section.collection != nullptr) {
    for (const AkaoArticulation& articulation : section.collection->articulations) consider(articulation);
  } else {
    for (const AkaoArticulation& articulation : bank.articulations) consider(articulation);
  }
  return end;
}

// ONE SOURCE SAMPLE, READ STRUCTURALLY FROM THE BANK. A failure here is a named refusal: the sample cannot be
// sourced, so its program must not be shipped pointing at something else.
bool readSourceSample(const AkaoBank& bank, std::size_t articulation, int firstProgram, SourceSample* out,
                      std::string* why) {
  if (articulation >= bank.articulations.size()) {
    *why = "program " + dec(static_cast<std::size_t>(firstProgram)) + " resolves to articulation " +
           dec(articulation) + ", past the bank's " + dec(bank.articulations.size()) + " articulation(s)";
    return false;
  }
  const AkaoArticulation& art = bank.articulations[articulation];
  // Prefer direct `sourcePcm` when available (preserves decimated FM-to-sample rates without a
  // lossy SPU-ADPCM decode/upsample round-trip).
  if (articulation < bank.sourcePcm.size() && !bank.sourcePcm[articulation].pcm.empty()) {
    const AkaoBank::SourcePcm& spcm = bank.sourcePcm[articulation];
    out->firstProgram = firstProgram;
    out->articulation = articulation;
    out->startOffset = 0;
    out->psxBytes = 0;
    out->storedRateHz = spcm.sampleRate > 0 ? spcm.sampleRate
                        : (art.storedRateHz > 0 ? art.storedRateHz : 44100u);
    out->unityKey = spcm.rootKey >= 0 ? spcm.rootKey : art.unityKey;
    out->fineTuneCents = spcm.tuneCents;
    out->looped = spcm.looped && (spcm.loopEnd == 0 || spcm.loopEnd > spcm.loopStart + 1u) &&
                  spcm.loopStart < spcm.pcm.size();
    out->loopSample = out->looped ? static_cast<std::size_t>(spcm.loopStart) : 0u;
    out->fromSourcePcm = true;
    return true;
  }
  SampleSection section;
  if (!sectionOwning(bank, art.spuStart, &section)) {
    *why = "articulation " + dec(articulation) + " starts at SPU " + aramText(art.spuStart) +
           ", which no sample section of the source bank covers";
    return false;
  }
  const std::uint32_t startOffset = art.spuStart - section.spuDest;
  if (startOffset >= section.samples.size()) {
    *why = "articulation " + dec(articulation) + "'s start is past the end of its sample section";
    return false;
  }
  const std::uint32_t endAddress = sectionEndFor(bank, section, art.spuStart);
  if (endAddress <= art.spuStart) {
    *why = "articulation " + dec(articulation) +
           " has no bytes: the next articulation's start is at or before its own";
    return false;
  }
  // THE PAYLOAD IS WHOLE PSX BLOCKS. A record that ended mid-block cannot be decoded, so any residual is
  // dropped and the truncation is named rather than decoded as noise.
  const std::uint32_t rawLength = endAddress - art.spuStart;
  const std::uint32_t length = (rawLength / kPsxBlockBytes) * kPsxBlockBytes;
  if (length < kPsxBlockBytes) {
    *why = "articulation " + dec(articulation) + "'s payload is " + dec(rawLength) +
           " byte(s), shorter than one 16-byte PSX ADPCM block";
    return false;
  }
  const std::uint32_t blocks = length / kPsxBlockBytes;
  std::size_t loopSample = 0;
  bool looped = false;
  // THE LOOP IS THE ARTICULATION'S OWN ADDRESS, BLOCK-ALIGNED. `spuLoop` is an absolute SPU byte address; a
  // PSX repeat address is a 16-byte block address, so its sample offset is 28 per block. A loop at or before
  // the sample's start (or at/inside the last block with no room to repeat) is a one-shot.
  if (art.spuLoop > art.spuStart && art.spuLoop < endAddress) {
    const std::uint32_t loopBytes = art.spuLoop - art.spuStart;
    const std::uint32_t loopBlocks = loopBytes / kPsxBlockBytes;
    const std::size_t candidate = static_cast<std::size_t>(loopBlocks) * kPsxSamplesPerBlock;
    const std::size_t totalSamples = static_cast<std::size_t>(blocks) * kPsxSamplesPerBlock;
    if (loopBlocks > 0 && candidate < totalSamples) {
      loopSample = candidate;
      looped = true;
    }
  }
  out->firstProgram = firstProgram;
  out->articulation = articulation;
  out->startOffset = startOffset;
  out->psxBytes = length;
  out->loopSample = loopSample;
  out->looped = looped;
  out->storedRateHz = art.storedRateHz != 0 ? art.storedRateHz : static_cast<std::uint32_t>(kPsxNativeRate);
  out->unityKey = art.unityKey;
  out->fineTuneCents = art.fineTuneCents;
  return true;
}

// =============================================================================
// 5. FREE ARAM: THE TARGET SNAPSHOT'S OWN DIRECTORY SAYS WHAT THE DRIVER OWNS
// =============================================================================
struct AddressRange {
  std::uint32_t start = 0;
  std::uint32_t end = 0;  // exclusive
};

struct WalkedSample {
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  bool complete = false;
};

// The directory gives a start, never an end, so the END flag (header bit 0) terminates the walk - the same
// rule `snes_sample_transplant.cpp` and `extractSnesBrrBankFromSpc` use. The echo ring is the stop: a slot
// the game never wrote can point into it and "walk" to a plausible END inside the previous moment's echo.
bool walkAramSample(std::span<const std::uint8_t> aram, std::uint32_t start, std::uint32_t stop,
                    WalkedSample* out) {
  if (start == kUnsetEntryLow || start == kUnsetEntryHigh) return false;
  if (start >= stop || start >= aram.size()) return false;
  std::uint32_t pos = start;
  std::uint32_t blocks = 0;
  while (pos + kBrrBlockBytes <= aram.size() && pos < stop) {
    const std::uint8_t header = aram[pos];
    pos += kBrrBlockBytes;
    ++blocks;
    if ((header & 1u) != 0u) {
      if (pos > stop) return false;  // the END block itself runs into the echo ring: not a sample
      out->start = start;
      out->length = blocks * kBrrBlockBytes;
      out->complete = true;
      return true;
    }
    if (blocks > 0x2000u) return false;  // ~64 KiB of blocks: not a sample
  }
  return false;
}

struct BaseLayout {
  std::vector<AddressRange> occupied;       // the resident set: never written
  std::vector<AddressRange> targetSamples;  // the base's own per-song samples: reclaimable
  std::vector<AddressRange> free;           // the spans a copy may use, [start, end)
  std::uint32_t bankStart = 0;
  std::uint32_t stop = 0;  // one past the last writable address (the echo ring, or 64 KiB)
  std::uint32_t echoBase = 0;
  std::uint32_t directoryBase = 0;
};

std::optional<BaseLayout> readBaseLayout(const snes::SpcSnapshot& base, const TargetFacts& facts,
                                         int firstSlot, int slotCount, std::string* why) {
  BaseLayout layout;
  const auto aram = base.aram();
  const auto dsp = base.dsp();
  layout.directoryBase = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  layout.echoBase = static_cast<std::uint32_t>(dsp[0x6Du]) << 8;
  layout.stop = layout.echoBase != 0u ? layout.echoBase : kAramSize;
  if (layout.directoryBase + kDirEntryBytes * 256u > aram.size()) {
    *why = "its DSP directory page (register $5D = " +
           aramText(static_cast<std::uint32_t>(dsp[0x5Du]) << 8) + ") lies outside its ARAM";
    return std::nullopt;
  }

  const auto entryStart = [&aram, &layout](int slot) {
    const std::size_t at = static_cast<std::size_t>(layout.directoryBase) +
                           static_cast<std::size_t>(kDirEntryBytes) * static_cast<std::size_t>(slot);
    return static_cast<std::uint32_t>(aram[at] | (aram[at + 1u] << 8));
  };

  // THE TRUSTED SLOTS: the resident set and the driver's own song window. Slots outside those ranges are
  // whatever the driver left there - most point into the echo ring - so they are neither "occupied" nor
  // "free": ignoring them is what keeps a stale entry from shrinking the region.
  std::vector<int> trusted;
  for (int slot = 0; slot < facts.residentSlotCount; ++slot) trusted.push_back(slot);
  for (int slot = firstSlot; slot < firstSlot + slotCount; ++slot) trusted.push_back(slot);

  std::vector<WalkedSample> walked;
  for (const int slot : trusted) {
    WalkedSample sample;
    if (!walkAramSample(aram, entryStart(slot), layout.stop, &sample)) continue;
    walked.push_back(sample);
    const AddressRange range{sample.start, sample.start + sample.length};
    if (slot < facts.residentSlotCount) {
      layout.occupied.push_back(range);
    } else {
      layout.targetSamples.push_back(range);
    }
  }
  if (walked.empty()) {
    *why = "its sample directory names no BRR stream in the range it trusts (resident slots 0..7 and window " +
           dec(static_cast<std::size_t>(firstSlot)) + ".." +
           dec(static_cast<std::size_t>(firstSlot + slotCount - 1)) + ")";
    return std::nullopt;
  }
  layout.bankStart = walked.front().start;
  for (const WalkedSample& sample : walked) layout.bankStart = std::min(layout.bankStart, sample.start);
  if (layout.bankStart < facts.songFloor) {
    *why = "its first sample starts at " + aramText(layout.bankStart) + ", below this driver's own song/data "
           "floor " + aramText(facts.songFloor) +
           "; the sample bank and the driver's data cannot be told apart there, so nothing is written";
    return std::nullopt;
  }
  if (layout.bankStart >= layout.stop) {
    *why = "its first sample start " + aramText(layout.bankStart) + " is at or above the echo ring " +
           aramText(layout.stop) + ", so there is no room below the echo to place a sample";
    return std::nullopt;
  }
  std::sort(layout.occupied.begin(), layout.occupied.end(),
            [](const AddressRange& a, const AddressRange& b) { return a.start < b.start; });
  std::sort(layout.targetSamples.begin(), layout.targetSamples.end(),
            [](const AddressRange& a, const AddressRange& b) { return a.start < b.start; });

  // THE WRITABLE SPANS: the base's dead song bank, minus the resident samples (a cross-SNES export measured
  // that those are the only bytes not owned by the driver; see snes_sample_transplant.cpp).
  std::uint32_t cursor = layout.bankStart;
  for (const AddressRange& resident : layout.occupied) {
    if (resident.end <= cursor) continue;
    if (resident.start <= cursor) {
      cursor = std::max(cursor, resident.end);
      continue;
    }
    if (resident.start > cursor) layout.free.push_back({cursor, resident.start});
    cursor = std::max(cursor, resident.end);
  }
  if (cursor < layout.stop) layout.free.push_back({cursor, layout.stop});
  return layout;
}

std::uint32_t alignUp16(std::uint32_t value) { return (value + 15u) & ~15u; }

}  // namespace

// =============================================================================
// THE ENTRY POINT
// =============================================================================
Ps1TranscodeResult transcodePs1SamplesToBrr(const Ps1TranscodeOptions& options) {
  Ps1TranscodeResult result;
  const auto fail = [&result](std::string why) -> Ps1TranscodeResult& {
    result.error = std::move(why);
    result.baseSpc.clear();
    result.samples.clear();
    result.programMap.clear();
    result.diagnostics.clear();
    return result;
  };

  TargetFacts facts;
  int firstSlot = 0;
  int slotCount = 0;
  if (!targetFactsFor(options.targetDriverId, &facts) ||
      !snesTargetDirectoryWindow(options.targetDriverId, &firstSlot, &slotCount)) {
    return fail("PS1 -> SNES sample transcode: '" + std::string(options.targetDriverId) +
                "' is not a supported AKAO SNES output driver (ff4, ff5, ff6, ct, rd)");
  }
  if (options.sequence == nullptr) {
    return fail("PS1 -> SNES sample transcode: no baked sequence was supplied, so there is no program set to "
                "encode samples for");
  }
  if (options.sourceBank == nullptr || options.sourceBank->articulations.empty()) {
    return fail("PS1 -> SNES sample transcode: no source sample bank was supplied, so the PS1 samples cannot "
                "be read; refusing rather than exporting the target game's samples");
  }
  if (options.targetBaseSpc.empty()) {
    return fail("PS1 -> SNES sample transcode: no target base snapshot was supplied, so there is no ARAM to "
                "write the encoded samples into");
  }
  const auto baseParsed = snes::SpcSnapshot::fromBytes(options.targetBaseSpc);
  if (!baseParsed.ok()) {
    return fail("PS1 -> SNES sample transcode: the target base snapshot could not be read (" +
                baseParsed.error.detail + ")");
  }
  std::string layoutWhy;
  auto layout = readBaseLayout(baseParsed.value, facts, firstSlot, slotCount, &layoutWhy);
  if (!layout.has_value()) {
    return fail("PS1 -> SNES sample transcode: the target base snapshot cannot take encoded samples: " +
                layoutWhy);
  }

  // ---- 1. THE PROGRAMS THE EXPORTED SONG WILL NAME ---------------------------------------------------
  const std::map<int, std::size_t> usedPrograms = scanUsedPrograms(*options.sequence, options.maxTracks);
  if (usedPrograms.empty()) {
    return fail("PS1 -> SNES sample transcode: the baked sequence writes no ProgramChange in its first " +
                dec(static_cast<std::size_t>(std::max(0, options.maxTracks))) +
                " track(s), so there is no PS1 sample to encode; refusing rather than exporting the target "
                "game's samples");
  }

  // ---- 2. PROGRAM -> ARTICULATION -> ONE COPY PER ARTICULATION ---------------------------------------
  const AkaoBank& bank = *options.sourceBank;
  std::vector<SourceSample> samples;
  std::map<std::size_t, std::size_t> indexByArticulation;  // articulation -> index in `samples`
  std::vector<int> programOrder;                           // every used program, ascending
  std::size_t sharedPrograms = 0;
  for (const auto& [program, count] : usedPrograms) {
    (void)count;
    const std::size_t articulation = bank.articulationForProgram(program);
    programOrder.push_back(program);
    const auto existing = indexByArticulation.find(articulation);
    if (existing != indexByArticulation.end()) {
      ++sharedPrograms;
      continue;
    }
    SourceSample sample;
    std::string why;
    if (!readSourceSample(bank, articulation, program, &sample, &why)) {
      return fail("PS1 -> SNES sample transcode: program " + dec(static_cast<std::size_t>(program)) +
                  " cannot be sourced: " + why + "; refusing rather than exporting the target game's samples");
    }
    indexByArticulation.emplace(articulation, samples.size());
    samples.push_back(std::move(sample));
  }

  // ---- 3. TARGET DIRECTORY SLOTS: THE DRIVER'S WINDOW, NEVER A TRUNCATION -----------------------------
  if (samples.size() > static_cast<std::size_t>(slotCount)) {
    return fail("PS1 -> SNES sample transcode: this sequence sounds " + dec(samples.size()) +
                " distinct PS1 sample(s), but " + facts.label + " addresses only " +
                dec(static_cast<std::size_t>(slotCount)) + " song sample slots (directory " +
                dec(static_cast<std::size_t>(firstSlot)) + ".." +
                dec(static_cast<std::size_t>(firstSlot + slotCount - 1)) +
                "); the remaining " + dec(samples.size() - static_cast<std::size_t>(slotCount)) +
                " sample(s) have nowhere to go, so nothing was written");
  }
  std::vector<bool> taken(static_cast<std::size_t>(slotCount), false);
  std::size_t remappedFromCaller = 0;
  for (SourceSample& sample : samples) {
    std::optional<int> chosen;
    const auto supplied = options.programMap.find(sample.firstProgram);
    if (supplied != options.programMap.end()) {
      const int slot = supplied->second;
      if (slot >= firstSlot && slot < firstSlot + slotCount &&
          !taken[static_cast<std::size_t>(slot - firstSlot)]) {
        chosen = slot;
      } else {
        ++remappedFromCaller;
      }
    }
    if (!chosen.has_value()) {
      for (int slot = firstSlot; slot < firstSlot + slotCount; ++slot) {
        if (taken[static_cast<std::size_t>(slot - firstSlot)]) continue;
        chosen = slot;
        break;
      }
    }
    if (!chosen.has_value()) {
      return fail("PS1 -> SNES sample transcode: the " + dec(samples.size()) +
                  " distinct PS1 sample(s) do not fit " + facts.label + "'s " +
                  dec(static_cast<std::size_t>(slotCount)) +
                  "-slot window; nothing was written");
    }
    sample.targetSlot = *chosen;
    taken[static_cast<std::size_t>(sample.targetSlot - firstSlot)] = true;
    ++result.slotsAssigned;
  }

  // ---- 3b. ABSOLUTE PITCH: present each sample's natural rate to the driver at its Kref -----------------
  //
  // A sample written at 32 kHz plays its recorded pitch when the driver's pitch register is 4096, i.e. at
  // the driver's natural-rate key Kref - but the source bank's natural-rate key is per articulation. The
  // fix is a resample of each used sample by 2^((Kref - naturalKey)/12): a sample whose articulation
  // sounds its natural pitch 5 semitones above Kref is encoded 5 semitones faster, so the driver's note
  // law (which is fixed) plays it at the pitch the PS1 driver would have. The writer then keeps the
  // driver's unity tuning byte 0x00 for every slot - no per-slot tuning byte can express shifts beyond
  // -6..+7 semitones, and most PS1 bank articulations lie outside that window.
  double driverNaturalRateKey = 0.0;
  const bool pitchCorrectionAvailable = targetNaturalRateKey(options.targetDriverId, &driverNaturalRateKey);
  for (SourceSample& sample : samples) {
    const double naturalKey = static_cast<double>(sample.unityKey) - sample.fineTuneCents / 100.0;
    if (!pitchCorrectionAvailable) continue;
    // THE SPLIT BETWEEN THE RESAMPLE AND THE DRIVER'S TUNING BYTE. The driver's byte expresses roughly
    // -1200..+700 cents (scale 0.5..1.496), so a slot whose instrument-unity offset fits that window gets
    // NO resample at all - its PITCH register then really is 4096*2^((K - sourceUnity)/12), which is both
    // the cheapest and the most faithful form. Only the remainder (the offsets tens of semitones wide,
    // measured on four of the nine used slots here) is paid by a resample.
    sample.totalPitchCents = (driverNaturalRateKey - naturalKey) * 100.0;
    const double byteTargetCents = std::clamp(sample.totalPitchCents, -1100.0, 600.0);
    const double shiftCents = sample.totalPitchCents - byteTargetCents;
    sample.targetRateHz = kSdspRate * std::pow(2.0, -shiftCents / 1200.0);
    sample.pitchShiftCents = static_cast<int>(std::lround(shiftCents));
    // A shift this large is a corrupted articulation record, not a note offset: refuse by name rather than
    // encode silence or noise at an absurd rate.
    if (!(sample.targetRateHz >= kMinPitchCorrectedRate && sample.targetRateHz <= kMaxPitchCorrectedRate)) {
      return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) + " (program " +
                  dec(static_cast<std::size_t>(sample.firstProgram)) + ") has a natural-rate key " +
                  std::to_string(naturalKey) + ", which the " + facts.label + " driver's Kref of " +
                  std::to_string(driverNaturalRateKey) + " would need a resample rate of " +
                  std::to_string(sample.targetRateHz) + " Hz for; this is outside the supported " +
                  std::to_string(kMinPitchCorrectedRate) + ".." + std::to_string(kMaxPitchCorrectedRate) +
                  " Hz range, so the bank record is refused rather than encoded at a guessed pitch");
    }
  }

  // ---- 4. DECODE, RESAMPLE, ENCODE -------------------------------------------------------------------
  struct EncodedSample {
    SourceSample source;
    std::vector<std::uint8_t> blocks;
    std::size_t pcmSamples = 0;
    std::size_t loopBlock = 0;
    bool looped = false;
    double snrDb = 0.0;
    std::uint32_t address = 0;
    std::uint32_t loopAddress = 0;
  };
  std::vector<EncodedSample> encoded;
  encoded.reserve(samples.size());
  std::size_t totalBrrBytes = 0;
  for (SourceSample& sample : samples) {
    if (sample.fromSourcePcm && targetUsesTuningWord(options.targetDriverId)) {
      const AkaoBank::SourcePcm& spcm = bank.sourcePcm[sample.articulation];
      const std::size_t endIdx =
          (spcm.looped && spcm.loopEnd > spcm.loopStart && spcm.loopEnd <= spcm.pcm.size())
              ? static_cast<std::size_t>(spcm.loopEnd)
              : spcm.pcm.size();
      std::vector<std::int16_t> workPcm(spcm.pcm.begin(),
                                        spcm.pcm.begin() + static_cast<std::ptrdiff_t>(endIdx));
      double workRate = std::clamp<double>(static_cast<double>(sample.storedRateHz), 4000.0, 48000.0);
      std::int64_t workLoop =
          (sample.looped && sample.loopSample < workPcm.size())
              ? static_cast<std::int64_t>(sample.loopSample)
              : -1;
      // Downsample oversized non-FM clips (e.g. 44.1 kHz DAC drums) so they fit SNES ARAM.
      if (workRate > 32000.0 || (!sample.looped && workPcm.size() > 8000u && workRate > 16000.0)) {
        const double capRate = (!sample.looped && workPcm.size() > 8000u) ? 16000.0 : 22050.0;
        const double targetR = std::min(workRate, capRate);
        if (targetR < workRate - 1.0) {
          std::vector<std::int16_t> ds = resamplePcm(workPcm, workRate, targetR, workLoop, workLoop >= 0);
          if (!ds.empty()) {
            if (workLoop >= 0) {
              workLoop = static_cast<std::int64_t>(
                  std::llround(static_cast<double>(workLoop) * (targetR / workRate)));
              if (workLoop < 0 || static_cast<std::size_t>(workLoop) >= ds.size()) workLoop = -1;
            }
            workPcm = std::move(ds);
            workRate = targetR;
          }
        }
      }
      const double naturalKey = static_cast<double>(sample.unityKey) - sample.fineTuneCents / 100.0;
      double neededScale = (workRate / kSdspRate) * std::pow(2.0, (69.0 - naturalKey) / 12.0);
      // If outside the 16-bit tuning word's [0.5, 1.496] window, shift via resampling.
      if (neededScale < 0.505 || neededScale > 1.490) {
        const double desiredTarget = (neededScale < 0.505) ? 0.55 : 1.45;
        const double rScale = neededScale / desiredTarget;
        const double newRate = std::clamp(workRate * rScale, 4000.0, 32000.0);
        if (std::abs(newRate - workRate) > 1.0) {
          std::vector<std::int16_t> rs = resamplePcm(workPcm, workRate, newRate, workLoop, workLoop >= 0);
          if (!rs.empty()) {
            if (workLoop >= 0) {
              workLoop = static_cast<std::int64_t>(
                  std::llround(static_cast<double>(workLoop) * (newRate / workRate)));
              if (workLoop < 0 || static_cast<std::size_t>(workLoop) >= rs.size()) workLoop = -1;
            }
            workPcm = std::move(rs);
            workRate = newRate;
            neededScale = (workRate / kSdspRate) * std::pow(2.0, (69.0 - naturalKey) / 12.0);
          }
        }
      }
      sample.targetRateHz = workRate;
      sample.tuningWord = snesTuningWordForScale(neededScale);
      sample.hasTuningWord = true;
      const BrrEncodeResult brr = encodeBrr(workPcm, workLoop, workLoop >= 0);
      if (brr.blocks.empty()) {
        return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                    " (sourcePcm) encoded to no BRR blocks; nothing was written");
      }
      EncodedSample out;
      out.source = sample;
      out.blocks = brr.blocks;
      out.pcmSamples = workPcm.size();
      out.loopBlock = brr.loopBlock;
      out.looped = brr.looped;
      out.snrDb = brr.snrDb;
      totalBrrBytes += out.blocks.size();
      encoded.push_back(std::move(out));
      continue;
    }
    SampleSection section;
    if (!sectionOwning(bank, bank.articulations[sample.articulation].spuStart, &section)) {
      return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                  "'s sample section disappeared between reading and encoding (the bank changed under the "
                  "call); nothing was written");
    }
    if (static_cast<std::size_t>(sample.startOffset) + sample.psxBytes > section.samples.size()) {
      return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                  "'s PSX payload runs past its sample section; nothing was written");
    }
    const std::span<const std::uint8_t> psx(section.samples.data() + sample.startOffset, sample.psxBytes);
    const std::vector<std::int16_t> pcm = decodeSpuAdpcm(psx);
    if (pcm.empty()) {
      return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                  "'s PSX payload decoded to no samples; nothing was written");
    }
    const double fromRate = static_cast<double>(sample.storedRateHz);
    // THE ABSOLUTE-PITCH RATE: kSdspRate when no target Kref is established (FF5/FF6, the old behaviour),
    // otherwise the rate that puts the sample's natural pitch at the target driver's Kref.
    std::vector<std::int16_t> resampled;
    std::int64_t resampledLoop = -1;
    std::int64_t loopForEncoder = -1;
    if (!pitchCorrectionAvailable && sample.looped && sample.loopSample < pcm.size() &&
        pcm.size() > static_cast<std::size_t>(sample.loopSample) + 1) {
      HardwareLoopAlignOptions alignOpts;
      alignOpts.sourceRate = fromRate;
      alignOpts.preferredRate = sample.targetRateHz;
      alignOpts.blockSamples = akseq::play::kSnesBrrSamplesPerBlock;
      alignOpts.maxCopies = 8;
      const HardwareLoopAlignResult aligned =
          alignLoopedPcmForHardwareBlock(pcm, static_cast<std::size_t>(sample.loopSample), alignOpts);
      if (!aligned.pcm.empty()) {
        resampled = aligned.pcm;
        resampledLoop = static_cast<std::int64_t>(aligned.loopStart);
        loopForEncoder = resampledLoop;
      }
    }
    if (resampled.empty()) {
      resampled = resamplePcm(pcm, fromRate, sample.targetRateHz,
                              sample.looped ? static_cast<std::int64_t>(sample.loopSample) : -1,
                              sample.looped);
      if (resampled.empty()) {
        return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                    " resampled to no samples; nothing was written");
      }
      if (sample.looped) {
        resampledLoop = static_cast<std::int64_t>(std::llround(
            static_cast<double>(sample.loopSample) * (sample.targetRateHz / fromRate)));
        if (resampledLoop < 0 || static_cast<std::size_t>(resampledLoop) >= resampled.size()) {
          resampledLoop = -1;  // the snap left no loop to make; the END flag then stays a one-shot
        }
        loopForEncoder = resampledLoop;
        if (pitchCorrectionAvailable && resampledLoop >= 0) {
          // THE LOOP BODY IS THE PITCH. A looped tone sounds at (rate / body length), and the S-DSP's
          // repeat address is a whole 16-sample BRR block, so the body can only be a block multiple. Round
          // the body the pitch correction asks for to the nearest block, then keep the encoder's own start
          // at (encoded length - body) so the realized body IS that multiple; the residual between the
          // rounded body and the ideal one is what the slot's tuning byte absorbs below.
          const double sourceBody = static_cast<double>(pcm.size()) - static_cast<double>(sample.loopSample);
          sample.loopBodyIdealSamples = sourceBody * (sample.targetRateHz / fromRate);
          const std::int64_t blocks =
              std::max<std::int64_t>(1, static_cast<std::int64_t>(std::llround(
                                           sample.loopBodyIdealSamples / kBrrSamplesPerBlock)));
          std::int64_t body = blocks * static_cast<std::int64_t>(kBrrSamplesPerBlock);
          if (body > static_cast<std::int64_t>(resampled.size())) {
            body = static_cast<std::int64_t>(resampled.size() / kBrrSamplesPerBlock) *
                   static_cast<std::int64_t>(kBrrSamplesPerBlock);
          }
          if (body <= 0) {
            return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                        " has a loop body too short to encode at the pitch-corrected rate; nothing was written");
          }
          sample.loopBodySamples = static_cast<double>(body);
          sample.loopPitchErrorCents =
              1200.0 * std::log2(sample.loopBodySamples / sample.loopBodyIdealSamples);
          // The byte's job: whatever the resample did not carry, plus the loop-block rounding residual.
          const double byteCents =
              (sample.totalPitchCents - sample.pitchShiftCents) + sample.loopPitchErrorCents;
          const std::optional<int> tuningByte = tuningByteForScale(std::pow(2.0, byteCents / 1200.0));
          if (!tuningByte.has_value()) {
            return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                        " needs its loop body " + std::to_string(sample.loopBodyIdealSamples) +
                        " sample(s) but the S-DSP's 16-sample loop granularity forces " +
                        std::to_string(sample.loopBodySamples) + " (" +
                        std::to_string(static_cast<int>(std::lround(sample.loopPitchErrorCents))) +
                        " cents); with the remainder of the absolute-pitch offset the " + facts.label +
                        " driver's per-slot tuning byte would have to be " +
                        std::to_string(byteCents / 100.0) + " semitones, outside its -12..+7 semitone range; "
                        "nothing was written");
          }
          sample.tuningByte = *tuningByte;
          loopForEncoder = static_cast<std::int64_t>(resampled.size()) - body;
        }
      }
    }
    const BrrEncodeResult brr =
        encodeBrr(resampled, loopForEncoder, sample.looped && loopForEncoder >= 0);
    if (brr.blocks.empty()) {
      return fail("PS1 -> SNES sample transcode: articulation " + dec(sample.articulation) +
                  " encoded to no BRR blocks; nothing was written");
    }
    EncodedSample out;
    out.source = sample;
    out.blocks = brr.blocks;
    out.pcmSamples = pcm.size();
    out.loopBlock = brr.loopBlock;
    out.looped = brr.looped;
    out.snrDb = brr.snrDb;
    totalBrrBytes += out.blocks.size();
    encoded.push_back(std::move(out));
  }

  // ---- 5. PLACEMENT IN THE BASE'S FREE ARAM ----------------------------------------------------------
  std::size_t availableBytes = 0;
  for (const AddressRange& range : layout->free) availableBytes += range.end - range.start;
  std::size_t neededBytes = 0;
  for (const EncodedSample& sample : encoded) {
    neededBytes += alignUp16(static_cast<std::uint32_t>(sample.blocks.size()));
  }
  if (neededBytes > availableBytes) {
    return fail("PS1 -> SNES sample transcode: " + dec(totalBrrBytes) + " byte(s) of encoded BRR (" +
                dec(neededBytes) + " with the 16-byte alignment) do not fit the target snapshot's free "
                "ARAM: the region a sample bank may use is " + aramText(layout->bankStart) + ".." +
                aramText(layout->stop - 1u) + " (" + dec(availableBytes) +
                " usable byte(s) after the eight resident samples), and the echo ring at " +
                aramText(layout->echoBase) + " cannot be moved; refusing rather than shipping a partial "
                "bank or the target game's samples");
  }
  for (EncodedSample& sample : encoded) {
    bool placed = false;
    for (AddressRange& range : layout->free) {
      const std::uint32_t address = alignUp16(range.start);
      const std::uint64_t end = static_cast<std::uint64_t>(address) + sample.blocks.size();
      if (end > range.end) continue;
      sample.address = address;
      sample.loopAddress = sample.looped
                               ? address + static_cast<std::uint32_t>(sample.loopBlock) * kBrrBlockBytes
                               : address;
      range.start = alignUp16(static_cast<std::uint32_t>(end));
      placed = true;
      break;
    }
    if (!placed) {
      return fail("PS1 -> SNES sample transcode: the target snapshot's free ARAM is too fragmented for " +
                  dec(sample.blocks.size()) + " contiguous byte(s) at ARAM " +
                  aramText(layout->bankStart) + ".." + aramText(layout->stop - 1u) + " (" +
                  dec(availableBytes) + " byte(s) in total); refusing rather than writing a partial bank");
    }
  }

  // ---- 6. THE WRITE, ON A COPY, IN ONE PASS ----------------------------------------------------------
  std::vector<std::uint8_t> edited(options.targetBaseSpc.begin(), options.targetBaseSpc.end());
  const std::size_t aramBase = snes::kSpcAramOffset;
  for (const EncodedSample& sample : encoded) {
    std::memcpy(edited.data() + aramBase + sample.address, sample.blocks.data(), sample.blocks.size());
    const std::size_t entry = aramBase + static_cast<std::size_t>(layout->directoryBase) +
                              static_cast<std::size_t>(kDirEntryBytes) *
                                  static_cast<std::size_t>(sample.source.targetSlot);
    edited[entry] = static_cast<std::uint8_t>(sample.address & 0xFFu);
    edited[entry + 1u] = static_cast<std::uint8_t>((sample.address >> 8) & 0xFFu);
    edited[entry + 2u] = static_cast<std::uint8_t>(sample.loopAddress & 0xFFu);
    edited[entry + 3u] = static_cast<std::uint8_t>((sample.loopAddress >> 8) & 0xFFu);
  }

  // THE ABSOLUTE-PITCH TUNING BYTES TRAVEL IN THE SNAPSHOT ITSELF for FF4: the driver's ProgramChange
  // handler reads the byte at `$FF00 + operand` as a pitch scale, and the per-slot value this module
  // computed (unity 0x00 where the loop body fits the ideal, or the byte that absorbs the 16-sample loop
  // residual) is written into the edited base's own table. The FF4 writer keeps a base byte it is not
  // told to override, so no extra wiring is needed for this to reach the file; `slotTuning` is returned
  // as well so a caller can inspect or override it.
  if (options.targetDriverId == "ff4" && pitchCorrectionAvailable) {
    for (const EncodedSample& sample : encoded) {
      edited[aramBase + 0xFF00u + static_cast<std::size_t>(sample.source.targetSlot)] =
          static_cast<std::uint8_t>(sample.source.tuningByte);
    }
  }

  // EVERY OTHER WINDOW SLOT POINTED AT NOTHING, so no program the exported song does not write can reach the
  // target game's samples (or a half-overwritten one). This is the "ONLY the used samples" half of the rule,
  // and it is why the write above may reuse the base's own sample bytes.
  std::size_t zeroed = 0;
  for (int slot = firstSlot; slot < firstSlot + slotCount; ++slot) {
    if (taken[static_cast<std::size_t>(slot - firstSlot)]) continue;
    const std::size_t entry = aramBase + static_cast<std::size_t>(layout->directoryBase) +
                              static_cast<std::size_t>(kDirEntryBytes) * static_cast<std::size_t>(slot);
    if (edited[entry] == 0u && edited[entry + 1u] == 0u && edited[entry + 2u] == 0u &&
        edited[entry + 3u] == 0u) {
      continue;
    }
    edited[entry] = 0u;
    edited[entry + 1u] = 0u;
    edited[entry + 2u] = 0u;
    edited[entry + 3u] = 0u;
    ++zeroed;
  }

  // THE DIRECTORY ENTRY IS THE S-DSP'S OWN TWO WORDS: `(start, loop) u16 LE`, four bytes per slot. That is
  // this project's model of the format (`akao_snes_v5_bank.h`: `kFf5DirEntryBytes = 4 // (start, loop) u16
  // LE`), it is what the cross-SNES transplant writes, and it is what the hardware reads - a DIR entry has
  // NO pitch word and NO flags word. The "pitch $1000 / natural rate" the transcode promises is therefore
  // carried by the ENCODED SAMPLE (it is written at the S-DSP's own 32000 Hz, so the driver's note tuning
  // plays it at its original pitch), not by a register word; nothing from the replaced slot's sample is
  // inherited because both words are overwritten above.

  // ---- 7. THE REPORT ---------------------------------------------------------------------------------
  result.samples.clear();
  double minSnr = 1000.0;
  double sumSnr = 0.0;
  std::size_t loops = 0;
  for (const EncodedSample& sample : encoded) {
    Ps1BrrSample out;
    out.program = sample.source.firstProgram;
    out.articulation = static_cast<int>(sample.source.articulation);
    out.psxBytes = sample.source.psxBytes;
    out.pcmSamples = sample.pcmSamples;
    out.brrBytes = sample.blocks.size();
    out.targetAddress = sample.address;
    out.loopAddress = sample.loopAddress;
    out.targetSlot = sample.source.targetSlot;
    out.looped = sample.looped;
    out.loopFromImage = sample.looped;  // the loop start came from the articulation read out of the source
    out.snrDb = sample.snrDb;
    out.sourceUnityKey = sample.source.unityKey;
    out.sourceFineTuneCents = sample.source.fineTuneCents;
    out.encodedRateHz = sample.source.targetRateHz;
    out.pitchShiftCents = sample.source.pitchShiftCents;
    out.tuningByte = sample.source.tuningByte;
    out.tuningWord = sample.source.tuningWord;
    out.hasTuningWord = sample.source.hasTuningWord;
    out.loopBodySamples = sample.source.loopBodySamples;
    out.loopBodyIdealSamples = sample.source.loopBodyIdealSamples;
    out.loopPitchErrorCents = sample.source.loopPitchErrorCents;
    if (pitchCorrectionAvailable) result.slotTuning[sample.source.targetSlot] = sample.source.tuningByte;
    if (sample.looped) ++loops;
    minSnr = std::min(minSnr, sample.snrDb);
    sumSnr += sample.snrDb;
    result.samples.push_back(std::move(out));
  }
  result.bytesWritten = totalBrrBytes;
  result.slotsZeroed = zeroed;

  // EVERY USED PROGRAM GETS ITS OPERAND, including the ones that share an articulation's copy.
  result.programMap = options.programMap;
  for (const int program : programOrder) {
    const std::size_t articulation = bank.articulationForProgram(program);
    const auto index = indexByArticulation.find(articulation);
    if (index == indexByArticulation.end()) continue;
    result.programMap[program] = samples[index->second].targetSlot;
  }

  // THE OPERAND CONVENTION, stated with its evidence because the writer trusts this map completely.
  if (options.targetDriverId == "ff4") {
    result.diagnostics.push_back(
        "PS1 -> SNES operand convention: FF4's writer copies each programMap value into the `$DB` operand "
        "byte (ff4_spc_encode.cpp case 0xA1) and the FF4 driver reads `$DB 0x40+k` as its per-song manifest "
        "slot k / SRCN, so every value here is the TARGET S-DSP DIRECTORY SLOT itself (0x40..0x4F) - the "
        "same convention the writer's own warning states ('a value below 0x40 selects a resident boot "
        "sample ... supply programMap (model program -> 0x40 + sample-directory slot)'). No value is below "
        "0x40, so the exported file writes no resident-boot-sample operand");
  } else if (options.targetDriverId == "ff5") {
    result.diagnostics.push_back(
        "PS1 -> SNES operand convention: FF5's writer writes `$EA <programMap value>` (ff5_spc_encode.cpp "
        "case 0xA1) and the V3 driver's operand is the SRCN/sample slot, so every value here is the TARGET "
        "S-DSP DIRECTORY SLOT itself (window " + dec(static_cast<std::size_t>(firstSlot)) + ".." +
        dec(static_cast<std::size_t>(firstSlot + slotCount - 1)) + ")");
  } else {
    result.diagnostics.push_back(
        "PS1 -> SNES operand convention: FF6's writer writes `$DC <programMap value>` (ff6_spc_encode.cpp "
        "case 0xA1: \"the operand IS the sample slot (FF6 writes it straight into SRCN)\"), so every value "
        "here is the TARGET S-DSP DIRECTORY SLOT itself (window " +
        dec(static_cast<std::size_t>(firstSlot)) + ".." +
        dec(static_cast<std::size_t>(firstSlot + slotCount - 1)) + ")");
  }

  {
    std::size_t psxBytesTotal = 0;
    std::size_t pcmSamplesTotal = 0;
    for (const Ps1BrrSample& sample : result.samples) {
      psxBytesTotal += sample.psxBytes;
      pcmSamplesTotal += sample.pcmSamples;
    }
    char line[640];
    std::snprintf(line, sizeof line,
                  "PS1 -> SNES sample transcode: %u used program(s) -> %u distinct articulation(s) -> %u BRR "
                  "sample(s); %u byte(s) of PSX ADPCM decoded to %u sample(s) at the articulation's stored "
                  "rate, resampled for the target driver's natural-rate key (see the absolute-pitch lines) "
                  "and encoded as %u byte(s) of BRR written into %s's "
                  "ARAM %s..%s (window %d..%d, DIR page %s, echo ring %s); %u loop start(s) read from the "
                  "articulation record, min SNR %.1f dB, mean %.1f dB; %u unused window slot(s) zeroed so no "
                  "program can reach the target game's samples; no sample was copied from the target library",
                  static_cast<unsigned>(programOrder.size()), static_cast<unsigned>(samples.size()),
                  static_cast<unsigned>(encoded.size()), static_cast<unsigned>(psxBytesTotal),
                  static_cast<unsigned>(pcmSamplesTotal), static_cast<unsigned>(totalBrrBytes), facts.label,
                  aramText(layout->bankStart).c_str(), aramText(layout->stop - 1u).c_str(), firstSlot,
                  firstSlot + slotCount - 1, aramText(layout->directoryBase).c_str(),
                  aramText(layout->echoBase).c_str(), static_cast<unsigned>(loops),
                  encoded.empty() ? 0.0 : minSnr,
                  encoded.empty() ? 0.0 : sumSnr / static_cast<double>(encoded.size()),
                  static_cast<unsigned>(zeroed));
    result.diagnostics.push_back(line);
  }
  // ABSOLUTE PITCH, per slot: the source articulation's natural-rate key, the target driver's Kref, and
  // the resample that makes the driver's fixed note law produce the PS1 driver's pitch. When a driver's
  // Kref is not established (FF5/FF6) this says so instead of pretending the output is tuned.
  for (const Ps1BrrSample& sample : result.samples) {
    const double naturalKey =
        static_cast<double>(sample.sourceUnityKey) - static_cast<double>(sample.sourceFineTuneCents) / 100.0;
    char line[560];
    std::string text;
    if (pitchCorrectionAvailable) {
      std::snprintf(
          line, sizeof line,
          "PS1 -> SNES absolute pitch: slot 0x%02X (program %d, articulation %d): source natural-rate key "
          "%.2f (unity %d, fine %+d cents); %s driver natural-rate key (Kref) is %.2f, offset %+.0f cents, "
          "of which the driver's tuning byte carries %+.0f and %s",
          sample.targetSlot, sample.program, sample.articulation, naturalKey, sample.sourceUnityKey,
          sample.sourceFineTuneCents, facts.label, driverNaturalRateKey,
          (driverNaturalRateKey - naturalKey) * 100.0,
          (driverNaturalRateKey - naturalKey) * 100.0 - sample.pitchShiftCents,
          sample.pitchShiftCents == 0 ? "no resample is applied"
                                      : (("the remainder is a resample to " +
                                          std::to_string(static_cast<int>(std::lround(sample.encodedRateHz))) +
                                          " Hz (" + std::to_string(sample.pitchShiftCents) + " cents)")
                                             .c_str()));
      text = line;
      if (sample.looped) {
        char loop[300];
        std::snprintf(loop, sizeof loop,
                      "; loop body %.1f sample(s) of the %.1f the pitch correction asks for (the S-DSP can "
                      "only hold whole 16-sample blocks: %+.1f cents), so this slot's tuning byte is 0x%02X",
                      sample.loopBodySamples, sample.loopBodyIdealSamples, sample.loopPitchErrorCents,
                      sample.tuningByte);
        text += loop;
      }
    } else {
      std::snprintf(
          line, sizeof line,
          "PS1 -> SNES absolute pitch: slot 0x%02X (program %d, articulation %d): source natural-rate key "
          "%.2f (unity %d, fine %+d cents); %s's natural-rate key is NOT established, so this sample was "
          "left at the S-DSP's 32000 Hz and its absolute pitch is unverified (the per-slot tuning byte this "
          "driver reads was not written either)",
          sample.targetSlot, sample.program, sample.articulation, naturalKey, sample.sourceUnityKey,
          sample.sourceFineTuneCents, facts.label);
      text = line;
    }
    result.diagnostics.push_back(std::move(text));
  }
  if (pitchCorrectionAvailable) {
    result.diagnostics.push_back(
        "PS1 -> SNES absolute pitch: every used sample's natural rate is presented to the " + std::string(facts.label) +
        " driver at its measured natural-rate key " + std::to_string(driverNaturalRateKey) +
        " (Kref). The split is reported per slot: where the instrument-unity offset fits the driver's "
        "per-slot tuning byte (-12..+7 semitones) the sample is NOT resampled and the live PITCH register "
        "really is 4096*2^((K - sourceUnity)/12); where it does not fit, the byte carries the part it can and "
        "a resample carries tens of semitones of remainder. The byte also absorbs the S-DSP's 16-sample "
        "loop-block residual (returned in slotTuning AND written into the base snapshot's own `$FF00 + "
        "operand` table, which the FF4 driver's ProgramChange handler reads)");
  } else {
    result.diagnostics.push_back(
        "PS1 -> SNES absolute pitch: " + std::string(facts.label) +
        "'s natural-rate key is not established, so samples keep the S-DSP's 32000 Hz natural rate and the "
        "report does NOT claim absolute pitch for this target; FF4 is the measured one (Kref = 69)");
  }
  if (sharedPrograms > 0) {
    result.diagnostics.push_back(
        "PS1 -> SNES sample transcode: " + dec(sharedPrograms) +
        " further program(s) resolve to an articulation that was already encoded, and share its directory "
        "slot and operand");
  }
  if (remappedFromCaller > 0) {
    result.diagnostics.push_back(
        "PS1 -> SNES sample transcode: " + dec(remappedFromCaller) +
        " caller-supplied program-map slot(s) could not be honoured (outside the target window or already "
        "taken); those programs were assigned the lowest free window slot and their operands are returned "
        "in programMap");
  }
  result.diagnostics.push_back(
      "PS1 -> SNES sample transcode: each DIR entry was written as the S-DSP's two words (start, loop u16 "
      "LE) - the format has no pitch or flags word - and each sample was encoded at the S-DSP's own 32000 Hz "
      "so its natural rate is the driver's note-tuning reference");

  result.baseSpc = std::move(edited);
  result.error.clear();
  return result;
}

}  // namespace akseq::play

