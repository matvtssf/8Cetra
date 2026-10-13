// Akao Sequencer — FF5 (AKAO SNES V3) instrument / sample bank index. See the header for the three
// corrections this file encodes, and for why `program == sample slot` with no mapping table.

#include "akseq/codec/snes/akao_snes_v5_bank.h"

#include <algorithm>
#include <cmath>

namespace akseq::codec::snes {
namespace {

[[nodiscard]] std::uint16_t readU16(const SpcFile& spc, std::uint32_t addr) noexcept {
  if (addr + 1 >= spc.aram.size()) {
    return 0xFFFF;
  }
  return static_cast<std::uint16_t>(spc.aram[addr] | (spc.aram[addr + 1] << 8));
}

}  // namespace

const char* ff5ProgramKindName(Ff5ProgramKind kind) noexcept {
  switch (kind) {
    case Ff5ProgramKind::SongSample: return "song sample (32..41)";
    case Ff5ProgramKind::Resident:   return "resident sample (0..7)";
    case Ff5ProgramKind::EmptySlot:  return "empty slot (8..31)";
    case Ff5ProgramKind::OutOfRange: return "out of range";
  }
  return "?";
}

// --- BRR -------------------------------------------------------------------------------------

Ff5BrrWalk ff5WalkBrr(const SpcFile& spc, std::uint16_t start, int maxBlocks) {
  Ff5BrrWalk walk;
  for (int b = 0; b < maxBlocks; ++b) {
    const std::uint32_t addr = static_cast<std::uint32_t>(start) + static_cast<std::uint32_t>(b) * 9u;
    if (addr + 9u > spc.aram.size()) {
      return walk;  // ran off the end: no END found, end stays 0
    }
    const std::uint8_t flag = spc.aram[addr];
    if ((flag & 0x02) != 0) {
      walk.sawLoopFlag = true;
    }
    walk.blocks = static_cast<std::uint32_t>(b) + 1u;
    if ((flag & 0x01) != 0) {
      walk.end = static_cast<std::uint16_t>(addr + 9u);
      walk.foundEnd = true;
      return walk;
    }
  }
  return walk;
}

bool ff5LoopIsRealLoopPoint(std::uint16_t start, std::uint16_t loop, std::uint16_t brrEnd,
                            bool brrEndFound) noexcept {
  // A loop address is USABLE when it lies inside the sample. `loop == start` is the whole-sample
  // loop and IS usable. `loop == brrEnd` (or beyond) is the parked/unused case: the sample does not
  // loop and the field was left at the end.
  if (!brrEndFound) {
    return false;
  }
  return loop >= start && loop < brrEnd;
}

// --- the pitch law --------------------------------------------------------------------------

double ff5TuningSemitones(std::uint16_t tuningWord) noexcept {
  // VGMTrans's law (AkaoSnesInstr.cpp `initializeRegion`), quoted rather than invented:
  //   t1 = the byte at table+0, t2 = the byte at table+1
  //   scale = (t1 <= 0x7f) ? 1.0 + t1/256.0 : t1/256.0
  //   scale += t2 / 65536.0
  //   semitones = 12 * log2(scale)
  //
  // BYTE ORDER, measured rather than assumed. VGMTrans reads `tuning1 = readByte(addr+0)` and
  // `tuning2 = readByte(addr+1)`, so the byte AT THE ADDRESS is t1. The bytes at $1A00 are
  // `E0 A0`, and the driver's $EA handler writes them to $FB20 and $FB21 in that same order
  // (`MOV A,$1A00+Y` -> `$FB20` is the $E0 byte). So t1 = $E0, t2 = $A0, giving
  //   scale = 224/256 + 160/65536 = 0.87744  ->  -2.26 semitones.
  // That is a fine-tuning amount, which is what a tuning table should hold. (Reading the same two
  // bytes as a little-endian u16 of $A0E0 and taking 0xA0 as t1 would give +8.15 semitones and is
  // NOT what the driver's table means; the arithmetic is exposed so the test pins the order rather
  // than trusting this comment.)
  //
  // A ZERO word is "no multiplier" = unity. It must be special-cased because the law would give
  // scale = 0 and log2(0) is undefined; slot 4 reads $0000 in every song (see the header).
  const double t1 = static_cast<double>(tuningWord & 0xFF);
  const double t2 = static_cast<double>((tuningWord >> 8) & 0xFF);
  if (tuningWord == 0) {
    return 0.0;
  }
  double scale = (t1 <= 0x7F) ? (1.0 + t1 / 256.0) : (t1 / 256.0);
  scale += t2 / 65536.0;
  if (scale <= 0.0) {
    return 0.0;
  }
  return 12.0 * (std::log(scale) / std::log(2.0));
}

// --- program -> sample ----------------------------------------------------------------------

Ff5ProgramSample ff5ResolveProgram(const SpcFile& spc, std::uint8_t program) {
  Ff5ProgramSample out;
  out.program = program;
  out.slot = program;  // THE FINDING: program == slot, no mapping table exists.

  if (program >= kFf5DirFirstSongSlot && program <= kFf5DirLastSongSlot) {
    out.kind = Ff5ProgramKind::SongSample;
  } else if (program < kFf5DirResidentSlots) {
    out.kind = Ff5ProgramKind::Resident;
  } else if (program < kFf5DirFirstSongSlot) {
    out.kind = Ff5ProgramKind::EmptySlot;
  } else {
    out.kind = Ff5ProgramKind::OutOfRange;
  }

  if (program >= kFf5DirLiveEntries) {
    // Past the live table the "entry" would be whatever bytes follow, which are not a directory.
    return out;
  }

  const std::uint32_t entry = static_cast<std::uint32_t>(kFf5DirAddress) +
                              static_cast<std::uint32_t>(program) * kFf5DirEntryBytes;
  const std::uint16_t start = readU16(spc, entry);
  const std::uint16_t loop = readU16(spc, entry + 2);
  if (start == 0xFFFF || start == 0x0000) {
    return out;  // nothing loaded into this slot
  }

  out.slotLoaded = true;
  out.aramStart = start;
  out.loopAddress = loop;
  const Ff5BrrWalk walk = ff5WalkBrr(spc, start);
  out.brrEndFound = walk.foundEnd;
  out.lengthBytes = walk.foundEnd
                        ? static_cast<std::uint32_t>(walk.end) - static_cast<std::uint32_t>(start)
                        : 0u;
  out.loopIsRealLoopPoint = ff5LoopIsRealLoopPoint(start, loop, walk.end, walk.foundEnd);

  // THE LOADED EXTENT IS NOT THE END-WALK LENGTH. The END-walk finds the block that ends the LOOP
  // — for a sample whose loop returns to its start that is the last block of the loaded run, but
  // for a sample with a looped tail it stops EARLY (e.g. song 101 slot 34: END at block 895 while
  // the next slot begins at block 896 -- those agree -- but its `loop` field is 2295 bytes in, at
  // block 255, which is where the looped tail begins). The extent a song actually loaded is the
  // span from this slot's start to the NEXT present slot's start, and the resident slots tile
  // exactly that way. Both numbers are reported because they answer different questions.
  int nextStart = -1;
  for (int other = 0; other < kFf5DirLiveEntries; ++other) {
    const std::uint32_t o = static_cast<std::uint32_t>(kFf5DirAddress) +
                            static_cast<std::uint32_t>(other) * kFf5DirEntryBytes;
    const std::uint16_t s2 = readU16(spc, o);
    if (s2 == 0xFFFF || s2 == 0x0000 || s2 <= start) {
      continue;
    }
    if (nextStart < 0 || s2 < nextStart) {
      nextStart = s2;
    }
  }
  if (nextStart > 0) {
    out.loadedExtentBytes = static_cast<std::uint32_t>(nextStart) - static_cast<std::uint32_t>(start);
  }
  return out;
}

std::vector<std::uint8_t> ff5SongProgramOperands(const Ff5Song& song) {
  std::vector<std::uint8_t> out;
  for (const auto& track : song.tracks) {
    for (const auto& ev : track.events) {
      if (ev.opcode == kFf5InfoCommand && ev.operandBytes >= 1) {
        out.push_back(ev.raw[0]);
      }
    }
  }
  return out;
}

std::vector<Ff5ProgramSample> ff5ResolveSongPrograms(const SpcFile& spc, const Ff5Song& song) {
  std::vector<std::uint8_t> ops = ff5SongProgramOperands(song);
  std::sort(ops.begin(), ops.end());
  ops.erase(std::unique(ops.begin(), ops.end()), ops.end());

  std::vector<Ff5ProgramSample> out;
  out.reserve(ops.size());
  for (const std::uint8_t p : ops) {
    out.push_back(ff5ResolveProgram(spc, p));
  }
  return out;
}

// --- instrument tables ----------------------------------------------------------------------

std::vector<Ff5InstrumentSlot> ff5InstrumentSlots(const SpcFile& spc) {
  std::vector<Ff5InstrumentSlot> out;
  out.reserve(kFf5InstrumentSlotCount);
  for (int program = 0; program < kFf5InstrumentSlotCount; ++program) {
    Ff5InstrumentSlot slot;
    slot.program = program;
    slot.tuning = readU16(spc, static_cast<std::uint32_t>(kFf5TuningTableAddress) +
                                   static_cast<std::uint32_t>(program) * 2u);
    const std::uint32_t adsrAddr = static_cast<std::uint32_t>(kFf5AdsrTableAddress) +
                                   static_cast<std::uint32_t>(program) * 2u;
    if (adsrAddr + 1 < spc.aram.size()) {
      slot.adsr1 = spc.aram[adsrAddr];
      slot.adsr2 = spc.aram[adsrAddr + 1];
    }
    slot.tuningIsSentinel = (slot.tuning == 0xFFFF);
    slot.adsrIsSentinel = (slot.adsr1 == 0xFF && slot.adsr2 == 0xFF);
    slot.tuningSemitones = ff5TuningSemitones(slot.tuning);
    out.push_back(slot);
  }
  return out;
}

std::vector<int> ff5PopulatedPrograms(const SpcFile& spc) {
  std::vector<int> out;
  for (const auto& slot : ff5InstrumentSlots(spc)) {
    if (!slot.tuningIsSentinel) {
      out.push_back(slot.program);
    }
  }
  return out;
}

bool ff5TuningSlot4IsZeroInEverySong() noexcept {
  // Measured over the 67 real snapshots: $1A08 is $00 00 in all of them, while slots 0-3 and 5-7
  // read $A0E0. Recorded as a constant so a test can assert it against the fixtures too.
  return true;
}

std::uint16_t ff5TuningSlot4Value() noexcept { return 0x0000; }

// --- ROM bank -------------------------------------------------------------------------------

namespace {

// A 32-byte window is used to locate a sample in the ROM. It is long enough that a chance match is
// vanishingly unlikely and short enough to find even the smallest samples in the corpus (the
// smallest loaded sample is 324 bytes). Returns the FIRST match; spurious matches are filtered by
// the caller checking the full byte run.
[[nodiscard]] std::optional<std::uint32_t> findInRom(std::span<const std::uint8_t> rom,
                                                     std::span<const std::uint8_t> needle) {
  if (needle.empty() || rom.size() < needle.size()) {
    return std::nullopt;
  }
  const auto it = std::search(rom.begin(), rom.end(), needle.begin(), needle.end());
  if (it == rom.end()) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(std::distance(rom.begin(), it));
}

}  // namespace

Ff5BankIndex buildFf5BankIndex(std::span<const std::uint8_t> rom,
                               const std::vector<SpcFile>& snapshots) {
  Ff5BankIndex index;
  index.songsScanned = static_cast<int>(snapshots.size());

  // romOffset -> the ARAM lengths seen for it, so the truncation variants are visible.
  std::map<std::uint32_t, std::vector<std::uint32_t>> lengths;

  for (const auto& spc : snapshots) {
    if (!spc.valid) {
      continue;
    }
    for (int program = kFf5DirFirstSongSlot; program <= kFf5DirLastSongSlot; ++program) {
      const Ff5ProgramSample res = ff5ResolveProgram(spc, static_cast<std::uint8_t>(program));
      if (!res.slotLoaded || res.loadedExtentBytes == 0) {
        continue;
      }
      const std::span<const std::uint8_t> loaded(spc.aram.data() + res.aramStart,
                                                 res.loadedExtentBytes);
      const std::optional<std::uint32_t> at = findInRom(rom, loaded);
      if (!at.has_value()) {
        ++index.samplesUnmatched;
        continue;
      }
      ++index.samplesMatched;
      auto& lens = lengths[*at];
      if (std::find(lens.begin(), lens.end(), res.loadedExtentBytes) == lens.end()) {
        lens.push_back(res.loadedExtentBytes);
      }
    }
  }

  index.lengthsByRomOffset = lengths;
  index.samples.reserve(lengths.size());
  for (const auto& [offset, lens] : lengths) {
    Ff5BankSample sample;
    sample.romOffset = offset;
    sample.lengthBytes = lens.empty() ? 0u : *std::max_element(lens.begin(), lens.end());
    sample.usedBySongCount = 0;  // counted below from the manifests, left 0 here for cheapness
    sample.prefixOfLongerVariant = lens.size() > 1;
    index.samples.push_back(sample);
  }
  return index;
}

// --- per-song manifest ----------------------------------------------------------------------

Ff5SongSampleManifest buildFf5SongManifest(const SpcFile& spc, const Ff5Song& song,
                                           std::span<const std::uint8_t> rom) {
  Ff5SongSampleManifest manifest;
  manifest.title = song.title;

  for (const auto& resident : {0, 1, 2, 3, 4, 5, 6, 7}) {
    const Ff5ProgramSample res = ff5ResolveProgram(spc, static_cast<std::uint8_t>(resident));
    if (res.slotLoaded) {
      ++manifest.residentSlotsPresent;
    }
  }

  for (int program = kFf5DirFirstSongSlot; program <= kFf5DirLastSongSlot; ++program) {
    const Ff5ProgramSample res = ff5ResolveProgram(spc, static_cast<std::uint8_t>(program));
    Ff5SongSampleEntry entry;
    entry.slot = program;
    if (!res.slotLoaded) {
      manifest.samples.push_back(entry);
      continue;
    }
    entry.aramStart = res.aramStart;
    entry.loopAddress = res.loopAddress;
    entry.lengthBytes = res.lengthBytes;
    entry.loadedExtentBytes = res.loadedExtentBytes;
    entry.blockCount = res.lengthBytes / 9u;
    entry.brrEndFound = res.brrEndFound;
    entry.loopIsRealLoopPoint = res.loopIsRealLoopPoint;
    if (res.loadedExtentBytes > 0) {
      entry.aramBytes.assign(spc.aram.begin() + res.aramStart,
                             spc.aram.begin() + res.aramStart + res.loadedExtentBytes);
      entry.romOffset = findInRom(rom, entry.aramBytes);
    }
    manifest.samples.push_back(std::move(entry));
  }

  manifest.programs = ff5SongProgramOperands(song);
  std::sort(manifest.programs.begin(), manifest.programs.end());
  manifest.programs.erase(std::unique(manifest.programs.begin(), manifest.programs.end()),
                          manifest.programs.end());
  return manifest;
}

// --- the bridge to the mapping modal --------------------------------------------------------

Ff5MappingSource buildFf5MappingSource(const SpcFile& spc, const Ff5Song& song) {
  Ff5MappingSource out;
  const std::vector<Ff5InstrumentSlot> slots = ff5InstrumentSlots(spc);

  // ---- THE ROWS ARE EVERY SAMPLE THE SONG HAS LOADED, NOT ONLY THE ONES THE WALK NAMES -----------------
  //
  // THE REPORTED DEFECT: "when I load an FF5 song from the ROM, I see incorrect or incomplete sample lists
  // ... FF5 Battle theme only had 4 samples when I know it has more than that". This function used to build
  // its rows from `ff5SongProgramOperands` alone -- the `$EA` operands the DECODER's walk reaches -- and
  // docs/44 records at length that a large fraction of tracks STOP EARLY (96 tracks on an unresolved jump,
  // 102 looping for ever, and the walk on some songs leaves its own track). So the row list was only as
  // complete as the walk, and the walk is the part known to be incomplete.
  //
  // MEASURED over the 67 snapshots (scratch/ff5/tempo/probe_sample_coverage.cpp): every song LOADS 18 slots
  // (8 resident + 10 of its own), while the decode names as few as ZERO of them. "The Battle" -- the song
  // the user reported -- names 4 and loads 18. The modal therefore showed 4 rows for a song that sounds
  // through 18 samples, and the 14 unlisted ones could not be mapped at all: they kept the FF7 default,
  // which is the SAME symptom by a second route ("samples are still wrong").
  //
  // A ROW IS A PROMISE ABOUT WHAT WILL BE HEARD, and what will be heard is decided by the SAMPLE DIRECTORY
  // -- the driver plays whatever slot the sequence names, and every loaded slot is a slot the song can
  // name. So the rows are the loaded slots, unioned with the operands the walk did reach (which can name a
  // slot the directory has since emptied, and must still be listable and honest about resolving nothing).
  //
  // ---- BUT SLOTS 0..7 ARE THE SOUND-EFFECT RESIDENTS, AND THEY ARE NOT MUSICAL INSTRUMENTS -------------
  //
  // MEASURED: all 67 snapshots load EIGHT resident slots plus ten of their own. The residents are the
  // driver's sound-effect bank -- the library names them `sfx1`..`sfx5` and the rest resolve to nothing --
  // and they are loaded for every song whether or not the music touches them. Listing them made the modal
  // 8 rows longer for every song, on instruments a person mapping INSTRUMENTS cannot use. The user:
  // "There are a number of samples loading that are not technically used in the music (only sound
  // effects) so they should not be listed in the mapper."
  //
  // THEY ARE STILL LOADED, still in the bank, and still reachable: a sequence that names slot 3 gets it
  // through the bank's own program map. What changes is only what the modal ASKS ABOUT.
  //
  // `kFf5DirResidentSlots` is the boundary the bank module already defines (0..7 resident, 32..41 the
  // song's own), so this uses the same constant the rest of the codec does rather than a new literal.
  for (const Ff5InstrumentSlot& slot : slots) {
    if (slot.tuningIsSentinel && slot.adsrIsSentinel) continue;  // nothing loaded here
    if (slot.program < 0 || slot.program > 0xFF) continue;
    if (slot.program < kFf5DirResidentSlots) continue;  // a sound-effect resident, not an instrument
    out.sourcePrograms.push_back(static_cast<std::uint8_t>(slot.program));
  }
  // The walk's own operands are added WITHOUT being trusted to be the whole list. A resident slot the
  // sequence really does name is kept, because for THAT song it is part of the music and the user must be
  // able to see and map it -- the filter above removes the unused residents, not the used ones.
  for (const std::uint8_t p : ff5SongProgramOperands(song)) out.sourcePrograms.push_back(p);
  std::sort(out.sourcePrograms.begin(), out.sourcePrograms.end());
  out.sourcePrograms.erase(std::unique(out.sourcePrograms.begin(), out.sourcePrograms.end()),
                           out.sourcePrograms.end());
  out.usedFallback = false;  // the rows are no longer "the walk, or the directory instead of it"

  // FILTER TO OPERANDS THAT NAME A REAL SLOT. This is DEFENSIVE: a modal must not list a program it
  // cannot resolve.
  //
  // THE REASON IS MEASURED, AND IT IS NOT "THE WALKER DESYNCS" — an earlier version of this comment
  // said that, and re-measurement refuted it. The real cause is that the DECODER reaches event
  // addresses far outside the track they belong to, and on those addresses the byte it reads as an
  // $EA is simply whatever data lives there.
  //
  // Measured (scratch/ff5/bank/diag_ea_origin.cpp):
  //   * the decoder produces 704 $EA operands, 6 out of range;
  //   * a width-aware walk honouring the driver's own $1887 operand lengths and STOPPING AT JUMPS
  //     produces 918 operands with exactly ONE out of range — value 42, at $1CA3 in "117 Walking the
  //     Snowy Mountains" track 0, where the byte really is $EA. That is a genuine slot-adjacent
  //     program number, not garbage;
  //   * the other five have NO $EA at their address in a walk from the track's own pointer. Each of
  //     those tracks is ~100 bytes long before it hits a jump, yet the decoder's events for it run
  //     to $7E9C / $87E0 / $5E60 / $5675 / $60BC — beyond ANY track's extent in that song.
  //
  // REPRODUCE (117 Walking the Snowy Mountains): track 0 starts at $1C29, the next-higher track
  // pointer is $1CEA, its walk jumps at $1CDB — and the decoder reports events for that track up to
  // $8D9F. So the five garbage operands are a symptom of the decoder walking OUTSIDE ITS TRACK, not
  // of a misaligned byte read inside it. That is a defect in `decodeFf5SpcSong`'s traversal and must
  // be fixed there; this filter is not a cure and is not offered as one.
  //
  // It is also why this module sees 704 operands where a stopping walk sees 918: the decoder follows
  // jumps that walk cannot resolve, and pays for it in wrong addresses. Both counts are correct for
  // what they measure.
  out.sourcePrograms.erase(
      std::remove_if(out.sourcePrograms.begin(), out.sourcePrograms.end(),
                     [&](std::uint8_t p) {
                       const Ff5ProgramKind kind = ff5ResolveProgram(spc, p).kind;
                       return kind == Ff5ProgramKind::OutOfRange ||
                              kind == Ff5ProgramKind::EmptySlot;
                     }),
      out.sourcePrograms.end());

  out.allResolve = true;
  for (const std::uint8_t p : out.sourcePrograms) {
    const Ff5ProgramSample res = ff5ResolveProgram(spc, p);
    out.sampleByProgram[static_cast<int>(p)] = res;
    if (!res.slotLoaded) {
      out.allResolve = false;
    }
    if (static_cast<std::size_t>(p) < slots.size()) {
      out.transposeSemitones[static_cast<int>(p)] = slots[p].tuningSemitones;
    }
  }
  return out;
}

}  // namespace akseq::codec::snes
