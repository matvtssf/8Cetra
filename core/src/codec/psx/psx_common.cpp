// Akao Sequencer — shared PlayStation input-driver support (see `psx_common.h`).
#include "akseq/codec/psx/psx_common.h"

#include "akseq/chip/spu_adsr.h"
#include "akseq/chip/spu_reverb.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace akseq::codec::psx {
namespace {

std::uint32_t align16(std::uint32_t value) noexcept { return (value + 15u) & ~15u; }

}  // namespace

void PsxImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

std::uint16_t reverbTypeForSonyHost(std::uint8_t rtype) noexcept {
  // Sony libsnd's `rtype` names (Off/Room/Studio A/B/C/Hall/Space/Echo/Delay/Pipe, docs/105 §2) against
  // the AKAO template indices. The AKAO set has no usable "Room" index (0 is "none" in the model), so
  // Room and Studio A both land on Studio Small; the rest map by name. Anything outside the ten Sony
  // names falls back to the AKAO default rather than leaving the song dry.
  switch (rtype) {
    case 0: return 0;  // Off
    case 1: return 1;  // Room -> the AKAO template set's smallest room (it has no Room index)
    case 2: return 1;  // Studio A -> Studio Small
    case 3: return 2;  // Studio B -> Studio Medium
    case 4: return 3;  // Studio C -> Studio Large
    case 5: return 4;  // Hall -> Hall
    case 6: return 5;  // Space -> Space Echo
    case 7: return 6;  // Echo -> Half Echo
    case 8: return 6;  // Delay -> Half Echo
    case 9: return 4;  // Pipe -> Hall
    default: return kPsxAkaoDefaultReverbType;
  }
}

std::uint16_t reverbTypeForSntpType(int type) noexcept {
  // The SNTp driver's own 36-entry table is not the AKAO template set (docs/102 §6). Its 0 is the
  // driver's first room ("off/room0" in the driver code), which is a ROOM preset rather than silence
  // (a song that wants no reverb simply sends no 0xA3 — CT's corpus sets 0xA3 on nearly every song), so
  // it maps onto the AKAO set's smallest room, Studio Small. Values that name an AKAO template carry
  // as-is; anything else uses the AKAO default. The caller reports the raw 0xA3 value.
  if (type == 0) return 1;
  if (type >= 1 && type <= 6) return static_cast<std::uint16_t>(type);
  return kPsxAkaoDefaultReverbType;
}

const char* psxReverbTypeName(std::uint16_t type) noexcept {
  if (type == 0) return "none";
  if (type < chip::spu::kReverbPresetCount) return chip::spu::kReverbPresets[type].name;
  return "unknown";
}

std::uint32_t findPsxLoopOffset(std::span<const std::uint8_t> sampleBytes) noexcept {
  // 16-byte PSX ADPCM blocks. BYTE 0 of a block is the shift/filter header and BYTE 1 is the flags
  // byte — the project's own decoder reads it there (`chip/spu_adpcm.h`: `parseHeader` reads bytes[1],
  // `Block{loopEnd = bit 0, loopRepeat = bit 1, loopStart = bit 2}`). The previous version read
  // block[0] and tested bit 1, which was wrong twice over: on ff5.psflib's VAG bodies block[0] is a
  // shift/filter byte, so it returned block 0 or 1 as the "loop" for nearly every sample. Measured
  // against the SPU oracle on the SNTp payloads: FF6 document 101a voice 0 logs lsa 24762 for ssa
  // 24650 (= +896 bytes) and nax wraps 25240 -> 24764, which is exactly the first block whose byte 1
  // has bit 2 (LOOP START) set — hardware confirmation, not a format-table reading.
  //
  // A sample LOOPS when a block sets LOOP START (bit 2); that block's byte offset is the loop point.
  // A sample that ENDs (bit 0) without ever setting LOOP START is one-shot and returns 0 ("no loop").
  for (std::size_t offset = 0; offset + 16 <= sampleBytes.size(); offset += 16) {
    const std::uint8_t flags = sampleBytes[offset + 1];
    if ((flags & 0x04u) != 0) return static_cast<std::uint32_t>(offset);
    if ((flags & 0x01u) != 0) return 0;  // END without a loop start: one-shot
  }
  return 0;
}

bool psxSampleLoops(std::span<const std::uint8_t> sampleBytes) noexcept {
  // Byte 1 of each 16-byte block is the flags byte (chip/spu_adpcm.h): bit 2 LOOP START, bit 0 END.
  // A loop exists when LOOP START is seen before the END block; the END block alone never means a loop.
  for (std::size_t offset = 0; offset + 16 <= sampleBytes.size(); offset += 16) {
    const std::uint8_t flags = sampleBytes[offset + 1];
    if ((flags & 0x04u) != 0) return true;
    if ((flags & 0x01u) != 0) return false;
  }
  return false;
}

PsxBankBuild buildPsxBank(const Image& image, std::span<const PsxSampleSpec> samples,
                          std::span<const PsxArtSpec> arts) {
  PsxBankBuild out;
  play::AkaoBank& bank = out.bank;

  // 1. Copy every sample body verbatim, 16-byte aligned. Both source families store raw PSX ADPCM,
  //    so no decode/re-encode happens here; only the addresses change (docs/104 §4.5).
  std::vector<std::uint32_t> sampleBufferOffset(samples.size(), 0);
  std::vector<std::uint32_t> sampleCopiedBytes(samples.size(), 0);
  std::vector<std::uint32_t> sampleLoopOffset(samples.size(), 0);
  std::vector<bool> sampleLoops(samples.size(), false);
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const PsxSampleSpec& spec = samples[i];
    if (spec.imageOffset > image.size()) continue;
    const std::size_t available = image.size() - spec.imageOffset;
    const std::size_t length = std::min<std::size_t>(spec.bytes, available);
    if (length == 0) continue;
    const auto at = align16(static_cast<std::uint32_t>(bank.samples.size()));
    if (bank.samples.size() < at) bank.samples.resize(at, 0);
    sampleBufferOffset[i] = at;
    sampleCopiedBytes[i] = static_cast<std::uint32_t>(length);
    auto src = image.bytes().subspan(spec.imageOffset, length);
    bank.samples.insert(bank.samples.end(), src.begin(), src.end());
    // THE LOOP IS THE SAMPLE'S OWN FLAG STREAM, unless the caller measured it and passed the address
    // (the SNTp path, whose engine marks the last bit-2 block rather than the first). `spec.loops` says
    // "expect a loop; find it in the flags" — it is not itself proof, because a VAB tone can name a
    // one-shot VAG and a one-shot looped sample must not be looped whole.
    std::uint32_t loopOffset = spec.loopOffset;
    bool loops = loopOffset > 0;
    if (!loops && spec.loops) {
      loops = psxSampleLoops(src);
      if (loops) loopOffset = findPsxLoopOffset(src);
    }
    sampleLoopOffset[i] = loopOffset;
    sampleLoops[i] = loops;
  }
  // Trailing alignment so the SPU transfer length is a multiple of 16.
  if (bank.samples.size() % 16 != 0) bank.samples.resize(align16(static_cast<std::uint32_t>(bank.samples.size())), 0);

  // 2. One articulation per source tone/record, in the caller's order = program number.
  bank.articulations.clear();
  bank.programMap.assign(arts.size(), -1);
  bank.programMapIsPerSong = true;
  bank.articulationNames.clear();
  out.origins.reserve(samples.size());
  std::vector<int> originIndex(samples.size(), -1);

  for (std::size_t i = 0; i < samples.size(); ++i) {
    if (sampleCopiedBytes[i] == 0) continue;
    PsxSampleOrigin origin;
    origin.sourceIndex = samples[i].sourceIndex;
    origin.sourceOffset = 0;
    origin.sourceLength = sampleCopiedBytes[i];
    origin.sourceLoopOffset = sampleLoopOffset[i];
    origin.bankStart = kPsxBankSpuBase + sampleBufferOffset[i];
    origin.bankLoop = origin.bankStart + sampleLoopOffset[i];
    origin.loops = sampleLoops[i];
    originIndex[i] = static_cast<int>(out.origins.size());
    out.origins.push_back(std::move(origin));
  }

  for (std::size_t a = 0; a < arts.size(); ++a) {
    const PsxArtSpec& spec = arts[a];
    play::AkaoArticulation articulation;
    if (spec.sampleIndex >= 0 && static_cast<std::size_t>(spec.sampleIndex) < samples.size()) {
      const int origin = originIndex[static_cast<std::size_t>(spec.sampleIndex)];
      if (origin >= 0) {
        PsxSampleOrigin& row = out.origins[static_cast<std::size_t>(origin)];
        articulation.spuStart = row.bankStart;
        articulation.spuLoop = row.loops ? row.bankLoop : row.bankStart;
        if (row.art < 0) {
          row.art = static_cast<int>(a);
          row.unityKey = spec.unityKey;
          row.fineTuneCents = spec.fineTuneCents;
          row.adsr1 = spec.adsr1;
          row.adsr2 = spec.adsr2;
        }
        row.arts.push_back(static_cast<int>(a));
      }
    }
    articulation.unityKey = spec.unityKey;
    articulation.fineTuneCents = static_cast<int>(std::lround(spec.fineTuneCents));
    articulation.adsr = chip::spu::EnvelopeRegister::fromRegister(
        (static_cast<std::uint32_t>(spec.adsr2) << 16) | spec.adsr1);
    articulation.adsrFields = play::fieldsFromRegister(articulation.adsr);
    articulation.storedRateHz = 44100;
    bank.programMap[a] = static_cast<std::int32_t>(a);
    bank.articulationNames.push_back(spec.label);
    bank.articulations.push_back(articulation);
  }

  bank.spuDest = kPsxBankSpuBase;
  bank.sampleOffsetInImage = 0;
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.articulationTableOffsetInImage = 0;
  return out;
}

}  // namespace akseq::codec::psx
