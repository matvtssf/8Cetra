// Akao Sequencer -- the sample-bank extractor for games this build has no library for.
// See `snes_brr_bank.h` for the record structure, the calibration numbers and what is deliberately not
// claimed (the loop START is not in a cartridge record).

#include "akseq/codec/snes/snes_brr_bank.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // the .spc layout: ARAM and DSP register offsets

#include <algorithm>
#include <array>
#include <map>

namespace akseq::codec::snes {
namespace {

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

// ONE CANDIDATE RECORD AT `at`, by the shape a packed sample record has: a u16 length that is a whole
// number of 9-byte BRR blocks, and exactly the final block carrying the END flag. The shift field is NOT
// filtered: every 4-bit shift is a legal hardware value, and MEASURED, requiring <= 12 rejected real
// samples that use shift 13 (FF6 lost two, CT lost four -- the S-DSP treats 13..15 as 12).
bool recordLengthAt(std::span<const std::uint8_t> image, std::size_t at, std::uint32_t* lengthOut) {
  if (at + 2 > image.size()) return false;
  const std::uint32_t length = readU16(image, at);
  if (length < 18u || length % 9u != 0u) return false;
  if (at + 2u + length > image.size()) return false;
  const std::size_t payload = at + 2u;
  const std::size_t blocks = length / 9u;
  // CORE-08: the walk below is per candidate offset, so bound it. A real record is a packed sample --
  // hundreds of blocks at most -- and 4096 blocks (36 KB) is far above anything the cartridges contain.
  // The END flag in the last block is checked BEFORE walking, which makes the common non-record cheap.
  constexpr std::size_t kMaxRecordBlocks = 4096;
  if (blocks > kMaxRecordBlocks) return false;
  if ((image[payload + (blocks - 1) * 9u] & 1u) == 0u) return false;
  for (std::size_t b = 0; b < blocks; ++b) {
    const bool end = (image[payload + b * 9u] & 1u) != 0u;
    if (b + 1 == blocks) {
      if (!end) return false;  // the stream must terminate where the length says
    } else if (end) {
      return false;  // an END before the last block is not one record, it is a coincidence
    }
  }
  *lengthOut = length;
  return true;
}

struct Region {
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  std::size_t runCount = 0;
  std::size_t payloadBytes = 0;
};

// The chosen region's records, in image order and non-overlapping.
std::vector<std::pair<std::uint32_t, std::uint32_t>> recordsInRegion(
    const std::map<std::uint32_t, std::uint32_t>& records, const Region& region) {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
  std::uint32_t lastEnd = 0;
  for (const auto& [offset, length] : records) {
    if (offset < region.start) continue;
    if (offset >= region.end) break;
    // AN INNER MATCH IS NOT A SECOND SAMPLE. A valid-looking record can begin inside a longer one; the
    // outer record is the sample the encoder wrote, so anything starting before its end is dropped.
    if (offset < lastEnd) continue;
    out.emplace_back(offset, length);
    lastEnd = offset + 2u + length;
  }
  return out;
}

}  // namespace

SnesBrrBank extractSnesBrrBankFromRom(std::span<const std::uint8_t> rom) {
  SnesBrrBank out;
  out.source = "rom-records";
  if (rom.size() < 0x100000u) return out;

  // EVERY CANDIDATE RECORD, once. The map is ordered, which is what the chains and the region walk below
  // both rely on.
  std::map<std::uint32_t, std::uint32_t> records;
  std::size_t coveredUntil = 0;  // CORE-08: a candidate that starts inside an accepted record is skipped
  for (std::size_t at = 0; at + 2u < rom.size(); ++at) {
    if (at < coveredUntil) continue;
    std::uint32_t length = 0;
    if (recordLengthAt(rom, at, &length)) {
      records[static_cast<std::uint32_t>(at)] = length;
      coveredUntil = at + 2u + length;
    }
  }
  if (records.empty()) return out;

  // THE RECORDS A RECORD ENDS INTO. A chain start is an offset that no other record ends at, so the walk
  // below visits each maximal run exactly once however many records it holds.
  std::vector<std::uint32_t> endsInto;
  endsInto.reserve(records.size());
  for (const auto& [offset, length] : records) endsInto.push_back(offset + 2u + length);
  std::sort(endsInto.begin(), endsInto.end());

  std::vector<std::pair<std::uint32_t, std::uint32_t>> runs;  // (start, end)
  for (const auto& [offset, length] : records) {
    if (std::binary_search(endsInto.begin(), endsInto.end(), offset)) continue;
    std::size_t count = 0;
    std::uint32_t cursor = offset;
    while (true) {
      const auto it = records.find(cursor);
      if (it == records.end()) break;
      ++count;
      cursor = it->first + 2u + it->second;
      if (count > 4096u) break;  // a bound, so a pathological image cannot spin here
    }
    if (count >= kMinRunRecords) runs.emplace_back(offset, cursor);
  }
  if (runs.empty()) return out;

  // RUNS NEAR EACH OTHER ARE ONE REGION. The gap allowance is needed because the packed bank is not one
  // unbroken run -- FF6's has data between groups and CT's four shift-13 records interrupt it -- and
  // without it a third of both banks was lost.
  std::sort(runs.begin(), runs.end());
  std::vector<Region> regions;
  for (const auto& run : runs) {
    if (!regions.empty() && run.first <= regions.back().end + kRegionGapBytes) {
      regions.back().end = std::max(regions.back().end, run.second);
      ++regions.back().runCount;
      continue;
    }
    Region region;
    region.start = run.first;
    region.end = run.second;
    region.runCount = 1;
    regions.push_back(region);
  }

  // THE LARGEST REGION BY PAYLOAD BYTES IS THE INSTRUMENT BANK. An image can hold more than one packed
  // audio block; the largest is the game's sample bank, and using only it keeps a small coincidental run
  // elsewhere from adding noise instruments.
  std::size_t chosen = regions.size();
  for (std::size_t i = 0; i < regions.size(); ++i) {
    const auto inside = recordsInRegion(records, regions[i]);
    std::size_t bytes = 0;
    for (const auto& [offset, length] : inside) bytes += length;
    regions[i].payloadBytes = bytes;
    if (chosen == regions.size() || bytes > regions[chosen].payloadBytes) chosen = i;
  }
  if (chosen == regions.size()) return out;
  const Region& region = regions[chosen];
  const auto inside = recordsInRegion(records, region);
  if (inside.size() < kMinSamples) return out;

  out.samples.reserve(inside.size());
  for (const auto& [offset, length] : inside) {
    SnesBrrSample sample;
    sample.offset = offset + 2u;
    sample.lengthBytes = length;
    const std::uint8_t lastHeader = rom[sample.offset + length - 9u];
    sample.hasLoop = static_cast<std::uint8_t>((lastHeader & 2u) != 0u ? 1u : 0u);
    // NO LOOP OFFSET. A cartridge record stores the bytes and their end; the loop ADDRESS is the game's
    // DSP directory, built at run time. The builder chooses a start and says so.
    sample.loopOffset = 0;
    sample.loopIsRecorded = 0;
    out.samples.push_back(sample);
  }
  out.firstOffset = region.start;
  out.lastEnd = region.end;
  out.runCount = region.runCount;
  return out;
}

SnesBrrBank extractSnesBrrBankFromSpc(std::span<const std::uint8_t> spc, SpcDirectoryScope scope,
                                          std::uint16_t lastProgramSlot, bool residentLoopAtStartLoops) {
  SnesBrrBank out;
  out.source = "spc-directory";
  if (spc.size() < kSpcMinSize) return out;
  const std::span<const std::uint8_t> aram = spc.subspan(kSpcAramOffset, kSpcAramSize);
  const std::span<const std::uint8_t> dsp = spc.subspan(kSpcDspOffset, kSpcDspSize);

  // THE HARDWARE'S OWN DIRECTORY. Register $5D is the S-DSP's DIR: the page the directory sits in, each
  // entry a (start, loop) pair of ARAM addresses.
  const std::uint32_t dirBase = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  if (dirBase + 0x400u > kSpcAramSize) return out;

  // THE ECHO BUFFER IS NOT SAMPLE DATA. Register $6D (ESA) names the page the echo delay ring lives in; its
  // bytes are the previous moment's echo, and a directory slot the game never wrote can point into it and
  // walk to a plausible-looking END inside it. MEASURED on FF5's snapshots: 210 of 256 slots "walked"
  // successfully with no filter, and the entries beyond the 42 the driver uses all landed in the echo ring,
  // producing 37 instruments where the song loads 18. The register is the authority on what that region is.
  const std::uint32_t echoBase = static_cast<std::uint32_t>(dsp[0x6Du]) << 8;

  // A PACKED SAMPLE CHAIN is this route's anchor, for the same reason a run is the cartridge route's: the
  // game's loader copies samples back to back, so one sample's END is the next sample's START. A lone
  // length-looking entry proves nothing, and the directory page is not zeroed past the slots a game uses.
  // MEASURED against the snapshots: the longest chain reproduces the loaded set (18 samples for "101 Ahead on
  // our Way", 10 for "218 The Silent Beyond") where an unfiltered walk produced junk instruments.
  constexpr std::uint32_t kChainGapBytes = 64u;
  // THE LAST DIRECTORY SLOT THAT CAN BE A PROGRAM is the caller's (`lastProgramSlot`: V3 41, V4 47). The S-DSP's
  // SRCN operand is six bits, but a page entry above the DRIVER's range is debris: MEASURED, the old longest-
  // chain selector took slots 98/165/219 in FF6 "102 The Mines of Narshe", and two FF5 snapshots hold 0x5555
  // filler at 42..47 that walks to a valid END.

  struct Walked {
    std::uint32_t start = 0;
    std::uint32_t length = 0;
    std::uint32_t loop = 0;
    std::uint16_t slot = 0;
    std::uint8_t endHeader = 0;
  };
  std::vector<Walked> walked;
  for (std::uint32_t entry = 0; entry < 256u; ++entry) {
    const std::uint32_t start = readU16(aram, dirBase + entry * 4u);
    const std::uint32_t loop = readU16(aram, dirBase + entry * 4u + 2u);
    if (start == 0u || start == 0xFFFFu) continue;  // an unset entry, in either of the two spellings seen
    std::uint32_t cursor = start;
    std::uint32_t blocks = 0;
    std::uint8_t lastHeader = 0;
    bool ended = false;
    while (cursor + 9u <= kSpcAramSize) {
      const std::uint8_t header = aram[cursor];
      cursor += 9u;
      ++blocks;
      lastHeader = header;
      if ((header & 1u) != 0u) {
        ended = true;
        break;
      }
      if (blocks > 0x2000u) break;  // ~64 KiB of blocks: a run that long is not a sample
    }
    if (!ended || blocks == 0u) continue;
    const std::uint32_t length = blocks * 9u;
    if (echoBase >= 0x0200u && start + length > echoBase && echoBase < kSpcAramSize) continue;
    Walked w;
    w.start = start;
    w.length = length;
    w.loop = loop;
    w.slot = static_cast<std::uint16_t>(entry);
    w.endHeader = lastHeader;
    walked.push_back(w);
  }
  if (walked.empty()) return out;

  // ADDRESS ORDER, and (for the chain scope) one entry per distinct start, lowest slot first: the directory can
  // name the same start more than once and the chain is a property of the byte ranges, not of the slots. The
  // ALL-SLOTS scope keeps every duplicate-start entry: the hardware addresses the SLOT, and a second slot
  // naming the same bytes is a second program (`SnesBrrSample::dirSlot` carries which one).
  std::sort(walked.begin(), walked.end(), [](const Walked& a, const Walked& b) {
    if (a.start != b.start) return a.start < b.start;
    return a.slot < b.slot;
  });
  if (scope == SpcDirectoryScope::PackedChain) {
    walked.erase(std::unique(walked.begin(), walked.end(),
                             [](const Walked& a, const Walked& b) { return a.start == b.start; }),
                 walked.end());
  }

  std::vector<const Walked*> chosen;
  if (scope == SpcDirectoryScope::AllProgramSlots) {
    // EVERY SLOT THE HARDWARE CAN ADDRESS. See the header: the longest-chain selector lost the music bank on
    // 10 of 68 FF5 and 22 of 84 FF6 snapshots (their samples are not packed flush behind the boot block), and
    // the slots it DID pick beyond 47 were page debris. The directory names which samples the game's loader
    // placed; the slot bound is what separates them from the page's stale entries. Entries that begin inside
    // another accepted sample are KEPT: a second loop view of the same bytes is still its own SRCN slot with
    // its own loop point, and dropping it left that program with no row at all.
    for (const Walked& w : walked) {
      if (w.slot > lastProgramSlot) continue;
      chosen.push_back(&w);
    }
  } else {
    // THE LONGEST PACKED CHAIN, with entries that fall INSIDE an accepted sample skipped rather than treated
    // as a break. Both allowances are measured: FF5's directory lists some slots that begin inside another
    // sample's bytes (a second loop view of the same loaded sample), and a walk that simply took "the next
    // sorted entry" stopped at the first such alias and lost two thirds of the bank. Callers with per-song
    // evidence (the CT/BSGAME slot banks) rely on this selection, and `ct_snes` pins that parity.
    std::vector<const Walked*> bestChain;
    for (std::size_t i = 0; i < walked.size(); ++i) {
      std::vector<const Walked*> chain{&walked[i]};
      std::uint32_t end = walked[i].start + walked[i].length;
      for (std::size_t j = i + 1; j < walked.size(); ++j) {
        if (walked[j].start < end) continue;  // inside the current sample: not a next sample
        if (walked[j].start - end > kChainGapBytes) break;
        chain.push_back(&walked[j]);
        end = walked[j].start + walked[j].length;
      }
      if (chain.size() > bestChain.size()) bestChain = std::move(chain);
    }
    chosen = std::move(bestChain);
  }
  if (chosen.size() < kMinRunRecords) return out;

  std::uint32_t maxEnd = 0;
  for (const Walked* w : chosen) {
    SnesBrrSample sample;
    sample.offset = kSpcAramOffset + w->start;
    sample.lengthBytes = w->length;
    sample.dirSlot = static_cast<std::int32_t>(w->slot);
    // THE DIRECTORY'S CONVENTION, which is the same one docs/49 recorded for FF6: a loop INSIDE the stream
    // is a loop, and `loop >= end` means parked at the end (no loop). The END block's loop flag has to
    // agree: the hardware repeats only when bit 1 is set on it.
    //
    // `loop == start` IS A LOOP WHEN THAT BIT IS SET — FOR RESIDENT SLOTS ONLY, and only when the caller
    // asked (2026-11-08). The old `w->loop > w->start` classified every loop-at-start entry as unlooped;
    // FF5's eight resident slots carry exactly the loop-at-start-plus-repeat-bit shape on every snapshot,
    // and the hardware replays the whole sample for ever — the user's "SFX3 (the sample in The Battle's
    // channels 3/4 intro) is still not looped", measured as six 20 ms clicks per intro where spcplay
    // sustains a continuous buzz. FF6/CT keep the unlooped reading: docs/49's recorded convention for their
    // song sections, pinned byte-identical by the ct_snes cartridge/snapshot parity — their song-section
    // `loop == start` entries must not change, so the rule is opt-in and the caller turns it on for the
    // corpus where it is measured.
    const bool brrLoops = (w->endHeader & 2u) != 0u;
    const std::uint32_t end = w->start + w->length;
    const bool loopAtStartCounts =
        residentLoopAtStartLoops && w->slot < 8u;
    if (brrLoops && ((w->loop > w->start && w->loop < end) ||
                     (loopAtStartCounts && w->loop == w->start))) {
      sample.hasLoop = 1;
      sample.loopOffset = w->loop - w->start;
      sample.loopIsRecorded = 1;
    }
    out.samples.push_back(sample);
    if (end > maxEnd) maxEnd = end;
  }
  if (out.samples.size() < kMinSamples) {
    out.samples.clear();
    return out;
  }
  out.firstOffset = out.samples.front().offset;
  out.lastEnd = kSpcAramOffset + maxEnd;
  // HOW MANY CONTIGUOUS RUNS the chosen slots form, for the report's "one run" sentence: a loader that packed
  // its bank gives one; the snapshots the AllProgramSlots scope exists for give several, which is the fact
  // that used to be lost. The packed-chain scope is one run by construction.
  std::size_t runs = 1;
  if (scope == SpcDirectoryScope::AllProgramSlots) {
    for (std::size_t i = 1; i < chosen.size(); ++i) {
      const std::uint32_t previousEnd = chosen[i - 1]->start + chosen[i - 1]->length;
      if (chosen[i]->start >= previousEnd && chosen[i]->start - previousEnd > kChainGapBytes) ++runs;
    }
  }
  out.runCount = runs;
  return out;
}

}  // namespace akseq::codec::snes
