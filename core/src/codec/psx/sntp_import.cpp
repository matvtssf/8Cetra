// Akao Sequencer — TOSE "SNTp" input driver (see `sntp_import.h`).
//
// THIS FILE IS THE DECODER. `looksLikeSntpImage` / `sntpGameId` are the structural detection;
// `importSntp` decodes the pack into the canonical model. The format reference is docs/102; the
// independent corpus census and oracle validation are docs/103; the conversion laws are
// docs/104 §3/§4.
//
// WHAT IS MEASURED (docs/102 §2-§10, docs/103 §2-§7) AND WHAT THIS FILE DOES WITH IT:
//
//   * the overlay pack descriptor (`{u32 2, u32 0x0C, u32 seq_off}`), the `SNTp` bank at +0x0C and
//     the sequence at +seq_off;
//   * the 32-bit event words `[delta:10][op:8][arg:14]`, the two 0x3FF escapes, and the audible
//     onset convention (the delta is the wait AFTER its event, validated live in docs/102 §7.2);
//   * notes (op < 0x80): pitch = opcode + the track's 0x88/0xC0 tuning state, velocity 16 levels,
//     gate duration in the low ten bits (or a following Q14 word);
//   * every command opcode 0x80..0xFF (docs/102 §6), with each class either mapped to the model,
//     baked into it, or counted in `PsxImportStats::droppedEvents` / named in the diagnostics -
//     including the four frame-clock modulators, which are MEASURED here and mapped onto the model's
//     own LFO/pitch-slide vocabulary (decision 6);
//   * the per-song bank records (16 bytes each) and the u16 sample-offset table, the shared library
//     `SNTp` bank at VMA 0x801F8000 and its payload at 0x80180000, and the SSA chain
//     `SSA = 0x202 + table[sample_id]` (patch-confirmed, docs/102 §3.3).
//
// THE SIX CONVERSION DECISIONS THAT MAKE IT SOUND:
//
//   1. THE SNTp PITCH LAW IS ABSOLUTE, SO THE TUNING STREAM IS BAKED INTO THE KEY. The driver keeps
//      two pitch offsets per track: the `0x88` transpose stream (its `+0x34` coarse / `+0x36` fine
//      state, computed from the ARGUMENT times the current record's `+6`/`+7` scaling byte, i.e.
//      `arg*scale/8192` semitones) and the `0xC0` coarse/fine offset. Both are folded into every
//      note's key on top of the opcode byte (the FF7 model has no per-note tuning lane), and the
//      sub-semitone residue is counted and reported. This is the `[INFERRED]`-but-measured part of
//      the format (docs/102 §3.2, docs/104 §3.4) and it is where the ports' continuous pitch
//      contour comes from. The model's note BYTE is the pitch class + duration index; the absolute
//      key travels in `Event::key`, which the FF9 writer uses to emit the OCTAVE state (0xA5).
//
//   2. THE GATE IS THE NOTE. The engine has no note-off/tie/slur events: a note words carries its
//      own gate, and the tick engine keys the voice off when it expires. So a note becomes one
//      model note at its audible onset with `duration = gate` and `deltaTime = gate` (the written
//      span); the writers fill the remaining gap to the next event with rests. Butt joints, rests
//      and overlaps therefore fall out of the ticks, exactly as docs/104 §4.2.2 requires.
//
//   3. THE SYNTHESISED BANK IS THE SONG'S OWN SNTp RECORDS. One articulation per 16-byte record
//      (sample, ADSR1/ADSR2, unity key and fine tune from the record's +4 tuning word), with the
//      sample bodies copied VERBATIM as raw PSX ADPCM from the library payload - the loop start is
//      the sample's own ADPCM flag block (bit 2 of the block's second byte), which docs/102 §3.3
//      and the SPU oracle trace (LSA = SSA + 896 bytes for FF6 101a's instrument) both confirm.
//      Each note bakes an `0xA1` to its record's program number.
//
//   4. THE NOTE-ON GAIN LAW IS FOLDED INTO THE EXPRESSION LANE. The source's per-voice amplitude is
//      `(record+2 + 1)/128 * (bank+0xB)/128 * (track_side+1)/128` (docs/102 §5), so A8 carries
//      `velocity * (record volume + 1) * bank global volume / 16643` - the velocity rescale
//      (`v*127/120`) times the instrument's own gain, because the FF7-shaped bank articulation has
//      no volume field. Without it a converted song plays loud: the per-song `+0xB` byte is 0x1E in
//      66/85 FF6 documents. The record's PAN cannot be expressed per note (0xAA is track state) and
//      is named as approximated in the report.
//
//   5. THE MODEL IS LANE-SPLIT SO THE MONOPHONIC FF9 TARGET CANNOT LOSE A NOTE. The V3 byte stream
//      advances time only through note/tie/rest bytes, so a note that starts before the previous
//      note on the same model track has finished is unencodable and the writer drops it (measured:
//      FF5's 75-note control lost 5 notes). The engine itself is 24-voice polyphonic, so each source
//      track's notes are split greedily onto lanes (first lane whose last note ends at or before the
//      new onset, else a new lane) and each lane becomes one model track with no overlapping notes.
//      Track state is replicated onto every lane (A3 volume, AA pan, EA reverb depth, the per-note
//      A1/A8/C2-C3 bakes, and the C8/C9-CA loop markers); the tempo lane goes once, on the first
//      lane. The corpora need at most 25 lanes for one song (FF6), inside the model's 32. The source
//      note count is therefore preserved exactly (78,752 / 84,517) - asserted per corpus.
//
//   6. THE FOUR FRAME-CLOCK MODULATORS ARE MEASURED AND MAPPED, NOT DROPPED. The driver keeps an
//      auto-pan triangle (0xD0/0xD1), a vibrato triangle (0xD2/0xD3), a tremolo triangle (0xD4/0xD5)
//      and a quadratic pitch slide (0xD6..0xDA), all advanced once per 60 Hz driver frame. Their
//      measured laws (see the "MEASURED LFO / PITCH-SLIDE LAWS" block below) map onto the model's
//      existing 0xB4/0xB5/0xB6 (vibrato), 0xB8/0xB9/0xBA (tremolo), 0xBC/0xBD/0xBE (pan LFO) and
//      0xA4 (pitch slide) commands plus a per-note key offset; the residual (the model's vibrato
//      depth is asymmetric, its pan LFO is a balance rather than a one-sided attenuation, and the
//      slide is quantised to whole semitones) is named in the diagnostics and counted in the
//      `stats.*Commands` counters. There is NO slur/legato opcode in the format: the oracle abut and
//      overlap traces show the first note releasing on its own gate while an overlapping second note
//      takes a new voice, which the lane split already reproduces.
//
// The output is proven by `tests/sntp_import.cpp`: a synthetic in-memory pack checks the parser and
// the conversion field by field, section [2b] checks the measured modulator conversion opcode by
// opcode and proves through the real Player that a converted vibrato and slide MOVE the pitch, the
// two fixture-backed sections open every FF6 and CT PSF and assert the census docs/103 measured
// (206,649/141,469 events, 78,752/84,517 notes, the loop and bank-record totals, the note-count
// identity, the no-overlap invariant and the carried modulator counts), and the FF9-chain section
// encodes samples through the real FF9 writer and re-imports them to prove the notes round-trip.
#include "akseq/codec/psx/sntp_import.h"

#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/psx/psx_sample_names.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::psx {
namespace {

// ---------------------------------------------------------------------------------------------------
// Container constants (docs/102 §2-§3)
// ---------------------------------------------------------------------------------------------------
constexpr std::uint8_t kSntp[4] = {'S', 'N', 'T', 'p'};

// The two measured overlay load addresses: FF6 PSX loads its song pack at 0x80150000, CT PSX at
// 0x80170000 (docs/102 §2). It is the only structural difference between the two games' sets.
constexpr std::uint32_t kFf6OverlayBase = 0x80150000u;
constexpr std::uint32_t kCtOverlayBase = 0x80170000u;

// The shared library bank and its sample payload, measured at these fixed main-RAM addresses in both
// library images (docs/102 §3.3). The song's own bank holds only header+records+table; the samples
// are here, uploaded to SPU byte address 0x1010, and a note sounds SSA = 0x202 + table[sid].
constexpr std::uint32_t kGlobalBankVma = 0x801F8000u;
constexpr std::uint32_t kPayloadVma = 0x80180000u;

constexpr int kMaxRecords = 256;        // the format's count is a u16; the corpus tops out at 22
constexpr int kMaxTracks = 32;         // the corpus tops out at 16; the sequence parser accepts <= 32
constexpr int kMaxEventsPerTrack = 200000;  // the model's own per-track ceiling
constexpr int kMaxTrackTicks = 0x00FFFFFF;  // sanity bound while accumulating event deltas
constexpr int kMaxNoteTicks = 65535;   // the model's note duration is an int; escaped gates top out at 100,000
constexpr std::uint32_t kMaxSampleBytes = 0x40000;  // a body scan gives up past 256 KiB

// PSX ADPCM block: byte 0 = shift (low nibble) / filter (high nibble), byte 1 = flags.
//   bit 0 END, bit 1 LOOP REPEAT, bit 2 LOOP START  (core/include/akseq/chip/spu_adpcm.h parseHeader;
//   the same mapping the SPU model and the measured FF7 bank use).
constexpr std::uint8_t kFlagEnd = 0x01;
constexpr std::uint8_t kFlagRepeat = 0x02;
constexpr std::uint8_t kFlagLoopStart = 0x04;

constexpr std::uint32_t kQ14 = 1u << 14;  // the driver keeps time in Q14 ticks

bool magicAt(const Image& image, std::uint32_t vma, const std::uint8_t (&magic)[4]) {
  const auto bytes = image.spanAt(vma, 4);
  return bytes.size() == 4 && std::memcmp(bytes.data(), magic, 4) == 0;
}

// ---------------------------------------------------------------------------------------------------
// Container
// ---------------------------------------------------------------------------------------------------

struct PackLocation {
  std::uint32_t overlayVma = 0;
  std::uint32_t bankVma = 0;   // overlay + bank_off, always 0x0C in the corpus
  std::uint32_t seqVma = 0;    // overlay + seq_off
  std::string game;            // "ff6psx" / "ctpsx" from the overlay address
};

bool validSeqHeader(const Image& image, std::uint32_t seqVma, bool requireFullTable) {
  if (!image.contains(seqVma, 4)) return false;
  const std::uint8_t version = image.u8(seqVma);
  if (version != 0x22 && version != 0x23) return false;
  if (image.u8(seqVma + 1) != 0x30) return false;  // ppqn 48 in every measured document
  const std::uint8_t tracks = image.u8(seqVma + 3);
  if (tracks == 0 || tracks > kMaxTracks) return false;
  return !requireFullTable || image.contains(seqVma, 4u + 4u * tracks);
}

// The descriptor before the bank magic: `{u32 2, u32 bank_off, u32 seq_off}` with a valid sequence
// at overlay+seq_off (docs/102 §2). The library image's own `SNTp` bank has zeros before it, which
// is why the predicate checks the descriptor words rather than the magic alone.
bool validSntpPack(const Image& image, std::uint32_t magicVma) {
  if (magicVma < image.baseVma() + 12) return false;
  if (image.u32(magicVma - 12) != 2) return false;
  if (image.u32(magicVma - 8) != 0x0C) return false;
  const std::uint32_t seqOff = image.u32(magicVma - 4);
  const std::uint32_t overlayVma = magicVma - 12;
  if (seqOff < 0x10 || static_cast<std::uint64_t>(overlayVma) + seqOff >= image.endVma()) return false;
  return validSeqHeader(image, overlayVma + seqOff, true);
}

bool locatePack(const Image& image, PackLocation& out) {
  for (std::uint32_t offset = 0; offset + 4 <= image.size(); ++offset) {
    const std::uint32_t vma = image.baseVma() + offset;
    const auto bytes = image.spanAt(vma, 4);
    if (bytes.size() != 4 || std::memcmp(bytes.data(), kSntp, 4) != 0) continue;
    if (!validSntpPack(image, vma)) continue;
    out.overlayVma = vma - 12;
    out.bankVma = vma;
    out.seqVma = out.overlayVma + image.u32(vma - 4);
    if (out.overlayVma == kFf6OverlayBase) {
      out.game = "ff6psx";
    } else if (out.overlayVma == kCtOverlayBase) {
      out.game = "ctpsx";
    } else {
      out.game.clear();  // not one of the two measured sets; the registry never claims it
    }
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------
// The SNTp bank (docs/102 §3)
// ---------------------------------------------------------------------------------------------------
struct SntpRecord {
  std::uint8_t sampleId = 0;
  std::uint8_t volume = 0x7F;
  std::uint8_t pan = 0x40;
  std::uint8_t scalePositive = 0;  // +6: the 0x88 transpose's scaling for positive arguments
  std::uint8_t scaleNegative = 0;  // +7: ... and for negative ones
  std::uint16_t tuneWord = 0;      // +4: high byte = base note (unity key), low byte = fine shift
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  std::uint16_t other12 = 0;  // +0xC: not read by the driver; carried for the report
  std::uint8_t flags = 0;     // +0xE: bit 0x04 = reverb send (EON) for this instrument's notes
};

struct SntpBank {
  std::uint32_t vma = 0;
  std::uint32_t sizeField = 0;      // +4: original CD bank size, not the overlay size
  std::uint16_t count = 0;          // +8: 16-byte record count
  std::uint8_t globalVolume = 0;    // +0xB: the per-bank global volume in the note volume law
  std::uint16_t tableLength = 0;    // computed; +0xA's low byte equals it in the overlay banks
  std::vector<SntpRecord> records;
  std::vector<std::uint16_t> table;
};

// Parse one `SNTp` bank. `tableLengthOverride` is the overlay's exact
// `(seq_off - bank_off - 0x10 - 16*count)/2`; the library bank has no following section, so it uses
// its own +0xA low byte (measured 88 entries in both library images, and its last entry * 8 equals
// the +4 size field exactly).
bool parseBank(const Image& image, std::uint32_t vma, int tableLengthOverride, SntpBank& out,
               Error& error) {
  if (!magicAt(image, vma, kSntp)) {
    error = Error{Code::BadSignature, "no SNTp magic at the descriptor's bank offset", vma};
    return false;
  }
  if (!image.contains(vma, 0x10)) {
    error = Error{Code::TooSmall, "the SNTp bank header is truncated", vma};
    return false;
  }
  const std::uint16_t count = image.u16(vma + 8);
  const std::uint32_t recordsVma = vma + 0x10;
  const std::uint32_t tableVma = recordsVma + 16u * count;
  if (!image.contains(recordsVma, 16u * count) || !image.contains(tableVma, 2)) {
    error = Error{Code::CorruptHeader, "the SNTp record or table area runs past the image", vma};
    return false;
  }
  int tableLength = tableLengthOverride;
  if (tableLength <= 0) tableLength = image.u16(vma + 0x0A) & 0xFF;
  if (tableLength <= 0 || tableLength > 1024) {
    error = Error{Code::CorruptHeader, "the SNTp sample-offset table length is implausible", vma};
    return false;
  }
  if (!image.contains(tableVma, static_cast<std::size_t>(tableLength) * 2)) {
    error = Error{Code::CorruptHeader, "the SNTp sample-offset table runs past the image", vma};
    return false;
  }
  out = SntpBank{};
  out.vma = vma;
  out.sizeField = image.u32(vma + 4);
  out.count = count;
  out.globalVolume = image.u8(vma + 0x0B);
  out.tableLength = static_cast<std::uint16_t>(tableLength);
  out.records.reserve(count);
  for (std::uint16_t i = 0; i < count; ++i) {
    const std::uint32_t at = recordsVma + 16u * i;
    SntpRecord record;
    record.sampleId = image.u8(at + 1);
    record.volume = image.u8(at + 2);
    record.pan = image.u8(at + 3);
    record.tuneWord = image.u16(at + 4);
    record.scalePositive = image.u8(at + 6);
    record.scaleNegative = image.u8(at + 7);
    record.adsr1 = image.u16(at + 8);
    record.adsr2 = image.u16(at + 10);
    record.other12 = image.u16(at + 12);
    record.flags = image.u8(at + 14);
    out.records.push_back(record);
  }
  out.table.reserve(static_cast<std::size_t>(tableLength));
  for (int i = 0; i < tableLength; ++i) {
    out.table.push_back(image.u16(tableVma + static_cast<std::uint32_t>(2 * i)));
  }
  return true;
}

// The shared library bank. Located structurally: a `SNTp` header whose u16 table is non-decreasing,
// starts at 0 and whose last entry * 8 equals the +4 size field (measured in both library images,
// docs/102 §3.3), with the payload at 0x80180000 inside the image. The fixed VMA is tried first.
struct GlobalBank {
  bool ok = false;
  std::uint32_t vma = 0;
  std::uint32_t payloadVma = kPayloadVma;
  std::uint32_t payloadSize = 0;
  SntpBank bank;
};

bool validGlobalBank(const Image& image, std::uint32_t vma, GlobalBank& out) {
  if (!magicAt(image, vma, kSntp) || !image.contains(vma, 0x10)) return false;
  const std::uint16_t count = image.u16(vma + 8);
  if (count == 0 || count > 64) return false;
  const std::uint32_t tableVma = vma + 0x10 + 16u * count;
  const int tableLength = image.u16(vma + 0x0A) & 0xFF;
  if (tableLength < 2 || tableLength > 512) return false;
  if (!image.contains(tableVma, static_cast<std::size_t>(tableLength) * 2)) return false;
  const std::uint32_t size = image.u32(vma + 4);
  if (size == 0 || size > 0x400000) return false;
  std::uint32_t previous = 0;
  for (int i = 0; i < tableLength; ++i) {
    const std::uint32_t entry = image.u16(tableVma + static_cast<std::uint32_t>(2 * i));
    if (i == 0 && entry != 0) return false;
    if (entry < previous) return false;
    previous = entry;
  }
  if (static_cast<std::uint64_t>(previous) * 8u != size) return false;
  if (!image.contains(kPayloadVma, size)) return false;
  SntpBank bank;
  Error error;
  if (!parseBank(image, vma, tableLength, bank, error)) return false;
  out.ok = true;
  out.vma = vma;
  out.payloadVma = kPayloadVma;
  out.payloadSize = size;
  out.bank = std::move(bank);
  return true;
}

bool locateGlobalBank(const Image& image, GlobalBank& out) {
  if (validGlobalBank(image, kGlobalBankVma, out)) return true;
  for (std::uint32_t offset = 0; offset + 4 <= image.size(); ++offset) {
    const std::uint32_t vma = image.baseVma() + offset;
    const auto bytes = image.spanAt(vma, 4);
    if (bytes.size() != 4 || std::memcmp(bytes.data(), kSntp, 4) != 0) continue;
    if (validGlobalBank(image, vma, out)) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------
// The sequence (docs/102 §4)
// ---------------------------------------------------------------------------------------------------
struct SequenceHeader {
  std::uint8_t version = 0;
  std::uint8_t ppqn = 48;
  std::uint8_t tempoBpm = 120;
  std::uint8_t trackCount = 0;
  std::vector<std::uint32_t> entries;
  std::uint32_t dataVma = 0;  // seq + 4 + 4*count
};

// One decoded event word (extension payload words are consumed, not appended). `tick` is the
// AUDIBLE onset (the accumulated deltas BEFORE this event; the word's delta is the wait that
// follows it, docs/102 §7.2). `duration` is a note's gate in ticks.
struct RawEvent {
  int tick = 0;
  int delta = 0;
  std::uint8_t opcode = 0;
  std::uint16_t argument = 0;
  int duration = 0;
  bool note = false;
  bool escapedDuration = false;  // the gate came from a following Q14 word
};

struct RawTrack {
  std::vector<RawEvent> events;
  bool ended = false;
  bool malformed = false;
};

// Walk one track stream. Stops at op 0x80 (every measured track ends there), at the track's region
// end, or on a word the decoder cannot classify (counted by the caller as `unknownCommands`).
void walkTrack(const Image& image, std::uint32_t startVma, std::uint32_t endVma, RawTrack& out,
               int& unknownWords, int& fractionalTimes) {
  std::uint32_t pc = startVma;
  int tick = 0;
  int guard = 0;
  while (pc + 4 <= endVma && image.contains(pc, 4)) {
    const std::uint32_t word = image.u32(pc);
    pc += 4;
    if (word == 0) {
      // The measured streams never contain a zero word: every one of the 1,675 tracks terminates on
      // 0x80. A zero here is the overlay's zero padding after a stream that did not terminate, or a
      // desync - either way it must be COUNTED, not decoded as a 0-key zero-length note.
      ++unknownWords;
      out.malformed = true;
      break;
    }
    const std::uint16_t top = static_cast<std::uint16_t>(word >> 22);
    const std::uint8_t opcode = static_cast<std::uint8_t>((word >> 14) & 0xFF);
    const std::uint16_t argument = static_cast<std::uint16_t>(word & 0x3FFF);
    int delta = top;
    if (top == 0x3FF) {
      if (pc + 4 > endVma || !image.contains(pc, 4)) {
        ++unknownWords;  // a truncated time escape: the reachable stream ended mid-word
        out.malformed = true;
        break;
      }
      const std::uint32_t escaped = image.u32(pc);
      pc += 4;
      if ((escaped & (kQ14 - 1u)) != 0) ++fractionalTimes;
      delta = static_cast<int>(escaped / kQ14);
    }
    RawEvent event;
    event.tick = tick;
    event.delta = delta;
    event.opcode = opcode;
    event.argument = argument;
    event.note = opcode < 0x80;
    if (event.note) {
      const std::uint16_t gate = static_cast<std::uint16_t>(argument & 0x3FF);
      if (gate == 0x3FF) {
        if (pc + 4 > endVma || !image.contains(pc, 4)) {
          ++unknownWords;  // a truncated duration escape
          out.malformed = true;
          break;
        }
        const std::uint32_t escaped = image.u32(pc);
        pc += 4;
        if ((escaped & (kQ14 - 1u)) != 0) ++fractionalTimes;
        event.duration = static_cast<int>(escaped / kQ14);
        event.escapedDuration = true;
      } else {
        event.duration = gate;
      }
    }
    tick += delta;
    if (tick > kMaxTrackTicks) {
      ++unknownWords;  // a stream whose time ran off the model's range
      out.malformed = true;
      break;
    }
    out.events.push_back(event);
    if (opcode == 0x80) {
      out.ended = true;
      break;
    }
    if (++guard > kMaxEventsPerTrack) {
      ++unknownWords;
      out.malformed = true;
      break;
    }
  }
}

bool parseSequence(const Image& image, std::uint32_t seqVma, SequenceHeader& out, Error& error) {
  if (!validSeqHeader(image, seqVma, true)) {
    error = Error{Code::CorruptHeader, "no 0x22/0x23 SNTp sequence header at the descriptor's seq_off",
                  seqVma};
    return false;
  }
  out.version = image.u8(seqVma);
  out.ppqn = image.u8(seqVma + 1);
  out.tempoBpm = image.u8(seqVma + 2);
  out.trackCount = image.u8(seqVma + 3);
  out.dataVma = seqVma + 4u + 4u * out.trackCount;
  out.entries.reserve(out.trackCount);
  for (std::uint8_t i = 0; i < out.trackCount; ++i) {
    out.entries.push_back(image.u32(seqVma + 4u + 4u * i));
  }
  return true;
}

// The model's note byte: `pitchClass * 11 + durationIndex` (the decoder reads `% 11` as the delta
// index and `/ 11` as the pitch class). The Player schedules from `Event::duration`, so the index
// only has to be a legal note byte whose table entry is at or below the gate.
std::uint8_t noteOpcodeFor(int key, int durationTicks) {
  const auto table = codec::akao::deltaTimeTable();
  int durationIndex = 0;
  for (int i = 0; i < static_cast<int>(table.size()); ++i) {
    if (static_cast<int>(table[static_cast<std::size_t>(i)]) <= std::max(durationTicks, 1)) {
      durationIndex = i;
    }
  }
  const int pitchClass = ((key % 12) + 12) % 12;
  return static_cast<std::uint8_t>(std::clamp(pitchClass * 11 + durationIndex, 0, 0x83));
}

// The FF7 model's tempo word for an integer BPM: the driver's own 0xE8 law (`BPM = word/214.998204`,
// docs 70 §4; the same law the FF8/FF9 importers rescale into). The SNTp header and 0xA5 carry the
// BPM directly, so this is the only tempo conversion the source needs.
std::uint16_t tempoWordForBpm(int bpm) {
  const double word = static_cast<double>(std::clamp(bpm, 1, 1000)) * codec::akao::kFf7TempoDivisor;
  return static_cast<std::uint16_t>(std::clamp<long>(std::lround(word), 1, 65535));
}

int clampKey(int key) { return std::clamp(key, 0, 127); }

// "0x22" for the report (std::to_string gives decimal, and the format's versions are named in hex).
std::string hexByte(int value) {
  constexpr char kDigits[] = "0123456789ABCDEF";
  const int byte = value & 0xFF;
  std::string text = "0x";
  text += kDigits[(byte >> 4) & 0xF];
  text += kDigits[byte & 0xF];
  return text;
}

// 0x84 pan: the source's centre is 0x41 (65), the model's is 64, and the source range is 1..0x81.
// `round((arg-1) * 127/128)` maps 0x41 -> 64 and leaves both ends inside 0..127 (docs/104 §4.2.2).
int panOperandFor(std::uint16_t argument) {
  const int source = std::clamp<int>(argument, 1, 0x81);
  return std::clamp((((source - 1) * 127) + 64) / 128, 0, 127);
}

// The 0x88 tuning stream, in semitones: the handler multiplies the signed 14-bit argument by the
// current record's +6 (positive argument) or +7 (negative) scaling byte and splits the product into
// a coarse byte (track+0x34, floor(product/8192)) and a fine byte (track+0x36, floor(product/64) &
// 0x7F), which the note path adds to the pitch as `coarse + fine/128` semitones - i.e. the audible
// offset is exactly `scale*arg/8192` semitones (docs/102 §6, docs/104 §3.4).
double transposeSemitones(std::uint16_t argument, const SntpRecord& record) {
  const int signedArg = argument >= 0x2000 ? static_cast<int>(argument) - 0x4000
                                           : static_cast<int>(argument);
  const double scale = signedArg < 0 ? static_cast<double>(record.scaleNegative)
                                     : static_cast<double>(record.scalePositive);
  const double semitones = scale * static_cast<double>(signedArg) / 8192.0;
  return std::floor(semitones * 128.0) / 128.0;
}

// The 0xC0 per-track pitch offset: coarse is a signed 6-bit semitone count, fine is the driver's
// asymmetric 7-bit fraction (0x00..0x7F = 0..+127, 0x80..0xFF = -1..-128), in 1/128 semitone.
double pitchOffsetSemitones(std::uint16_t argument) {
  int coarse = static_cast<int>((argument >> 8) & 0x3F);
  if (coarse >= 0x20) coarse -= 0x40;
  const int encoded = static_cast<int>(argument & 0xFF);
  const int fine = encoded < 0x80 ? encoded : (0x7F - encoded);
  return static_cast<double>(coarse) + static_cast<double>(fine) / 128.0;
}

// ============================ MEASURED LFO / PITCH-SLIDE LAWS ============================
//
// Measurement round 2026-10-20. Synthetic SNTp packs were played through the headless
// PSF-SPU-Player oracle (scratch/psxresearch/impl_sntp_lfo/: harness.py + measure_*.py build the
// packs, patch_psf writes them over the staged FF6 101a overlay, and the per-frame PITCH/VOLL/VOLR
// register series are the evidence). The engine updates all four modulators once per driver frame,
// 60 Hz on hardware. Every law below is measured; the trace files and the printed tables are in
// that directory.
//
//   vibrato 0xD2 depth D (s16) / 0xD3 limit L (s16), track+0x4A/+0x4C/+0x4E/+0x50
//     phase triangle between -L and +L, step D per frame; the pitch offset added to the packed
//     note pitch is phase/4096 semitones, so the swing is +-L/4096 st (= 0.0244*L cents) - the
//     register series measured +-6.3 c at L=0x100, +-25.1 c at 0x400, +-100.1 c at 0x1000. The
//     triangle period is 4L/D frames, i.e. Hz = 15*D/L; when D >= 2L it bounces every frame and
//     becomes a 30 Hz two-step square.
//
//   tremolo 0xD4 rate R (s8) / 0xD5 depth D (s16), track+0x52..+0x58
//     a triangle accumulator between +min(D, 0x7F-volume) and -D, added to the track volume before
//     the pan/volume law (the mixer clamps 0..0x7F). Measured: depth 0x40 at volume 0x7F swings the
//     VOLL register 3775..1855 = 127..63 of 127, depth 0x10 -> 3263 = 111 of 127. Period
//     2*(min(D,V)+min(D,0x7F-V))/|R| frames => Hz = 30*|R|/(min(D,V)+min(D,0x7F-V)); a rate at or
//     above that range bounces every frame (30 Hz square).
//
//   auto-pan 0xD0 depth D (s16) / 0xD1 limits (two 7-bit fields), track+0x42..+0x48
//     phase triangle between the two limits; pan = phase>>6 with endpoints (arg&0x7F)+1 and
//     (arg>>7)+1; Hz = 30*|D|/((hi-lo)<<6); a depth at or above the range bounces every frame
//     (30 Hz square). The pan law measured at volume 0x7F: one side stays at 3775 register units,
//     the other is 60*pan-65 for pan<=0x40 (or 60*(0x81-pan)-65 above), so the quiet side is
//     LINEAR in the pan value (docs/102 §6's auto-pan fields were right; the output law was not).
//
//   pitch slide 0xD6..0xDA: start S (0xD6, signed; 0xD9 raw; 0xDA negated), target T frames
//     (0xD7, progress reset) and speed V (0xD8, signed), track+0x5A/+0x5C/+0x60 with progress
//     +0x5E. The engine walks progress 0..T and adds
//        offset(x) = (2*V*x*(1-x) + S*x^2) / 256 semitones      (x = progress/T)
//     to the packed note pitch of every sounding voice. Measured final values: S=0x400 -> +3.97 st
//     (register 5151), S=0x200 -> +1.97 st, S=0xFE00 -> -2.01 st; S=0x400 with V=0xFE00 dips to
//     -0.5 st mid-slide and ends at +4 st (measure_pan_slide_legato.py).
//
//   LEGATO: there is NO slur / note-off / tie opcode in the SNTp driver (docs/102 §7.1 and the full
//   jump-table table). The oracle confirms it audibly: with the second note starting before the
//   first one's gate ends, the first note's KEYOFF still lands on its own gate end and the second
//   note takes a NEW voice (KEYON_LO mask 1 then 2). Overlap is two voices, which is exactly the
//   overlap-lane split this importer already performs.
//
// The model vocabulary used for the conversion: vibrato 0xB4 (delay, rate, shape) / 0xB5 depth /
// 0xB6 off; tremolo 0xB8 / 0xB9 / 0xBA; pan LFO 0xBC (rate, shape) / 0xBD depth / 0xBE off; pitch
// slide 0xA4 (length ticks, s8 semitone delta). None of these is invented - all are in
// codec/akao's opcode table and implemented by play::Player (docs/71 §3, docs/77 §2).

// Player::lfoRateHzForCode: (6.25 * 39) / (rateCode * formLoopLength). Shape 9 is the pure 16-step
// triangle, shape 1 the two-step square (play/lfo_forms.h).
constexpr double kModelLfoClockHz = 6.25 * 39.0;  // 243.75 Hz
constexpr int kModelTriangleShape = 9;
constexpr int kModelSquareShape = 1;
constexpr int kModelTriangleLoopLength = 16;
constexpr int kModelSquareLoopLength = 2;
constexpr int kModelFastLfoHz = 30;  // a per-frame two-step bounce on the 60 Hz engine clock

int lfoRateCodeForHz(double hz, int loopLength) {
  const double code = kModelLfoClockHz / (std::max(hz, 1.0e-6) * static_cast<double>(loopLength));
  return static_cast<int>(std::clamp<long>(std::lround(code), 1, 255));
}

int signedArg14(std::uint16_t argument) {
  return argument >= 0x2000 ? static_cast<int>(argument) - 0x4000 : static_cast<int>(argument);
}

int signedRate8(std::uint16_t argument) {
  const int byte = static_cast<int>(argument) & 0xFF;
  return byte >= 0x80 ? byte - 0x100 : byte;
}

// The Player's own vibrato depth law, mirrored exactly so the importer can solve for an operand:
//   depth16 = floor(d * factor / 128),  factor = (base*15)>>8 (bit7 clear) or base (bit7 set)
//   positive offset doubled; shape peak = +-32767 for the triangle
//   cents = 1200*log2((base + offset)/base) at a reference register of 4096 (the law is
//   pitch-relative, so the cents are a good base-independent approximation).
struct ModelVibratoSpan {
  double positiveCents = 0.0;
  double negativeCents = 0.0;
};
ModelVibratoSpan modelVibratoSpan(int depthOperand) {
  const double d = static_cast<double>(depthOperand & 0x7F);
  const double base = 4096.0;
  const double factor = (depthOperand & 0x80) != 0 ? base : std::floor(base * 15.0 / 256.0);
  const double depth16 = std::floor(d * factor / 128.0);
  const double positiveUnits = 2.0 * std::floor(depth16 * 32767.0 / 65536.0);
  const double negativeUnits = std::floor(depth16 * -32767.0 / 65536.0);
  ModelVibratoSpan span;
  span.positiveCents = 12.0 * std::log2((base + positiveUnits) / base) * 100.0;
  span.negativeCents = 12.0 * std::log2((base + negativeUnits) / base) * 100.0;
  return span;
}

// The depth operand whose measured peak-to-peak swing is nearest `peakToPeakCents` (the source's
// swing is symmetric, the model's is not: positive offsets are doubled, docs/82 §1.3).
int modelVibratoDepthForSwing(double peakToPeakCents) {
  int best = 0;
  double bestError = 1.0e9;
  for (int operand = 0; operand <= 0xFF; ++operand) {
    const ModelVibratoSpan span = modelVibratoSpan(operand);
    const double error = std::abs((span.positiveCents - span.negativeCents) - peakToPeakCents);
    if (error < bestError) {
      bestError = error;
      best = operand;
    }
  }
  return best;
}

// The model tremolo/pan-LFO depth operands are a fraction of 128: the Player multiplies the note's
// own volume by (1 + depth/128 * wave).
int modelTremoloDepthForSwing(double swing) {
  return static_cast<int>(std::clamp<long>(std::lround(swing * 128.0), 1, 127));
}
int modelPanLfoDepthForSwing(double swing) {
  return static_cast<int>(std::clamp<long>(std::lround(swing * 128.0), 1, 127));
}

// The measured source pan law at volume 0x7F (register units): one side is always 3775, the quiet
// side is (60*pan-65) for pan <= 0x40 and (60*(0x81-pan)-65) above it.
double sourcePanQuietGain(int pan) {
  const int units = pan <= 0x40 ? 60 * pan - 65 : 60 * (0x81 - pan) - 65;
  return std::clamp(static_cast<double>(units) / 3775.0, 0.0, 1.0);
}

// The note-on gain law, folded into the model's expression lane (docs/102 §5, docs/104 §4.4):
//
//   source relative gain = (record+2 + 1)/128 * (bank+0xB)/128 * (track_side+1)/128
//   track_side           = (track volume * velocity) >> 7
//
// The model's gain is `expression/127 * volume/127` with the track volume mapped identically to
// 0xA3, so `A8 = round(velocity * (record volume + 1) * bank global volume / 16643)` reproduces the
// source's per-voice level relative to the model's own full scale (16643 = 128^4 / 127^2). Without
// this fold a converted song plays up to 4x hot, because the bank's `+0xB` byte is usually 0x1E.
// The record's PAN cannot be expressed per note in the model (0xAA is track state) and is counted as
// approximated in the report; 919/987 FF6 and 760/762 CT records are centre anyway.
int expressionOperandFor(std::uint16_t argument, const SntpRecord& record, std::uint8_t bankVolume) {
  const int velocity = static_cast<int>((argument >> 7) & 0x78);
  const double scaled = static_cast<double>(velocity) *
                        static_cast<double>(static_cast<int>(record.volume) + 1) *
                        static_cast<double>(std::max<int>(bankVolume, 1)) / 16643.0;
  return std::clamp(static_cast<int>(std::lround(scaled)), 0, 127);
}

// ---------------------------------------------------------------------------------------------------
// Loops and tempo: the song-level lanes
// ---------------------------------------------------------------------------------------------------
struct LoopPair {
  int startTick = 0;
  int endTick = -1;  // -1 until the matching 0x85 jump is seen (an unmatched slot definition)
  int count = 0;
  bool infinite = false;
  int startSeq = 0;  // stream index of the saved loop target (the first body event)
  int endSeq = 0;    // stream index of the 0x85 jump
};

struct TempoChange {
  int tick = 0;
  int bpm = 120;
};

// Resolve the 0x90..0x97 / 0x85 loop protocol for one track (docs/102 §6, docs/103 §6.1): a
// loop-start slot saves the word after the command (the driver skips one word - normally the 0xFF
// loop-body marker, whose delta is always 0), and the 0x85 jump closes it. The counter argument is
// the number of PASSES the body plays, with 0x7F infinite and 0x7E "count from the game-side
// global" (OPEN; treated as two passes here and reported).
void resolveLoops(const RawTrack& track, std::vector<LoopPair>& pairs, int& orphanJumps,
                  int& repeatedSlotJumps, int& unmatchedDefinitions) {
  std::array<std::vector<std::size_t>, 8> open;  // slot -> indexes into `pairs`
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const RawEvent& event = track.events[i];
    if (event.opcode >= 0x90 && event.opcode <= 0x97) {
      const std::size_t slot = static_cast<std::size_t>(event.opcode - 0x90);
      LoopPair pair;
      // The saved target is the word after the skipped one (the handler stores ptr_after_cmd + 4).
      const std::size_t target = i + 2;
      if (target < track.events.size()) {
        pair.startTick = track.events[target].tick;
      } else {
        pair.startTick = event.tick + event.delta;
      }
      pair.count = event.argument;
      pair.startSeq = static_cast<int>(i) + 2;
      open[slot].push_back(pairs.size());
      pairs.push_back(pair);
    } else if (event.opcode == 0x85) {
      const std::size_t slot = static_cast<std::size_t>(std::min<int>(event.argument, 7));
      if (open[slot].empty()) {
        ++orphanJumps;
        continue;
      }
      LoopPair& pair = pairs[open[slot].back()];
      pair.endTick = event.tick;
      pair.endSeq = static_cast<int>(i);
      pair.infinite = pair.count == 0x7F;
      if (!pair.infinite && pair.count == 0x7E) pair.count = 2;  // the game-side global (OPEN)
      open[slot].pop_back();
      if (!open[slot].empty()) ++repeatedSlotJumps;
    }
  }
  // Slot definitions the track never jumps back to (the corpus has none; a malformed stream could).
  for (const auto& list : open) unmatchedDefinitions += static_cast<int>(list.size());
}

}  // namespace

// ---------------------------------------------------------------------------------------------------
// Detection (kept structural and cheap: the registry asks these before importing)
// ---------------------------------------------------------------------------------------------------

bool looksLikeSntpImage(std::span<const std::uint8_t> imageBytes, std::uint32_t imageVma) noexcept {
  const Image image(imageBytes, imageVma);
  if (image.size() < 0x40) return false;
  for (std::uint32_t offset = 0; offset + 4 <= image.size(); ++offset) {
    const std::uint32_t vma = imageVma + offset;
    const auto bytes = image.spanAt(vma, 4);
    if (bytes.size() != 4 || std::memcmp(bytes.data(), kSntp, 4) != 0) continue;
    if (validSntpPack(image, vma)) return true;
  }
  return false;
}

std::string sntpGameId(std::span<const std::uint8_t> imageBytes,
                       std::uint32_t imageVma) noexcept {
  const Image image(imageBytes, imageVma);
  for (std::uint32_t offset = 0; offset + 4 <= image.size(); ++offset) {
    const std::uint32_t vma = imageVma + offset;
    const auto bytes = image.spanAt(vma, 4);
    if (bytes.size() != 4 || std::memcmp(bytes.data(), kSntp, 4) != 0) continue;
    if (!validSntpPack(image, vma)) continue;
    const std::uint32_t overlayBase = vma - 12;
    if (overlayBase == kFf6OverlayBase) return "ff6psx";
    if (overlayBase == kCtOverlayBase) return "ctpsx";
    return {};
  }
  return {};
}

// ---------------------------------------------------------------------------------------------------
// The decoder
// ---------------------------------------------------------------------------------------------------

Result<PsxImport> importSntp(std::span<const std::uint8_t> imageBytes, std::uint32_t imageVma,
                             const PsxImportOptions& options) {
  (void)options;  // mergeEmptyTracks/maxSeconds do not apply: the songs carry <= 16 tracks and the
                  // model is tick-exact, so nothing is merged or clamped away.
  PsxImport out;
  if (imageBytes.empty()) {
    return Result<PsxImport>{PsxImport{}, Error{Code::TooSmall, "empty image", 0}};
  }
  const Image image(imageBytes, imageVma);
  if (image.size() < 0x40) {
    return Result<PsxImport>{PsxImport{}, Error{Code::TooSmall, "the image is smaller than a SNTp song pack", 0}};
  }
  PackLocation pack;
  if (!locatePack(image, pack)) {
    return Result<PsxImport>{
        PsxImport{},
        Error{Code::NoSequence,
              "no SNTp pack (descriptor {2,0x0C,seq_off} + bank magic + 0x22/0x23 sequence header) in the image",
              0}};
  }
  out.game = pack.game;
  out.family = "tose-sntp";

  Error error;
  SntpBank bank;
  const std::int64_t tableBytes = static_cast<std::int64_t>(pack.seqVma) - static_cast<std::int64_t>(pack.bankVma) -
                                  0x10 - 16 * static_cast<std::int64_t>(image.u16(pack.bankVma + 8));
  if (tableBytes < 0 || (tableBytes % 2) != 0) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::CorruptHeader, "the SNTp bank does not end exactly at seq_off", pack.bankVma}};
  }
  const int tableLength = static_cast<int>(tableBytes / 2);
  if (!parseBank(image, pack.bankVma, tableLength, bank, error)) {
    return Result<PsxImport>{PsxImport{}, error};
  }
  if (bank.count == 0) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::CorruptHeader, "the SNTp bank declares no instrument records", pack.bankVma}};
  }
  SequenceHeader header;
  if (!parseSequence(image, pack.seqVma, header, error)) {
    return Result<PsxImport>{PsxImport{}, error};
  }

  PsxImportStats& stats = out.stats;
  stats.sourceTracks = header.trackCount;

  // ---- walk every track (the census includes the conductor/stop track and note-less setup tracks) --
  std::vector<RawTrack> tracks(header.trackCount);
  int unknownWords = 0;
  int fractionalTimes = 0;
  int malformedTracks = 0;
  int sourceTempos = 0;
  std::vector<TempoChange> tempoChanges;
  int clampedGates = 0;
  std::uint32_t previousPtr = 0;
  for (std::uint8_t i = 0; i < header.trackCount; ++i) {
    const std::uint32_t entry = header.entries[i];
    const std::uint32_t ptr = header.dataVma + (entry & ~3u);
    const std::uint32_t nextEntry = i + 1 < header.trackCount ? header.entries[i + 1] : 0;
    const std::uint32_t end = i + 1 < header.trackCount ? header.dataVma + (nextEntry & ~3u) : image.endVma();
    if (!image.contains(ptr, 4) || end <= ptr || ptr < previousPtr) {
      return Result<PsxImport>{PsxImport{},
                               Error{Code::TrackOutOfRange, "a SNTp track pointer is outside the sequence",
                                     pack.seqVma + ptr}};
    }
    previousPtr = ptr;
    walkTrack(image, ptr, end, tracks[i], unknownWords, fractionalTimes);
    if (tracks[i].malformed) ++malformedTracks;
    for (const RawEvent& event : tracks[i].events) {
      if (event.opcode == 0xA5) {
        ++sourceTempos;
        tempoChanges.push_back(TempoChange{event.tick, event.argument});
      }
      if (event.note && event.escapedDuration && event.duration > kMaxNoteTicks) ++clampedGates;
    }
    stats.sourceEvents += static_cast<int>(tracks[i].events.size());
  }
  for (RawTrack& track : tracks) {
    for (RawEvent& event : track.events) {
      if (event.note && event.escapedDuration) event.duration = std::min(event.duration, kMaxNoteTicks);
    }
  }

  // ---- the TOSE noise layer, pre-scanned before the bank is built -----------------------------------
  //
  // The driver reaches the chip's noise generator through the setup/effect path, not a note opcode:
  // 0x8C with bit 0x2000 CLEAR is the explicit-voice trigger (it keyed voice 0 on Slam Shuffle with
  // SSA never written, NON=1 and ADSR1 0xBE0F), and 0xA0 carries the operand written to SPUCNT
  // bits 8..13, which is the chip-wide noise clock (the shared generator's rate, per nocash). The
  // trigger needs a synthetic model track, so its presence has to be known before the bank gets its
  // extra noise articulation.
  int noiseTriggerTick = -1;
  int noiseClockOperand = -1;
  int noiseTriggerSites = 0;
  int noiseReleaseCommands = 0;
  int noiseClockCommands = 0;
  for (const RawTrack& track : tracks) {
    for (const RawEvent& event : track.events) {
      if (event.opcode == 0xA0) {
        if (noiseClockOperand < 0) noiseClockOperand = static_cast<int>(event.argument) & 0x3F;
        ++noiseClockCommands;
      } else if (event.opcode == 0x8C) {
        if ((event.argument & 0x2000) != 0) {
          ++noiseReleaseCommands;
        } else {
          ++noiseTriggerSites;
          if (noiseTriggerTick < 0) noiseTriggerTick = event.tick;
        }
      }
    }
  }
  if (noiseClockOperand < 0) noiseClockOperand = 0x37;  // Slam Shuffle's measured operand

  // ---- the shared library bank: the song's samples live there, not in the overlay ------------------
  GlobalBank global;
  if (!locateGlobalBank(image, global)) {
    return Result<PsxImport>{
        PsxImport{},
        Error{Code::NoSequence,
              "the SNTp image carries no library sample bank (the shared SNTp bank at 0x801F8000 with its "
              "payload at 0x80180000); a .psf whose _lib did not resolve cannot be converted",
              0}};
  }
  const auto imageBytesView = image.bytes();
  const std::uint32_t payloadOffset = global.payloadVma - image.baseVma();
  const std::uint32_t payloadEnd = payloadOffset + global.payloadSize;

  // ---- the per-song sample bodies: the driver's own per-song table start, delimited by the sample's
  //      own ADPCM END block (and its own LOOP START flag). Deduplicated by sample id. -----------------
  std::map<int, int> sampleIndexForId;  // sample id -> PsxSampleSpec index
  std::vector<PsxSampleSpec> samples;
  std::vector<std::uint32_t> sampleStarts;   // 8-byte units, per spec (for PsxSampleOrigin)
  int sampleTableDivergences = 0;
  int sampleStartsOutsidePayload = 0;
  int sampleBodiesWithoutEnd = 0;
  int sampleLoops = 0;
  int sampleOneShots = 0;
  int sampleRepeatWithoutStart = 0;
  int firstDivergentSample = -1;
  for (std::size_t recordIndex = 0; recordIndex < bank.records.size(); ++recordIndex) {
    const SntpRecord& record = bank.records[recordIndex];
    const int sampleId = record.sampleId;
    if (sampleIndexForId.count(sampleId) != 0) continue;
    std::uint32_t startUnits = 0;
    if (sampleId < static_cast<int>(bank.table.size())) {
      startUnits = bank.table[static_cast<std::size_t>(sampleId)];
    } else if (sampleId < static_cast<int>(global.bank.table.size())) {
      startUnits = global.bank.table[static_cast<std::size_t>(sampleId)];
    } else {
      return Result<PsxImport>{
          PsxImport{},
          Error{Code::CorruptHeader,
                "SNTp record " + std::to_string(recordIndex) + " names sample id " + std::to_string(sampleId) +
                    " outside both the per-song and the library sample tables",
                bank.vma}};
    }
    if (sampleId < static_cast<int>(global.bank.table.size()) &&
        startUnits != global.bank.table[static_cast<std::size_t>(sampleId)]) {
      ++sampleTableDivergences;
      if (firstDivergentSample < 0) firstDivergentSample = sampleId;
    }
    const std::uint64_t startByte64 = static_cast<std::uint64_t>(startUnits) * 8u;
    if (startByte64 >= global.payloadSize) {
      ++sampleStartsOutsidePayload;
      continue;
    }
    const std::uint32_t startByte = payloadOffset + static_cast<std::uint32_t>(startByte64);
    // The body runs to the first block carrying END (the hardware's own delimiter); the loop address
    // is the LAST block carrying LOOP START before it (the hardware latches the repeat address on
    // every such block, so the last one wins).
    //
    // DO NOT "SIMPLIFY" THIS TO `findPsxLoopOffset`/`psxSampleLoops` (psx_common.h): those are the
    // Sony VAB path's helpers. The SNTp corpus identifies a looping sample by its END block carrying
    // the REPEAT flag (512/677 used FF6 sample references loop, 165 are one-shots), and the audible
    // loop address is the last LOOP START block - measured against the SPU oracle: FF6 101a voice 0
    // logs LSA 24762 for SSA 24650 (+896 bytes) and nax wraps 25240 -> 24764, which is exactly the
    // last bit-2 block of sample id 44 before its END block. The engine-specific rule is authoritative
    // here; the helper is a fallback for banks that only expose a plain flag scan.
    std::uint32_t bodyEnd = 0;
    std::uint32_t loopBlock = 0;
    bool sawLoopStart = false;
    bool endRepeats = false;
    for (std::uint32_t at = startByte; at + 16 <= payloadEnd && at + 16 - startByte <= kMaxSampleBytes; at += 16) {
      const std::uint8_t flags = imageBytesView[at + 1];
      if ((flags & kFlagLoopStart) != 0) {
        loopBlock = at;
        sawLoopStart = true;
      }
      if ((flags & kFlagEnd) != 0) {
        endRepeats = (flags & kFlagRepeat) != 0;
        bodyEnd = at + 16;
        break;
      }
    }
    if (bodyEnd == 0) {
      // No END block inside the cap: use the library table's next entry as the span and report it.
      ++sampleBodiesWithoutEnd;
      if (sampleId + 1 < static_cast<int>(global.bank.table.size())) {
        bodyEnd = payloadOffset + static_cast<std::uint32_t>(global.bank.table[static_cast<std::size_t>(sampleId + 1)]) * 8u;
      } else {
        bodyEnd = payloadEnd;
      }
      bodyEnd = std::min(bodyEnd, payloadEnd);
      if (bodyEnd <= startByte) continue;
    }
    PsxSampleSpec spec;
    spec.imageOffset = startByte;
    spec.bytes = bodyEnd - startByte;
    spec.sourceIndex = sampleId;
    const bool loops = endRepeats && sawLoopStart && loopBlock > startByte;
    if (loops) {
      spec.loopOffset = loopBlock - startByte;
      spec.loops = true;
      ++sampleLoops;
    } else {
      spec.loopOffset = 0;
      spec.loops = false;
      if (endRepeats && !sawLoopStart) ++sampleRepeatWithoutStart;
      ++sampleOneShots;
    }
    sampleIndexForId[sampleId] = static_cast<int>(samples.size());
    sampleStarts.push_back(startUnits);
    samples.push_back(spec);
  }
  if (samples.empty()) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::CorruptHeader, "the SNTp song's records reference no usable sample body",
                           bank.vma}};
  }

  // ---- the user's names, joined by CONTENT (docs/111 section 7) -------------------------------------
  //
  // THE MANIFESTS ARE KEYED BY THE SHA-256 OF THE COPIED BODY, so the join is over exactly the bytes this
  // import just decided to copy -- not a slot id, not a file name, not an index. That is what makes a name
  // typed once in tools/name_psx_samples.py follow the sample into a different song, and what will make it
  // follow the same body into a disc image. An empty answer is the neutral state: the record keeps the
  // existing `SNTp record N (sample X)` placeholder, so an unnamed body never reads as a name.
  std::vector<std::string> sampleNames(samples.size());
  int namedSamples = 0;
  const std::span<const std::uint8_t> imageBytesForNames = image.bytes();
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const PsxSampleSpec& spec = samples[i];
    if (spec.imageOffset > imageBytesForNames.size()) continue;
    const std::size_t available = imageBytesForNames.size() - spec.imageOffset;
    const std::size_t length = std::min<std::size_t>(spec.bytes, available);
    if (length == 0) continue;
    sampleNames[i] =
        psxSampleNameForBody(pack.game, imageBytesForNames.subspan(spec.imageOffset, length));
    if (!sampleNames[i].empty()) ++namedSamples;
  }

  // ---- one articulation per record: the bank's program number IS the record index -----------------
  std::vector<PsxArtSpec> arts;
  arts.reserve(bank.records.size());
  int badRecordSamples = 0;
  int namedRecords = 0;
  for (std::size_t recordIndex = 0; recordIndex < bank.records.size(); ++recordIndex) {
    const SntpRecord& record = bank.records[recordIndex];
    int sampleIndex = 0;
    bool knownSample = false;
    const auto found = sampleIndexForId.find(record.sampleId);
    if (found != sampleIndexForId.end()) {
      sampleIndex = found->second;
      knownSample = true;
    } else {
      ++badRecordSamples;
    }
    PsxArtSpec art;
    art.sampleIndex = sampleIndex;
    art.adsr1 = record.adsr1;
    art.adsr2 = record.adsr2;
    // The +4 word is the tuning word the driver hands libsnd's note+fine pitch calculator: the high
    // byte is the base note (the unity key) and the low byte the fine shift, in libsnd's 1/128
    // semitone fine unit. This is the measured reading (docs/102 §3.2 marks the bit split INFERRED;
    // the SPU oracle's PITCH for FF6 101a's instrument 9 matches it to ~0.4 cent), recorded here and
    // in the diagnostics rather than guessed silently.
    art.unityKey = static_cast<int>(record.tuneWord >> 8);
    art.fineTuneCents = static_cast<double>(record.tuneWord & 0xFF) * 100.0 / 128.0;
    // A name from the user's manifest REPLACES the placeholder. The row/volume/pan facts stay in the
    // bank and the report; they are not lost, they are simply not what the instrument list should say
    // once the user has told us what the sample is.
    if (knownSample && !sampleNames[static_cast<std::size_t>(sampleIndex)].empty()) {
      art.label = sampleNames[static_cast<std::size_t>(sampleIndex)];
      ++namedRecords;
    } else {
      art.label = "SNTp record " + std::to_string(recordIndex) + " (sample " +
                  std::to_string(record.sampleId) + ", vol " + std::to_string(record.volume) +
                  ", pan " + std::to_string(record.pan) + ")";
    }
    arts.push_back(std::move(art));
  }
  if (!pack.game.empty()) {
    stats.note("names: " + std::to_string(namedRecords) + " of " + std::to_string(bank.records.size()) +
               " instrument record(s) and " + std::to_string(namedSamples) + " of " +
               std::to_string(samples.size()) + " copied sample body/bodies carry a name from " +
               "instruments/" + pack.game +
               ".sample_names.json (content SHA-256 join, docs/111 section 7; an unnamed body keeps the "
               "placeholder)");
  }
  // The noise voice is not a bank record: its envelope is the driver's own fixed one, measured on the
  // oracle at Slam Shuffle's 0x8C key-on (ADSR1 0xBE0F = attack shift 15 / step 2 / exponential, decay
  // 0, sustain level 15, sustain rate 11; ADSR2 0 -> the envelope holds at the ceiling, which is what
  // the oracle's ENVX does). It reuses the first copied sample because a NON voice's sample address is
  // never fetched. `stats.programs` keeps counting RECORDS so the corpus census is unchanged; the
  // articulation is reported separately.
  int noiseArtIndex = -1;
  if (noiseTriggerTick >= 0) {
    PsxArtSpec noise;
    noise.sampleIndex = 0;
    noise.adsr1 = 0xBE0F;
    noise.adsr2 = 0x0000;
    noise.unityKey = 60;
    noise.label = "noise generator (0x8C explicit-voice trigger)";
    arts.push_back(std::move(noise));
    noiseArtIndex = static_cast<int>(arts.size()) - 1;
  }
  {
    PsxBankBuild build = buildPsxBank(image, samples, arts);
    out.bank = std::move(build.bank);
    out.samples = std::move(build.origins);
    stats.programs = static_cast<int>(bank.records.size());  // source records, not the noise art
    stats.samples = static_cast<int>(out.samples.size());
    stats.sampleBytes = static_cast<int>(out.bank.samples.size());
    // The report keeps the SOURCE identity too: which 8-byte unit of the payload table each copied
    // sample came from (`PsxSampleOrigin::sourceOffset` is otherwise the image offset 0).
    for (PsxSampleOrigin& origin : out.samples) {
      const int index = origin.sourceIndex;
      if (index < 0) continue;
      for (std::size_t s = 0; s < samples.size(); ++s) {
        if (samples[s].sourceIndex != index) continue;
        origin.sourceOffset = sampleStarts[s] * 8u;
        origin.sourceLoopOffset = samples[s].loopOffset;
        break;
      }
    }
  }
  out.hasBank = true;
  out.bankLabel = "TOSE SNTp (" + (pack.game.empty() ? std::string("unknown overlay") : pack.game) + "): " +
                  std::to_string(bank.count) + " instrument record(s), " + std::to_string(stats.samples) +
                  " sample(s), " + std::to_string(stats.sampleBytes) +
                  " byte(s) of PSX ADPCM from the library bank at 0x80180000";

  // ---- the conversion walk: per source track, its notes plus the track-level state ----------------
  //
  // THE TARGET IS MONOPHONIC PER TRACK, SO OVERLAPPING NOTES NEED LANES. The FF9 AKAO V3 byte stream
  // advances time only through note/tie/rest bytes, so a note that starts while the previous note on
  // the same model track is still sounding is unencodable and the writer drops it (the user-visible
  // defect: FF5 75 notes -> 70). The source engine is 24-voice polyphonic (docs/102 §5/§8: a track's
  // gate only decides when its own voice is released), so each source track's notes are split greedily
  // onto lanes - a note goes on the first lane whose last note ends at or before its onset, else a new
  // lane - and each lane becomes one model track whose notes never overlap. Track-level state (volume,
  // pan, reverb depth, the program/expression/reverb bakes and the loop markers) is replicated onto
  // every lane, so a lane sounds exactly like its source track. Deterministic order: source track
  // ascending, then lane.
  const int maxTracks = std::clamp(options.maxModelTracks, 1, codec::akao::kMaxModelTracks);

  struct LaneNote {
    int tick = 0;
    int duration = 0;
    int key = 0;
    std::uint8_t opcode = 0;
    int program = -1;
    int expression = 127;
    bool reverbSend = false;
    bool escapedDuration = false;
    int seq = 0;             // stream position of the note event, for mid-note automation
    double onsetTuning = 0.0;  // 0x88 transpose + 0xC0 offset in force at the onset (semitones)
    int trackPan = 64;       // the 0x84 pan state at the onset, as a model 0xAA operand
    int recordPan = 0x40;    // the instrument record's +3 pan field (0x40 = centre)
  };
  // One raw modulation command (0xD0..0xDA) with the track volume in force, so the tremolo law can
  // be solved later without re-walking: the engine clips its swing against the current volume.
  struct ModulationCommand {
    int tick = 0;
    std::uint8_t opcode = 0;
    std::uint16_t argument = 0;
    int volume = 127;
  };
  // One measured pitch-slide traversal: `0xD7` starts it, T frames long, with the quadratic
  // offset(x) = (2*speed*x*(1-x) + start*x^2)/256 semitones.
  struct SlideSegment {
    int startTick = 0;
    int endTick = 0;
    int startSemitone = 0;   // S, in 1/256 semitone units, so offset(x) = (...) / 256
    int speedSemitone = 0;   // V, same units
    int targetCalls = 0;     // T (the progress target in engine frames)
    int durationTicks = 0;   // T converted to source ticks at the tempo in force
  };
  // One 0x88 (or 0xC0) write, with the stream position that wrote it and the semitone value the
  // driver puts into track+0x34/+0x36. The 0x88 handler recomputes the track pitch and the per-frame
  // engine rewrites every sounding voice's pitch from it (measured: the oracle's PITCH writes move
  // while a note is held - "Huh!"'s rising glide, "Gau"'s vibrato), so a write whose seq is AFTER a
  // note's own event and whose tick is before that note's gate end is a BEND, not tuning.
  struct PitchAutomation {
    int seq = 0;
    int tick = 0;
    double semitones = 0.0;  // transpose (0x88) + pitch offset (0xC0), in semitones
  };
  struct SourcePlan {
    std::vector<LaneNote> notes;                  // in source order (onsets non-decreasing)
    std::vector<codec::akao::Event> stateEvents;  // A3/AA/EA and the LFO arms: replicated onto every lane
    std::vector<LoopPair> loops;
    std::vector<ModulationCommand> modulation;    // 0xD0..0xDA in tick order
    std::vector<SlideSegment> slides;             // resolved 0xD7 traversals
    std::vector<PitchAutomation> pitchAutomation; // every 0x88/0xC0 write, in stream order
  };
  std::vector<SourcePlan> plans(header.trackCount);
  std::vector<bool> hasNotes(header.trackCount, false);
  int noteTracks = 0;
  int notes = 0;
  int rests = 0;
  int overlaps = 0;
  int restGaps = 0;
  int buttJoints = 0;
  int zeroGates = 0;
  int fractionalFineResidue = 0;
  int clampedKeys = 0;
  int programSwitches = 0;
  int volumeEvents = 0;
  int panEvents = 0;
  int expressionEvents = 0;
  int reverbEvents = 0;
  int reverbDepthEvents = 0;
  int reverbTypeArg = -1;
  int transposeEvents = 0;
  int pitchOffsetEvents = 0;
  int droppedEvents = 0;
  int noopCommands = 0;
  int silentCallbacks = 0;
  int retriggerCommands = 0;
  int loopBodyMarkers = 0;
  int trackIdMarkers = 0;
  int orphanLoopJumps = 0;
  int repeatedSlotJumps = 0;
  int unmatchedLoopDefinitions = 0;
  int mixCommands = 0;
  int reverbDelayCommands = 0;
  int packedConfigCommands = 0;
  int unmatchedRecordIndexes = 0;
  int panOverrides = 0;  // 0x84 pan writes the source's per-frame auto-pan overwrites (model: base pan)

  for (std::uint8_t i = 0; i < header.trackCount; ++i) {
    RawTrack& track = tracks[i];
    resolveLoops(track, plans[i].loops, orphanLoopJumps, repeatedSlotJumps, unmatchedLoopDefinitions);
    for (const RawEvent& event : track.events) {
      if (!event.note) continue;
      hasNotes[i] = true;
      ++noteTracks;
      break;
    }
  }
  stats.sourceTracks = header.trackCount;
  stats.droppedTracks = header.trackCount - noteTracks;

  // The tempo lane is global (0xA5 is a player command, not a track one): the header BPM at tick 0
  // and every change at its own tick, written onto the first kept track.
  std::vector<codec::akao::Event> tempoLane;
  {
    codec::akao::Event headerTempo;
    headerTempo.tick = 0;
    headerTempo.opcode = 0xE8;
    headerTempo.category = codec::akao::Category::Tempo;
    headerTempo.mnemonic = "Tempo";
    headerTempo.operandBytes = 2;
    const std::uint16_t period = tempoWordForBpm(header.tempoBpm);
    headerTempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    headerTempo.raw[1] = static_cast<std::uint8_t>(period >> 8);
    headerTempo.operand = period;
    tempoLane.push_back(headerTempo);
    for (const TempoChange& change : tempoChanges) {
      codec::akao::Event event;
      event.tick = change.tick;
      event.opcode = 0xE8;
      event.category = codec::akao::Category::Tempo;
      event.mnemonic = "Tempo";
      event.operandBytes = 2;
      const std::uint16_t changePeriod = tempoWordForBpm(change.bpm);
      event.raw[0] = static_cast<std::uint8_t>(changePeriod & 0xFF);
      event.raw[1] = static_cast<std::uint8_t>(changePeriod >> 8);
      event.operand = changePeriod;
      tempoLane.push_back(event);
    }
    std::stable_sort(tempoLane.begin(), tempoLane.end(),
                     [](const codec::akao::Event& a, const codec::akao::Event& b) { return a.tick < b.tick; });
    stats.tempoEvents = static_cast<int>(tempoLane.size());
  }

  auto emitControl = [](std::vector<codec::akao::Event>& events, int tick, std::uint8_t opcode,
                        codec::akao::Category category, const char* mnemonic, int operand) {
    codec::akao::Event event;
    event.tick = tick;
    event.opcode = opcode;
    event.category = category;
    event.mnemonic = mnemonic;
    if (operand >= 0) {
      event.operandBytes = 1;
      event.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
      event.operand = operand;
    }
    events.push_back(event);
  };
  // Multi-operand controls (0xB4/0xB8/0xBC take three/two/two raw bytes; 0xA4 takes length and a
  // signed semitone delta). The bytes are the ground truth for the writer, so they are written as
  // given and `operand` is the little-endian convenience the report uses.
  auto emitBytes = [](std::vector<codec::akao::Event>& events, int tick, std::uint8_t opcode,
                      codec::akao::Category category, const char* mnemonic,
                      std::initializer_list<int> bytes) {
    codec::akao::Event event;
    event.tick = tick;
    event.opcode = opcode;
    event.category = category;
    event.mnemonic = mnemonic;
    event.operandBytes = static_cast<std::uint8_t>(bytes.size());
    std::size_t index = 0;
    std::int32_t operand = 0;
    for (const int value : bytes) {
      if (index < event.raw.size()) {
        event.raw[index] = static_cast<std::uint8_t>(value & 0xFF);
        operand |= static_cast<std::int32_t>(value & 0xFF) << (8 * static_cast<int>(index));
      }
      ++index;
    }
    event.operand = operand;
    events.push_back(event);
  };

  for (std::uint8_t i = 0; i < header.trackCount; ++i) {
    if (!hasNotes[i]) continue;
    const RawTrack& track = tracks[i];
    SourcePlan& plan = plans[i];
    const SntpRecord* record = &bank.records.front();
    int recordIndex = 0;
    double transpose = 0.0;      // semitones from the 0x88 stream (already floor-quantised)
    double pitchOffset = 0.0;    // semitones from 0xC0
    int volume = 127;
    int pan = 64;
    bool trackReverb = false;
    int walkAutoPanDepth = 0;
    int walkAutoPanLimits = -1;
    int previousNoteEnd = -1;
    bool previousNoteEscaped = false;
    int noteIndexInTrack = 0;
    int eventSeq = 0;  // stream position, so mid-note automation can be ordered after its note
    for (const RawEvent& event : track.events) {
      const int tick = event.tick;
      const int thisSeq = eventSeq++;
      if (event.note) {
        if (recordIndex < 0 || recordIndex >= static_cast<int>(bank.records.size())) {
          ++unmatchedRecordIndexes;
          recordIndex = 0;
        }
        record = &bank.records[static_cast<std::size_t>(recordIndex)];
        // The note: key = opcode + the 0x88/0xC0 tuning state (the model has no per-note tuning lane);
        // the sub-semitone residue is counted, not silently lost. The instrument bakes (A1/A8/C2/C3)
        // are attached to the lane note and written before it on whichever lane it lands on.
        const double totalPitch = static_cast<double>(event.opcode) + transpose + pitchOffset;
        const int rawKey = static_cast<int>(std::lround(totalPitch));
        const int key = clampKey(rawKey);
        if (key != rawKey) ++clampedKeys;
        if (std::abs(totalPitch - static_cast<double>(key)) > 0.02) ++fractionalFineResidue;
        LaneNote laneNote;
        laneNote.tick = tick;
        laneNote.duration = event.duration;
        laneNote.key = key;
        laneNote.opcode = noteOpcodeFor(key, event.duration);
        laneNote.program = recordIndex;
        // A8: the measured note-on gain law folded onto the linear expression lane.
        laneNote.expression = expressionOperandFor(event.argument, *record, bank.globalVolume);
        // C2/C3: the effective reverb send = the track's 0x89/0x8A state AND the record's +0xE bit 2.
        laneNote.reverbSend = trackReverb && (record->flags & 0x04) != 0;
        laneNote.escapedDuration = event.escapedDuration;
        laneNote.seq = thisSeq;
        laneNote.onsetTuning = transpose + pitchOffset;
        laneNote.trackPan = pan;
        laneNote.recordPan = record->pan;
        plan.notes.push_back(laneNote);
        ++notes;
        if (event.duration == 0) ++zeroGates;
        // The source-level legato census (reported in the diagnostics; the model's lanes deliberately
        // break the per-track adjacency, so this figure describes the SOURCE, pre-split).
        if (noteIndexInTrack > 0 && !previousNoteEscaped && !event.escapedDuration) {
          const int gap = tick - previousNoteEnd;
          if (gap < 0) {
            ++overlaps;
          } else if (gap == 0) {
            ++buttJoints;
          } else {
            ++restGaps;
            ++rests;
          }
        }
        previousNoteEnd = tick + std::max(event.duration, 0);
        previousNoteEscaped = event.escapedDuration;
        ++noteIndexInTrack;
        continue;
      }
      switch (event.opcode) {
        case 0x80:  // track stop: the stream walk already ended the track
          break;
        case 0x81:  // no-op marker whose argument is the editor's track index
          ++trackIdMarkers;
          break;
        case 0x83: {  // track volume -> A3 (operand identity after clamping 128 -> 127)
          const int target = std::clamp<int>(event.argument, 0, 127);
          if (target != volume) {
            emitControl(plan.stateEvents, tick, 0xA3, codec::akao::Category::Control, "Volume", target);
            volume = target;
          }
          break;
        }
        case 0x84: {  // track pan (source centre 0x41) -> AA (model centre 64)
          // While the 0xD0/0xD1 auto-pan is running, the driver rewrites the pan every frame, so a
          // 0x84 written inside the sweep has NO audible effect in the source; the converted model
          // applies it as the pan-LFO's base. Count it so the residual is named.
          const int lowEndpoint = (walkAutoPanLimits & 0x7F) + 1;
          const int highEndpoint = ((walkAutoPanLimits >> 7) & 0x7F) + 1;
          if (walkAutoPanDepth != 0 && walkAutoPanLimits >= 0 && lowEndpoint != highEndpoint) ++panOverrides;

          const int target = panOperandFor(event.argument);
          if (target != pan) {
            emitControl(plan.stateEvents, tick, 0xAA, codec::akao::Category::Control, "Pan", target);
            pan = target;
          }
          break;
        }
        case 0x85:  // loop jump: resolved into C8/CA (or C8/C9) after the walk
        case 0x90:
        case 0x91:
        case 0x92:
        case 0x93:
        case 0x94:
        case 0x95:
        case 0x96:
        case 0x97:
          break;  // loop protocol: the marks are emitted below, at the right ticks
        case 0x86:  // marker scan: never used by either corpus (docs/102 §6)
          ++droppedEvents;
          break;
        case 0x87:  // program change: the record index, baked as A1 before the next note
          if (event.argument < bank.count) {
            recordIndex = event.argument;
          } else {
            ++unmatchedRecordIndexes;
          }
          break;
        case 0x88:  // transpose/tuning stream: the track's pitch state, baked into note keys
          record = &bank.records[static_cast<std::size_t>(std::clamp(recordIndex, 0, static_cast<int>(bank.records.size()) - 1))];
          transpose = transposeSemitones(event.argument, *record);
          ++transposeEvents;
          // Also kept as a time-ordered control: if a note is SOUNDING at this tick the driver
          // retunes that voice (measured in the oracle's PITCH trajectory), which the note-key
          // bake alone cannot carry. The lane assembly turns the in-note part into A4/B4/B5/B6.
          plan.pitchAutomation.push_back(PitchAutomation{thisSeq, tick, transpose + pitchOffset});
          break;
        case 0x89:  // reverb send ON for this track
          trackReverb = true;
          break;
        case 0x8A:  // reverb send OFF
          trackReverb = false;
          break;
        case 0x8B:  // external callback: no hook in the PSF host, audibly inert
          ++silentCallbacks;
          break;
        case 0x8C:  // explicit-voice trigger: the noise trigger is carried by the synthetic track below
          if ((event.argument & 0x2000) != 0) {
            // Release-all-voices mode has no model equivalent (a track's voice is monophonic here).
            ++retriggerCommands;
            ++droppedEvents;
          } else {
            // The trigger itself becomes C4 NoiseOn + a long note on a dedicated track, built after
            // the lane assembly (the model needs a voice to enable noise on). Counted, not dropped.
          }
          break;
        case 0xA0:  // SPUCNT bits 8..13: the chip-wide noise clock, carried as model 0xAC
          emitControl(plan.stateEvents, tick, 0xAC, codec::akao::Category::Control, "NoiseClock",
                      static_cast<int>(event.argument) & 0x3F);
          break;
        case 0xA1:  // global audio mix/CD-volume setup: configuration, no audible PSF effect
          ++mixCommands;
          ++droppedEvents;
          break;
        case 0xA2: {  // reverb volume L/R -> EA ReverbDepth (the same 0..0x7FFF wet volume)
          const int signedVolume = event.argument >= 0x2000 ? static_cast<int>(event.argument) - 0x4000
                                                            : static_cast<int>(event.argument);
          const long scaled = static_cast<long>(signedVolume) * 4;
          const auto depth = static_cast<std::uint16_t>(
              static_cast<std::int16_t>(std::clamp<long>(scaled, -32768, 32767)));
          codec::akao::Event depthEvent;
          depthEvent.tick = tick;
          depthEvent.opcode = 0xEA;
          depthEvent.category = codec::akao::Category::Control;
          depthEvent.mnemonic = "ReverbDepth";
          depthEvent.operandBytes = 2;
          depthEvent.raw[0] = static_cast<std::uint8_t>(depth & 0xFF);
          depthEvent.raw[1] = static_cast<std::uint8_t>(depth >> 8);
          depthEvent.operand = depth;
          plan.stateEvents.push_back(depthEvent);
          break;
        }
        case 0xA3:  // reverb type/characteristics: carried in the sequence header
          reverbTypeArg = event.argument;
          break;
        case 0xA4:  // reverb delay/time: no target representation (depth only)
          ++reverbDelayCommands;
          ++droppedEvents;
          break;
        case 0xA5:  // tempo change: the global tempo lane (collected above)
          break;
        case 0xC0:  // per-track pitch offset: baked into the note keys
          pitchOffset = pitchOffsetSemitones(event.argument);
          ++pitchOffsetEvents;
          plan.pitchAutomation.push_back(PitchAutomation{thisSeq, tick, transpose + pitchOffset});
          break;
        case 0xFF:  // loop-body marker word
          ++loopBodyMarkers;
          break;
        case 0xD0:  // auto-pan depth (s16): carried as AA centre + 0xBC/0xBD/0xBE pan LFO
        case 0xD1:  // auto-pan limits: the triangle endpoints (two 7-bit fields)
        case 0xD2:  // vibrato depth (s16) + phase reset (no model phase reset: named approximation)
        case 0xD3:  // vibrato limit (s16): the triangle amplitude
        case 0xD4:  // tremolo rate (s8)
        case 0xD5:  // tremolo depth (s16), clipped by the engine against the track volume
        case 0xD6:  // pitch-slide start (s16)
        case 0xD7:  // pitch-slide target: duration in engine frames, resets progress
        case 0xD8:  // pitch-slide speed (s16)
        case 0xD9:  // pitch-slide start, raw (unsigned) variant
        case 0xDA:  // pitch-slide start, negated variant
          // The measured conversion happens after the walk, where the whole command sequence and the
          // track volume history are available (see "modulation conversion" below).
          if (event.opcode == 0xD0) walkAutoPanDepth = signedArg14(event.argument);
          if (event.opcode == 0xD1) walkAutoPanLimits = event.argument & 0x3FFF;
          plan.modulation.push_back(ModulationCommand{tick, event.opcode, event.argument, volume});
          break;
        default:
          if ((event.opcode >= 0xB0 && event.opcode <= 0xB8)) {
            ++packedConfigCommands;
            ++droppedEvents;
          } else if (event.opcode == 0x82 || (event.opcode >= 0x8D && event.opcode <= 0x8F) ||
                     (event.opcode >= 0x98 && event.opcode <= 0x9F) ||
                     (event.opcode >= 0xA6 && event.opcode <= 0xAF) ||
                     (event.opcode >= 0xB9 && event.opcode <= 0xBF) ||
                     (event.opcode >= 0xC1 && event.opcode <= 0xCF) ||
                     (event.opcode >= 0xDB && event.opcode <= 0xFE)) {
            // The default jump-table handler: a documented no-op (docs/102 §6). Nothing is audible,
            // so it is not a "dropped" event; it is counted so an unexpected opcode cannot pass
            // silently.
            ++noopCommands;
          } else {
            // Every byte 0x80..0xFF is accounted for by docs/102 §6, so this can only mean the walk
            // is no longer reading real words. Counted, and the caller's test fails on it.
            ++unknownWords;
          }
          break;
      }
    }
  }
  // ---- modulation conversion: 0xD0..0xDA -> the model's LFO / pitch-slide vocabulary -------------
  //
  // The measured laws are in the comment block at the top of this file; the short version is:
  // vibrato and tremolo are frame-clock triangles/squares whose depth and rate map onto 0xB4/0xB5 and
  // 0xB8/0xB9 (plus the shape operand), the auto-pan triangle maps onto 0xBC/0xBD around a 0xAA
  // centre, and the quadratic pitch-slide traversal maps onto 0xA4 ramps + a per-note key offset.
  // Source commands that the model cannot express exactly are CONVERTED (never dropped) and counted
  // in the diagnostics; the four `stats.*Commands` counters count the source commands carried.
  int vibratoApproximations = 0;   // operand could not reproduce the amplitude/rate exactly
  int tremoloAsymmetries = 0;      // source swing is clipped at the volume ceiling, model is symmetric
  int panLfoBoosts = 0;            // pan LFO raises the loud side where the source only attenuates
  int autoPanFreezes = 0;          // 0xD0=0 freezes the pan at its last value in the source
  int slideKeyClamps = 0;          // baked slide offset pushed the key outside 0..127
  int slideQuantisations = 0;      // A4 delta clamped into an int8 semitone step
  int pitchBendCommands = 0;       // A4 steps carrying mid-note 0x88/0xC0 movement
  int pitchVibratoCommands = 0;    // notes whose periodic 0x88 run became B4/B5/B6
  int pitchAutomationQuantisations = 0;  // sub-semitone movement the model cannot express

  // The engine frame clock to musical ticks: one engine call is 1/60 s, so a call count `c` spans
  // `c*BPM*48/60/60 = c*BPM/75` source ticks. Tempo changes are honoured at the slide's start tick.
  std::vector<std::pair<int, int>> tempoPoints;  // (tick, BPM)
  tempoPoints.emplace_back(0, static_cast<int>(header.tempoBpm));
  for (const TempoChange& change : tempoChanges) tempoPoints.emplace_back(change.tick, change.bpm);
  std::stable_sort(tempoPoints.begin(), tempoPoints.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });
  const auto bpmAtTick = [&tempoPoints](int tick) {
    int bpm = tempoPoints.empty() ? 120 : tempoPoints.front().second;
    for (const auto& point : tempoPoints) {
      if (point.first > tick) break;
      bpm = point.second;
    }
    return bpm;
  };
  // The measured slide trajectory in semitones. The engine computes progress 0..T-1 (the last update
  // is at x=(T-1)/T and the pitch is never recomputed after that), so the clamp below reproduces the
  // measured final value rather than the mathematical endpoint.
  const auto slideOffset = [](const SlideSegment& segment, int tick) {
    if (segment.durationTicks <= 0 || segment.targetCalls <= 0) return 0.0;
    double x = static_cast<double>(tick - segment.startTick) / static_cast<double>(segment.durationTicks);
    const double lastX = static_cast<double>(segment.targetCalls - 1) / static_cast<double>(segment.targetCalls);
    x = std::clamp(x, 0.0, lastX);
    const double start = static_cast<double>(segment.startSemitone);
    const double speed = static_cast<double>(segment.speedSemitone);
    return (2.0 * speed * x * (1.0 - x) + start * x * x) / 256.0;
  };

  for (std::uint8_t i = 0; i < header.trackCount; ++i) {
    if (!hasNotes[i]) continue;
    SourcePlan& plan = plans[i];
    if (plan.modulation.empty()) continue;

    // ---- the LFO registers the driver keeps per track (docs/102 §6) ----
    int autoPanDepth = 0;
    int autoPanLimits = -1;   // null until the first 0xD1, matching the driver's zeroed state
    int vibratoDepth = 0;
    int vibratoLimit = 0;
    int tremoloRate = 0;
    int tremoloDepthValue = 0;
    bool vibratoArmed = false;
    bool tremoloArmed = false;
    bool panArmed = false;
    int vibratoDepthOperand = -1;
    int vibratoRateCode = -1;
    int vibratoShape = -1;
    int tremoloDepthOperand = -1;
    int tremoloRateCode = -1;
    int tremoloShape = -1;
    int panDepthOperand = -1;
    int panRateCode = -1;
    int panShape = -1;
    int panCentre = -1;

    const auto updateVibrato = [&](int tick) {
      const int amplitude = std::abs(vibratoLimit);
      const int depth = std::abs(vibratoDepth);
      if (amplitude == 0 || depth == 0) {
        if (vibratoArmed) {
          emitBytes(plan.stateEvents, tick, 0xB6, codec::akao::Category::Control, "VibratoOff", {});
          vibratoArmed = false;
        }
        return;
      }
      // Source swing: +-L/4096 semitones => peak-to-peak L*100/2048 cents.
      const double swingCents = static_cast<double>(amplitude) * 100.0 / 2048.0;
      const int newDepthOperand = modelVibratoDepthForSwing(swingCents);
      const bool fast = depth >= 2 * amplitude;
      const int newShape = fast ? kModelSquareShape : kModelTriangleShape;
      const double hz = fast ? static_cast<double>(kModelFastLfoHz)
                             : 15.0 * static_cast<double>(depth) / static_cast<double>(amplitude);
      const int newRateCode =
          lfoRateCodeForHz(hz, fast ? kModelSquareLoopLength : kModelTriangleLoopLength);
      if (!vibratoArmed || newDepthOperand != vibratoDepthOperand) {
        emitBytes(plan.stateEvents, tick, 0xB5, codec::akao::Category::Control, "VibratoDepth",
                  {newDepthOperand});
        vibratoDepthOperand = newDepthOperand;
        if (newDepthOperand == 0) ++vibratoApproximations;
      }
      if (!vibratoArmed || newRateCode != vibratoRateCode || newShape != vibratoShape) {
        // 0xB4 = (delay ticks, rate code, shape). The source resets the phase on 0xD2 and never on
        // note-on; the model restarts the LFO at the last key-on unless delayed, so a 0 delay is used
        // and the phase difference across notes is counted as the named approximation.
        emitBytes(plan.stateEvents, tick, 0xB4, codec::akao::Category::Control, "Vibrato",
                  {0, newRateCode, newShape});
        vibratoRateCode = newRateCode;
        vibratoShape = newShape;
        const ModelVibratoSpan span = modelVibratoSpan(newDepthOperand);
        if (std::abs((span.positiveCents - span.negativeCents) - swingCents) > 1.0) {
          ++vibratoApproximations;
        }
      }
      vibratoArmed = true;
    };

    const auto updateTremolo = [&](int tick, int volumeInForce) {
      const int volume = std::clamp(volumeInForce, 0, 127);
      const int magnitude = std::abs(tremoloDepthValue);
      // The engine's own clips: +0x54 = min(D, 0x7F-volume), the lower side is -D and the mixer
      // clamps the sum at 0 (so the audible lower reach is min(D, volume)).
      const int positive = std::max(0, std::min(magnitude, 0x7F - volume));
      const int negative = std::min(magnitude, volume);
      const int range = positive + negative;
      if (tremoloRate == 0 || range == 0 || volume == 0) {
        if (tremoloArmed) {
          emitBytes(plan.stateEvents, tick, 0xBA, codec::akao::Category::Control, "TremoloOff", {});
          tremoloArmed = false;
        }
        return;
      }
      const bool fast = std::abs(tremoloRate) >= range;
      const int newShape = fast ? kModelSquareShape : kModelTriangleShape;
      const double hz = fast ? static_cast<double>(kModelFastLfoHz)
                             : 30.0 * static_cast<double>(std::abs(tremoloRate)) /
                                   static_cast<double>(range);
      const int newRateCode =
          lfoRateCodeForHz(hz, fast ? kModelSquareLoopLength : kModelTriangleLoopLength);
      const double swing = static_cast<double>(std::max(positive, negative)) /
                           static_cast<double>(volume);
      const int newDepthOperand = modelTremoloDepthForSwing(swing);
      if (positive != negative && (positive == magnitude || negative == magnitude)) {
        ++tremoloAsymmetries;  // one side is clipped by the volume ceiling; the model is symmetric
      }
      if (!tremoloArmed || newDepthOperand != tremoloDepthOperand) {
        emitBytes(plan.stateEvents, tick, 0xB9, codec::akao::Category::Control, "TremoloDepth",
                  {newDepthOperand});
        tremoloDepthOperand = newDepthOperand;
      }
      if (!tremoloArmed || newRateCode != tremoloRateCode || newShape != tremoloShape) {
        // 0xB8 = (delay ticks, rate code, shape), same operand shape as 0xB4.
        emitBytes(plan.stateEvents, tick, 0xB8, codec::akao::Category::Control, "Tremolo",
                  {0, newRateCode, newShape});
        tremoloRateCode = newRateCode;
        tremoloShape = newShape;
      }
      tremoloArmed = true;
    };

    const auto updateAutoPan = [&](int tick) {
      if (autoPanLimits < 0) return;
      const int endpointA = (autoPanLimits & 0x7F) + 1;          // 1..128
      const int endpointB = ((autoPanLimits >> 7) & 0x7F) + 1;   // 1..128
      const int low = std::min(endpointA, endpointB);
      const int high = std::max(endpointA, endpointB);
      const int range = (high - low) << 6;
      const int depth = std::abs(autoPanDepth);
      if (depth == 0 || range == 0) {
        if (panArmed) {
          emitBytes(plan.stateEvents, tick, 0xBE, codec::akao::Category::Control, "PanLfoOff", {});
          panArmed = false;
          ++autoPanFreezes;  // the source freezes the pan where the triangle stopped
        }
        return;
      }
      const bool fast = depth >= range;
      const int newShape = fast ? kModelSquareShape : kModelTriangleShape;
      const double hz = fast ? static_cast<double>(kModelFastLfoHz)
                             : 30.0 * static_cast<double>(depth) / static_cast<double>(range);
      const int newRateCode =
          lfoRateCodeForHz(hz, fast ? kModelSquareLoopLength : kModelTriangleLoopLength);
      // The source triangle's ends attenuate ONE side (linear in the pan value); the model pan LFO
      // scales the two sides in OPPOSITE directions, so the best match is the attenuated-side ratio:
      //   s = (f-1)/(f+1) at the low end, (1-f)/(1+f) at the high end.
      const double quietLow = sourcePanQuietGain(low);
      const double quietHigh = sourcePanQuietGain(high);
      const double swingLow = (quietLow - 1.0) / (quietLow + 1.0);
      const double swingHigh = (1.0 - quietHigh) / (1.0 + quietHigh);
      const double swing = std::max(std::abs(swingLow), std::abs(swingHigh));
      const int newDepthOperand = modelPanLfoDepthForSwing(swing);
      if (std::abs(quietLow - quietHigh) > 0.02) ++panLfoBoosts;
      const int centreSource = std::clamp((low + high + 1) / 2, 1, 0x81);
      const int newCentre = panOperandFor(static_cast<std::uint16_t>(centreSource));
      if (newCentre != panCentre) {
        emitControl(plan.stateEvents, tick, 0xAA, codec::akao::Category::Control, "Pan", newCentre);
        panCentre = newCentre;
      }
      if (!panArmed || newDepthOperand != panDepthOperand) {
        emitBytes(plan.stateEvents, tick, 0xBD, codec::akao::Category::Control, "PanLfoDepth",
                  {newDepthOperand});
        panDepthOperand = newDepthOperand;
      }
      if (!panArmed || newRateCode != panRateCode || newShape != panShape) {
        emitBytes(plan.stateEvents, tick, 0xBC, codec::akao::Category::Control, "PanLfo",
                  {newRateCode, newShape});
        panRateCode = newRateCode;
        panShape = newShape;
      }
      panArmed = true;
    };

    // ---- the measured 0xD6..0xDA pitch slide ----
    int slideStart = 0;   // S, 1/256 semitone units
    int slideSpeed = 0;   // V, 1/256 semitone units
    int slideStartTick = 0;
    int slideDurationTicks = 0;
    int slideTargetCalls = 0;
    bool slideOpen = false;
    const auto closeSlide = [&](int endTick) {
      if (!slideOpen) return;
      slideOpen = false;
      if (slideDurationTicks <= 0) return;
      SlideSegment segment;
      segment.startTick = slideStartTick;
      segment.endTick = std::min(endTick, slideStartTick + slideDurationTicks);
      segment.startSemitone = slideStart;
      segment.speedSemitone = slideSpeed;
      segment.targetCalls = slideTargetCalls;
      segment.durationTicks = slideDurationTicks;
      if (segment.endTick > segment.startTick) plan.slides.push_back(segment);
    };

    for (const ModulationCommand& command : plan.modulation) {
      const int tick = command.tick;
      switch (command.opcode) {
        case 0xD0:
          autoPanDepth = signedArg14(command.argument);
          updateAutoPan(tick);
          ++stats.autoPanCommands;
          break;
        case 0xD1:
          autoPanLimits = command.argument & 0x3FFF;
          updateAutoPan(tick);
          ++stats.autoPanCommands;
          break;
        case 0xD2:
          vibratoDepth = signedArg14(command.argument);
          updateVibrato(tick);
          ++stats.vibratoCommands;
          break;
        case 0xD3:
          vibratoLimit = signedArg14(command.argument);
          updateVibrato(tick);
          ++stats.vibratoCommands;
          break;
        case 0xD4:
          tremoloRate = signedRate8(command.argument);
          updateTremolo(tick, command.volume);
          ++stats.tremoloCommands;
          break;
        case 0xD5:
          tremoloDepthValue = signedArg14(command.argument);
          updateTremolo(tick, command.volume);
          ++stats.tremoloCommands;
          break;
        case 0xD6:
          slideStart = signedArg14(command.argument);
          ++stats.pitchSlideCommands;
          break;
        case 0xD7: {
          const int calls = command.argument & 0x3FFF;
          closeSlide(tick);
          if (calls > 0) {
            slideOpen = true;
            slideTargetCalls = calls;
            slideStartTick = tick;
            const double bpm = static_cast<double>(bpmAtTick(tick));
            slideDurationTicks = std::max(1, static_cast<int>(std::lround(calls * bpm / 75.0)));
          }
          ++stats.pitchSlideCommands;
          break;
        }
        case 0xD8:
          slideSpeed = signedArg14(command.argument);
          ++stats.pitchSlideCommands;
          break;
        case 0xD9:
          slideStart = static_cast<int>(static_cast<std::int16_t>(command.argument));
          ++stats.pitchSlideCommands;
          break;
        case 0xDA:
          slideStart = -static_cast<int>(static_cast<std::int16_t>(command.argument));
          ++stats.pitchSlideCommands;
          break;
        default:
          break;
      }
    }
    if (!plan.modulation.empty()) {
      const int lastTick = plan.modulation.back().tick;
      closeSlide(lastTick + (slideDurationTicks > 0 ? slideDurationTicks : 0));
    }
    // The slide's own target becomes a per-note key offset (the model has no persistent track bend,
    // and its 0xA4 ramp is reset by every note-on): each note that ONSETS inside a traversal carries
    // the offset evaluated at its onset, and the lane assembly emits 0xA4 ramps for the motion while
    // each note sounds. The rounding to a whole semitone is counted.
    for (LaneNote& note : plan.notes) {
      double offset = 0.0;
      for (const SlideSegment& segment : plan.slides) {
        if (note.tick >= segment.startTick && note.tick < segment.endTick) {
          offset = slideOffset(segment, note.tick);
          break;
        }
      }
      if (offset == 0.0) continue;
      const int rounded = static_cast<int>(std::lround(offset));
      const int adjusted = note.key + rounded;
      const int clamped = clampKey(adjusted);
      if (clamped != adjusted) ++slideKeyClamps;
      note.key = clamped;
      note.opcode = noteOpcodeFor(clamped, note.duration);
    }
  }
  if (stats.autoPanCommands + stats.vibratoCommands + stats.tremoloCommands + stats.pitchSlideCommands > 0) {
    stats.note("LFOs/slides carried from the source's frame-clock modulator engine: auto-pan 0xD0/0xD1=" +
               std::to_string(stats.autoPanCommands) + " -> AA centre + 0xBC/0xBD/0xBE pan LFO; vibrato "
               "0xD2/0xD3=" + std::to_string(stats.vibratoCommands) + " -> 0xB4/0xB5/0xB6 (shape 9 triangle "
               "or shape 1 two-step square, rate code on the 243.75 Hz model LFO clock); tremolo 0xD4/0xD5=" +
               std::to_string(stats.tremoloCommands) + " -> 0xB8/0xB9/0xBA; pitch slide 0xD6..0xDA=" +
               std::to_string(stats.pitchSlideCommands) + " -> per-note key offset + 0xA4 ramps");
    std::string law = "measured LFO law: vibrato amplitude +-L/4096 st and Hz = 15*D/L; tremolo "
                      "Hz = 30*|R|/(min(D,V)+min(D,0x7F-V)); auto-pan Hz = 30*|D|/((hi-lo)<<6); every "
                      "modulator runs on the 60 Hz engine clock";
    if (vibratoApproximations > 0) {
      law += "; vibrato approximations (amplitude/rate operand rounding)=" +
             std::to_string(vibratoApproximations) + " command(s)";
    }
    if (tremoloAsymmetries > 0) {
      law += "; tremolo commands whose source swing is clipped at the volume ceiling (the model applies "
             "a symmetric swing)=" + std::to_string(tremoloAsymmetries);
    }
    if (panLfoBoosts > 0) {
      law += "; auto-pan sweeps whose model balance raises the loud side where the source only attenuates "
             "one side=" + std::to_string(panLfoBoosts);
    }
    if (autoPanFreezes > 0) {
      law += "; auto-pan off (0xD0=0) leaves the source pan frozen mid-triangle, the model holds the "
             "sweep's centre=" + std::to_string(autoPanFreezes);
    }
    if (panOverrides > 0) {
      law += "; 0x84 pan writes found INSIDE an active auto-pan sweep=" + std::to_string(panOverrides) +
             " (the source overwrites them every frame; the model keeps them as the pan-LFO's base)";
    }
    stats.note(law);
  }

  // ---- lane assignment: each source track's notes split onto non-overlapping lanes ------------------
  struct Lane {
    int sourceTrack = -1;
    std::vector<LaneNote> notes;
    int lastEnd = -1;
  };
  std::vector<Lane> lanes;
  int maxLanesOnOneTrack = 0;
  for (std::uint8_t i = 0; i < header.trackCount; ++i) {
    if (!hasNotes[i]) continue;
    const std::size_t firstLane = lanes.size();
    for (const LaneNote& note : plans[i].notes) {
      std::size_t chosen = lanes.size();
      for (std::size_t l = firstLane; l < lanes.size(); ++l) {
        if (lanes[l].lastEnd <= note.tick) {
          chosen = l;
          break;
        }
      }
      if (chosen == lanes.size()) {
        Lane lane;
        lane.sourceTrack = i;
        lanes.push_back(std::move(lane));
        chosen = lanes.size() - 1;
      }
      lanes[chosen].notes.push_back(note);
      lanes[chosen].lastEnd = note.tick + std::max(note.duration, 0);
    }
    maxLanesOnOneTrack = std::max(maxLanesOnOneTrack, static_cast<int>(lanes.size() - firstLane));
  }
  // THE TARGET'S TRACK CEILING. The measured corpora need at most 25 lanes for one song (FF6) / 22
  // (CT), so the model's 32 is never reached; if a caller asks for a lower ceiling, lanes are kept in
  // the deterministic order (source track ascending, then lane) and the unkept lanes' notes are
  // COUNTED and reported rather than silently lost.
  const int laneCount = static_cast<int>(lanes.size());
  if (laneCount > maxTracks) {
    int droppedLaneNotes = 0;
    for (std::size_t l = static_cast<std::size_t>(maxTracks); l < lanes.size(); ++l) {
      droppedLaneNotes += static_cast<int>(lanes[l].notes.size());
    }
    lanes.resize(static_cast<std::size_t>(maxTracks));
    stats.droppedEvents += droppedLaneNotes;
    stats.note("OPEN: " + std::to_string(laneCount) + " overlap lane(s) exceeded the target ceiling of " +
               std::to_string(maxTracks) + "; kept the first " + std::to_string(maxTracks) +
               " in source-track/lane order and dropped " + std::to_string(laneCount - maxTracks) +
               " lane(s) carrying " + std::to_string(droppedLaneNotes) + " note(s) (reported, not silent)");
  }
  stats.keptTracks = static_cast<int>(lanes.size());

  // ---- assemble one model track per lane: state replicated, bakes before its own notes, loop marks --
  int loopStarts = 0;
  int nestedLoopViolations = 0;
  int postLoopEvents = 0;
  bool tempoPlaced = false;
  for (const Lane& lane : lanes) {
    const SourcePlan& plan = plans[static_cast<std::size_t>(lane.sourceTrack)];
    std::vector<codec::akao::Event> events = plan.stateEvents;  // A3/AA/EA replicated onto every lane
    for (const codec::akao::Event& state : plan.stateEvents) {
      if (state.opcode == 0xA3) ++volumeEvents;
      if (state.opcode == 0xAA) ++panEvents;
      if (state.opcode == 0xEA) ++reverbDepthEvents;
    }
    int program = -1;
    int expression = 127;
    bool reverbSend = false;
    int lastRecordPan = 0x40;  // the previous note on this lane (for the pan restore)
    int lastPanOperand = 64;
    for (const LaneNote& note : lane.notes) {
      // PER-NOTE INSTRUMENT PAN. SNTp record +3 is the instrument's pan and the note-on law applies it
      // on top of the track's own 0x84 pan. The model's 0xAA is TRACK state, so the old import could not
      // express it (it named the residual); the measured law lets it: the record's pan attenuates one
      // side linearly (record 0x32=50 -> right gain 627/788 = 0.796; record 0x5E=94 -> left 388/732 =
      // 0.530, FF6 Techno de Chocobo's maracas, traced through the oracle), which is the same shape as
      // the model pan law. Combine the two one-sided laws into one AA operand plus an expression scale,
      // and write them at the note's own tick. A centre record (0x40, i.e. every record in most songs)
      // changes nothing; a lane that returns to a centre record restores the track pan.
      int noteExpression = note.expression;
      int notePan = note.trackPan;
      bool needPanEmit = false;
      if (note.recordPan != 0x40 || lastRecordPan != 0x40) {
        needPanEmit = true;
        const auto modelGains = [](int pan) {
          const int p = std::clamp(pan, 0, 127);
          return std::pair<double, double>{p <= 64 ? 1.0 : static_cast<double>(127 - p) / 63.0,
                                           p >= 64 ? 1.0 : static_cast<double>(p) / 64.0};
        };
        const auto [trackLeft, trackRight] = modelGains(note.trackPan);
        double recordLeft = 1.0;
        double recordRight = 1.0;
        if (note.recordPan < 0x40) {
          recordRight = static_cast<double>(note.recordPan + 1) / 64.0;
        } else if (note.recordPan > 0x40) {
          recordLeft = static_cast<double>(128 - note.recordPan) / 64.0;
        }
        const double left = trackLeft * recordLeft;
        const double right = trackRight * recordRight;
        const double scale = std::max(left, right);
        if (left >= right && right > 1.0e-6) {
          notePan = static_cast<int>(std::lround(64.0 * right / left));
        } else if (right > left && left > 1.0e-6) {
          notePan = 127 - static_cast<int>(std::lround(63.0 * left / right));
        }
        if (scale < 1.0) {
          noteExpression = std::clamp(static_cast<int>(std::lround(note.expression * scale)), 0, 127);
        }
        lastRecordPan = note.recordPan;
      }
      if (needPanEmit) {
        emitControl(events, note.tick, 0xAA, codec::akao::Category::Control, "Pan", notePan);
        lastPanOperand = notePan;
        ++panEvents;
      }
      if (note.program != program) {
        emitControl(events, note.tick, 0xA1, codec::akao::Category::Control, "ProgramChange", note.program);
        program = note.program;
        ++programSwitches;
      }
      if (noteExpression != expression) {
        emitControl(events, note.tick, 0xA8, codec::akao::Category::Control, "Expression", noteExpression);
        expression = noteExpression;
        ++expressionEvents;
      }
      if (note.reverbSend != reverbSend) {
        emitControl(events, note.tick, note.reverbSend ? 0xC2 : 0xC3, codec::akao::Category::Control,
                    note.reverbSend ? "ReverbOn" : "ReverbOff", -1);
        reverbSend = note.reverbSend;
        ++reverbEvents;
      }
      codec::akao::Event event;
      event.tick = note.tick;
      event.opcode = note.opcode;
      event.category = codec::akao::Category::Note;
      event.mnemonic = "Note";
      event.key = note.key;
      event.duration = note.duration;
      // The note byte's own written span is the GATE, not the source word's delta: the gate is what
      // sounds (docs/104 §4.2.2), and the byte streams fill the remaining gap to the next event with
      // rests (both the FF7 encoder and the V3 writer do). A 0-tick gate still advances one tick so
      // the byte stream's clock can reach the following event.
      event.deltaTime = std::max(note.duration, 1);
      event.operandBytes = 0;
      events.push_back(event);
    }
    // 0xA4 pitch-slide ramps. The model's slide is a track ramp that a NOTE-ON resets, while the
    // source adds its quadratic offset to every sounding voice; so each lane note re-anchors the
    // ramp at its own onset (the note key above already carries the measured onset offset) and the
    // motion while the note sounds becomes a piecewise-linear 0xA4 chain whose deltas are the model's
    // integer semitones. The residual (sub-semitone onset rounding + integer ramp steps) is counted
    // in `slideQuantisations` and named in the diagnostics.
    if (!plan.slides.empty()) {
      for (const LaneNote& note : lane.notes) {
        const int noteEnd = note.tick + std::max(note.duration, 1);
        for (const SlideSegment& segment : plan.slides) {
          const int from = std::max(note.tick, segment.startTick);
          const int to = std::min(noteEnd, segment.endTick);
          if (from >= to) continue;
          const int base = static_cast<int>(std::lround(slideOffset(segment, from)));
          const int span = to - from;
          // No 0xA4 length operand may exceed 256 ticks; at most ~24 steps per note keeps a long
          // slide a compact chain.
          const int steps = std::clamp(std::max((span + 255) / 256, (span + 31) / 32), 1, 24);
          int rampTick = from;
          int modelSlide = 0;
          for (int s = 1; s <= steps; ++s) {
            const int t = std::min(to, from + span * s / steps);
            const int target = static_cast<int>(std::lround(slideOffset(segment, t))) - base;
            const int delta = target - modelSlide;
            if (delta == 0) continue;
            const int clamped = std::clamp(delta, -127, 127);
            int length = t - rampTick;
            if (length > 256) {
              length = 256;
              ++slideQuantisations;
            }
            emitBytes(events, rampTick, 0xA4, codec::akao::Category::Control, "PitchSlide",
                      {length, clamped & 0xFF});
            modelSlide += clamped;
            rampTick = t;
            if (clamped != delta) ++slideQuantisations;
          }
        }
      }
    }
    // ---- mid-note 0x88 / 0xC0 pitch automation: bends and LFOs the note-key bake cannot carry ---
    //
    // THE MEASUREMENT. The 0x88 handler recomputes the track's coarse/fine pitch and the per-frame
    // engine rewrites every voice owned by the track from `note pitch + track coarse/fine`, so a
    // 0x88 written while a note is SOUNDING retunes that voice. The PSF-SPU oracle proves it in the
    // PITCH trajectory: CT 114 "Huh!" keys its voices at tick 12 and six 0x88 writes at ticks 18..48
    // move them 2,3,6,9,12,15 semitones (the user's "slurs aren't playing - are they slurs or pitch
    // bends?" - they are pitch bends); FF6 118 "Gau" writes a +/-16-cent triangle while the note
    // holds (its vibrato); FF6 205 "Slam Shuffle" track 3 glides +/-3 semitones mid-note. The old
    // import folded every one of these into the key of the NEXT note, so a held note never moved -
    // the reported defect on four of the eight songs in this round.
    //
    // THE CONVERSION. Per lane note, the writes strictly after its own event and inside its gate
    // form a relative pitch curve against the value that keyed the note. A repeating run (>=3
    // direction reversals, >=2 cents of swing) becomes the model's vibrato: B5 depth solved through
    // the Player's own asymmetric law, B4 triangle rate from the measured period (the source writes
    // once per driver tick, so the period converts through the tempo map), B6 when the run stops.
    // Everything else becomes 0xA4: a dense stream (writes <=3 ticks apart) is a sampled ramp,
    // carried as one linear A4 per whole-semitone crossing; a sparse stream is a run of instant
    // retunes, carried as A4 length 1 at each step. The model's A4 resets at note-on and its
    // semitone grid is the residual: movement below half a semitone inside one note is counted in
    // `pitchAutomationQuantisations`, never silently dropped. 0xC0 goes through the same curve
    // because its handler writes the same per-voice pitch state.
    if (!plan.pitchAutomation.empty()) {
      for (const LaneNote& note : lane.notes) {
        const int noteEnd = note.tick + std::max(note.duration, 1);
        if (noteEnd <= note.tick + 1) continue;  // no tick inside the gate to place an A4 on
        std::vector<std::pair<int, double>> points;
        for (const PitchAutomation& automation : plan.pitchAutomation) {
          if (automation.seq <= note.seq) continue;
          if (automation.tick < note.tick) continue;
          if (automation.tick >= noteEnd) break;
          const double relative = automation.semitones - note.onsetTuning;
          if (!points.empty() && points.back().first == automation.tick) {
            points.back().second = relative;  // two writes on one tick: the later one wins
          } else {
            points.emplace_back(automation.tick, relative);
          }
        }
        if (points.empty()) continue;
        double low = points.front().second;
        double high = points.front().second;
        for (const auto& point : points) {
          low = std::min(low, point.second);
          high = std::max(high, point.second);
        }
        const double swingSemitones = high - low;
        const int firstTick = points.front().first;
        const int lastTick = points.back().first;
        const int spanTicks = std::max(lastTick - firstTick, 1);
        int reversals = 0;
        int lastDirection = 0;
        for (std::size_t p = 1; p < points.size(); ++p) {
          const double delta = points[p].second - points[p - 1].second;
          const int direction = (delta > 1.0e-9) - (delta < -1.0e-9);
          if (direction != 0) {
            if (lastDirection != 0 && direction != lastDirection) ++reversals;
            lastDirection = direction;
          }
        }
        // A periodic run is the vibrato case only when it actually repeats (>=1.5 cycles).
        if (points.size() >= 6 && reversals >= 3 && swingSemitones >= 0.02) {
          const double cycles = std::max(1.0, static_cast<double>(reversals) / 2.0);
          const double periodTicks = std::max(1.0, static_cast<double>(spanTicks) / cycles);
          const double ticksPerSecond = static_cast<double>(bpmAtTick(firstTick)) * 48.0 / 60.0;
          const double hz = ticksPerSecond / periodTicks;
          const int depth = modelVibratoDepthForSwing(swingSemitones * 100.0);
          const int rateCode = lfoRateCodeForHz(hz, kModelTriangleLoopLength);
          if (depth > 0 && rateCode > 0 && hz > 0.0) {
            const ModelVibratoSpan span = modelVibratoSpan(depth);
            if (std::abs((span.positiveCents - span.negativeCents) - swingSemitones * 100.0) > 2.0) {
              ++vibratoApproximations;
            }
            const int delay = std::clamp(firstTick - note.tick, 0, 255);
            emitBytes(events, note.tick, 0xB5, codec::akao::Category::Control, "VibratoDepth", {depth});
            emitBytes(events, note.tick, 0xB4, codec::akao::Category::Control, "Vibrato",
                      {delay, rateCode, kModelTriangleShape});
            emitBytes(events, std::min(noteEnd, lastTick + 1), 0xB6, codec::akao::Category::Control,
                      "VibratoOff", {});
            ++pitchVibratoCommands;
            continue;
          }
        }
        // A dense stream is a sampled ramp; a sparse one is a run of instant retunes.
        int densePairs = 0;
        for (std::size_t p = 1; p < points.size(); ++p) {
          if (points[p].first - points[p - 1].first <= 3) ++densePairs;
        }
        const bool sampled = points.size() >= 3 && densePairs * 2 >= static_cast<int>(points.size() - 1);
        if (sampled) {
          // One A4 per whole-semitone crossing, starting at the previous crossing, so the model's
          // linear ramp connects the crossings instead of stair-stepping a semitone at a time.
          int emitted = 0;
          int lastEmitTick = note.tick + 1;
          double previousValue = 0.0;
          int previousTick = note.tick;
          for (const auto& point : points) {
            const double value = point.second;
            if (value != previousValue && point.first > previousTick) {
              const double step = (value - previousValue) / static_cast<double>(point.first - previousTick);
              const int from = static_cast<int>(std::floor(std::min(previousValue, value))) + 1;
              const int to = static_cast<int>(std::ceil(std::max(previousValue, value))) - 1;
              for (int crossing = from; crossing <= to; ++crossing) {
                const double tick = static_cast<double>(previousTick) +
                                    (static_cast<double>(crossing) - previousValue) / step;
                const int at = std::clamp(static_cast<int>(std::lround(tick)), note.tick + 1, noteEnd - 1);
                const int delta = crossing - emitted;
                if (delta == 0) continue;
                int length = std::clamp(at - lastEmitTick, 1, 256);
                if (at - lastEmitTick > 256) ++pitchAutomationQuantisations;
                int applied = delta;
                if (applied < -127 || applied > 127) {
                  applied = std::clamp(applied, -127, 127);
                  ++pitchAutomationQuantisations;
                }
                emitBytes(events, lastEmitTick, 0xA4, codec::akao::Category::Control, "PitchSlide",
                          {length, applied & 0xFF});
                ++pitchBendCommands;
                emitted = crossing;
                lastEmitTick = at;
              }
            }
            previousValue = value;
            previousTick = point.first;
          }
          if (std::abs(points.back().second - emitted) > 0.5) ++pitchAutomationQuantisations;
        } else {
          int emitted = 0;
          int lastEmitTick = note.tick;
          for (const auto& point : points) {
            const int wanted = static_cast<int>(std::lround(point.second));
            if (wanted == emitted) continue;
            const int at = std::max(point.first, lastEmitTick + 1);
            if (at >= noteEnd) break;
            int delta = wanted - emitted;
            if (delta < -127 || delta > 127) {
              delta = std::clamp(delta, -127, 127);
              ++pitchAutomationQuantisations;
            }
            // LENGTH 1 = instantaneous. The first A4 operand is the glide length in ticks (0 means
            // 256); the source's 0x88 step is an instant retune, so a 1-tick A4 is the closest the
            // model can get (the Player turns it into a single PITCH write one modulation frame on).
            // This was set to 2 for an FF9-export probe (docs/110's "0x00 means 256" makes 1 legal
            // but the V3 driver's small-length ramp resolves in 240 Hz frames); the app's own Player
            // is the listening surface, and there the bend must land at the written tick, not glide.
            emitBytes(events, at, 0xA4, codec::akao::Category::Control, "PitchSlide",
                      {1, delta & 0xFF});
            ++pitchBendCommands;
            emitted += delta;
            lastEmitTick = at;
          }
          if (std::abs(points.back().second - emitted) > 0.5) ++pitchAutomationQuantisations;
        }
      }
    }
    if (!tempoPlaced) {
      events.insert(events.end(), tempoLane.begin(), tempoLane.end());
      tempoPlaced = true;
    }
    std::stable_sort(events.begin(), events.end(),
                     [](const codec::akao::Event& a, const codec::akao::Event& b) { return a.tick < b.tick; });
    // Loop marks: C8 at the body's first tick, then 0xCA (infinite) or 0xC9 <count> at the jump.
    // REPLICATED ONTO EVERY LANE of the source track: each lane is a part in its own right, so it
    // needs its own loop or it would stop where the source repeats.
    //
    // SAME-TICK ORDER IS THE WHOLE BUG THIS REPLACES. A section can end and the next can begin on the
    // same tick, so a tick alone cannot order the marks: at Slam Shuffle's tick 582 the jump that
    // closes the intro loop (`85 00`) executes BEFORE the `91`/`92` definitions that follow it in the
    // stream. Inserting the start with lower_bound and the close with upper_bound put the close LAST at
    // that tick, so the Player's LIFO stack closed the WRONG loop: the counted 390..582 intro was left
    // open and the following loops nested under it, producing the user's "the sequence goes way out of
    // sync as the sequence is getting jumbled". The order at one tick is therefore: each closer at that
    // tick (in stream order) first, then each start (in stream order), then the ordinary events. The
    // stream indexes recorded by resolveLoops are what make that deterministic.
    std::vector<const LoopPair*> closedPairs;
    for (const LoopPair& pair : plan.loops) {
      if (pair.endTick >= 0 && pair.endTick >= pair.startTick) closedPairs.push_back(&pair);
    }
    std::stable_sort(closedPairs.begin(), closedPairs.end(),
                     [](const LoopPair* a, const LoopPair* b) { return a->endSeq > b->endSeq; });
    for (const LoopPair* pair : closedPairs) {
      codec::akao::Event close;
      close.tick = pair->endTick;
      close.category = codec::akao::Category::Loop;
      close.operandBytes = pair->infinite ? 0 : 1;
      if (pair->infinite) {
        close.opcode = 0xCA;
        close.mnemonic = "LoopAgain";
      } else {
        close.opcode = 0xC9;
        close.mnemonic = "LoopUntil";
        close.operand = std::clamp(pair->count, 1, 255);
        close.raw[0] = static_cast<std::uint8_t>(close.operand);
      }
      auto at = std::lower_bound(events.begin(), events.end(), close.tick,
                                 [](const codec::akao::Event& event, int tick) {
                                   return event.tick < tick;
                                 });
      events.insert(at, close);
    }
    std::stable_sort(closedPairs.begin(), closedPairs.end(),
                     [](const LoopPair* a, const LoopPair* b) { return a->startSeq < b->startSeq; });
    for (const LoopPair* pair : closedPairs) {
      codec::akao::Event start;
      start.tick = pair->startTick;
      start.opcode = 0xC8;
      start.category = codec::akao::Category::Loop;
      start.mnemonic = "LoopStart";
      start.operandBytes = 0;
      auto at = std::lower_bound(events.begin(), events.end(), start.tick,
                                 [](const codec::akao::Event& event, int tick) {
                                   return event.tick < tick;
                                 });
      // After the closers (and the earlier starts) at this tick, before the body's first event.
      while (at != events.end() && at->tick == start.tick &&
             (at->opcode == 0xC8 || at->opcode == 0xC9 || at->opcode == 0xCA)) {
        ++at;
      }
      events.insert(at, start);
      ++loopStarts;
    }
    // Nested-loop budget: the target's own stack is 4 deep (codec::akao::kLoopStackDepth).
    {
      int depth = 0;
      int maxDepth = 0;
      for (const codec::akao::Event& event : events) {
        if (event.opcode == 0xC8) {
          ++depth;
          maxDepth = std::max(maxDepth, depth);
        } else if (event.opcode == 0xC9 || event.opcode == 0xCA) {
          depth = std::max(depth - 1, 0);
        }
      }
      if (maxDepth > codec::akao::kLoopStackDepth) nestedLoopViolations += maxDepth - codec::akao::kLoopStackDepth;
    }
    // Events after the first infinite loop's closer are unreachable on the source driver (the jump
    // never falls through); they stay in the linear model but the player's loop wrap never plays them.
    int infiniteCloseIndex = -1;
    for (std::size_t e = 0; e < events.size(); ++e) {
      if (events[e].opcode == 0xCA) {
        infiniteCloseIndex = static_cast<int>(e);
        break;
      }
    }
    if (infiniteCloseIndex >= 0) {
      for (std::size_t e = static_cast<std::size_t>(infiniteCloseIndex) + 1; e < events.size(); ++e) {
        ++postLoopEvents;
      }
    }
    codec::akao::Event end;
    const int lastTick = events.empty() ? 0 : events.back().tick;
    end.tick = lastTick + 1;
    end.opcode = 0xA0;
    end.category = codec::akao::Category::End;
    end.mnemonic = "End";
    end.operandBytes = 0;
    events.push_back(end);
    for (std::size_t e = 0; e < events.size(); ++e) events[e].offset = static_cast<std::uint32_t>(e);
    codec::akao::Track modelTrack;
    modelTrack.offset = 0;
    modelTrack.events = std::move(events);
    modelTrack.endTick = end.tick;
    modelTrack.reachedEnd = true;
    modelTrack.voiceKind = codec::akao::VoiceKind::Melodic;
    modelTrack.loops = !plan.loops.empty();
    // `loopPoint`/`loopEnd` are event indexes in an image-less model; the body's first event is the
    // one after the C8 (the Player resolves loops with `offset >= loopPoint`). THE PLAYBACK LOOP IS
    // THE OUTERMOST INFINITE ONE: a source track often opens with a counted intro loop (Slam Shuffle's
    // 390..582 plays 3 times) whose C8 is the first in the stream, so taking "first C8 .. last
    // closer" as the old code did would loop the intro instead of the song. Scan the corrected nested
    // marks with a stack and keep the CA whose C8 starts earliest (outermost).
    if (!plan.loops.empty()) {
      std::vector<std::size_t> stack;
      bool found = false;
      int bestStartTick = 0;
      std::size_t bestStart = 0;
      std::size_t bestEnd = 0;
      for (std::size_t e = 0; e < modelTrack.events.size(); ++e) {
        const std::uint8_t op = modelTrack.events[e].opcode;
        if (op == 0xC8) {
          stack.push_back(e);
        } else if ((op == 0xC9 || op == 0xCA) && !stack.empty()) {
          const std::size_t start = stack.back();
          stack.pop_back();
          if (op == 0xCA) {
            const int startTick = modelTrack.events[start].tick;
            if (!found || startTick < bestStartTick) {
              found = true;
              bestStartTick = startTick;
              bestStart = start;
              bestEnd = e;
            }
          }
        }
      }
      if (found) {
        modelTrack.loopPoint = bestStart + 1 < modelTrack.events.size()
                                   ? modelTrack.events[bestStart + 1].offset
                                   : modelTrack.events[bestStart].offset;
        modelTrack.loopEnd = modelTrack.events[bestEnd].offset;
      }
    }
    for (const codec::akao::Event& event : modelTrack.events) {
      if (event.category == codec::akao::Category::Note) ++out.sequence.noteCount;
    }
    out.sequence.tracks.push_back(std::move(modelTrack));
  }
  stats.note("lane split: " + std::to_string(noteTracks) + " source track(s) with notes -> " +
             std::to_string(out.sequence.tracks.size()) + " model track(s); " +
             std::to_string(static_cast<int>(out.sequence.tracks.size()) - noteTracks) +
             " extra lane(s) carry the overlapping notes the monophonic target would otherwise drop; max "
             "lanes on one source track = " + std::to_string(maxLanesOnOneTrack) +
             ", source-level overlap pairs = " + std::to_string(overlaps) +
             ", no model track keeps overlapping notes");

  // ---- the noise-generator track (0x8C explicit-voice trigger) ---------------------------------------
  //
  // The source keys the chip's shared noise generator on voice 0 from a note-less setup track: no
  // SSA, no pitch note, VOLL/VOLR 128, ADSR1 0xBE0F/ADSR2 0 (measured on the oracle). The model needs
  // a voice to enable noise on, so the trigger becomes a dedicated model track: A3/A8 set the
  // measured low volume (128/32767 ~= (1/127)*(63/127)), 0xAC writes the chip-wide noise clock from
  // the 0xA0 operand, C4 sets the voice's NON bit, and one long note holds the slow attack for the
  // song. It is one note and one track, counted separately from the source census.
  if (noiseTriggerTick >= 0 && noiseArtIndex >= 0) {
    int endTick = 0;
    for (const codec::akao::Track& track : out.sequence.tracks) endTick = std::max(endTick, track.endTick);
    if (static_cast<int>(out.sequence.tracks.size()) < maxTracks) {
      std::vector<codec::akao::Event> events;
      emitControl(events, 0, 0xA3, codec::akao::Category::Control, "Volume", 1);
      emitControl(events, 0, 0xA8, codec::akao::Category::Control, "Expression", 63);
      emitControl(events, noiseTriggerTick, 0xA1, codec::akao::Category::Control, "ProgramChange",
                  noiseArtIndex);
      emitControl(events, noiseTriggerTick, 0xAC, codec::akao::Category::Control, "NoiseClock",
                  noiseClockOperand);
      codec::akao::Event noiseOn;
      noiseOn.tick = noiseTriggerTick;
      noiseOn.opcode = 0xC4;
      noiseOn.category = codec::akao::Category::Control;
      noiseOn.mnemonic = "NoiseOn";
      noiseOn.operandBytes = 0;
      events.push_back(noiseOn);
      const int duration = std::max(endTick - noiseTriggerTick + 96, 96);
      codec::akao::Event note;
      note.tick = noiseTriggerTick;
      note.opcode = noteOpcodeFor(60, duration);
      note.category = codec::akao::Category::Note;
      note.mnemonic = "Note (noise generator)";
      note.key = 60;
      note.duration = duration;
      note.deltaTime = duration;
      note.operandBytes = 0;
      events.push_back(note);
      std::stable_sort(events.begin(), events.end(),
                       [](const codec::akao::Event& a, const codec::akao::Event& b) {
                         return a.tick < b.tick;
                       });
      codec::akao::Event end;
      end.tick = events.empty() ? 1 : events.back().tick + 1;
      end.opcode = 0xA0;
      end.category = codec::akao::Category::End;
      end.mnemonic = "End";
      end.operandBytes = 0;
      events.push_back(end);
      for (std::size_t e = 0; e < events.size(); ++e) events[e].offset = static_cast<std::uint32_t>(e);
      codec::akao::Track noiseTrack;
      noiseTrack.offset = 0;
      noiseTrack.events = std::move(events);
      noiseTrack.endTick = end.tick;
      noiseTrack.reachedEnd = true;
      noiseTrack.voiceKind = codec::akao::VoiceKind::Melodic;
      noiseTrack.loops = false;
      out.sequence.tracks.push_back(std::move(noiseTrack));
      ++out.sequence.noteCount;
      stats.noiseNotes = 1;
      stats.keptTracks += 1;
    } else {
      ++droppedEvents;
      stats.note("the noise-generator track could not be added: the target's " +
                 std::to_string(maxTracks) + "-track ceiling is already full");
    }
  }

  // ---- the sequence header -------------------------------------------------------------------------
  codec::akao::Sequence& sequence = out.sequence;
  sequence.offset = pack.seqVma - image.baseVma();
  sequence.vma = pack.seqVma;
  // The SNTp header has no sequence id. The model needs one that the FF7 player does not special-case:
  // id 0 means "no sequence" and id 82 triggers the One-Winged Angel choir override.
  sequence.id = 1;
  sequence.size = 0;
  sequence.length = 0;
  sequence.ppqn = codec::akao::kPpqn;  // the source is 48 ppqn in all 160 measured documents
  sequence.driver = codec::akao::SourceDriver::Akao;
  // THE REVERB PRESET: the AKAO default template set, from 0xA3 where the song sets one.
  //
  // 0xA3's argument selects from the SNTp driver's own 36-entry table (docs/102 §6), which is NOT the
  // AKAO template set; `reverbTypeForSntpType` carries a value that names an AKAO template (1..6),
  // keeps 0 = off, and otherwise uses the AKAO default. A song with no 0xA3 never configured reverb, so
  // it takes the AKAO default as well: the imported model must not be dry while the FF9 export is wet
  // (the FF9 writer turns a model 0 into 4 anyway). The raw 0xA3 value is reported in the diagnostics.
  sequence.reverbType = reverbTypeArg >= 0 ? reverbTypeForSntpType(reverbTypeArg)
                                           : kPsxAkaoDefaultReverbType;
  sequence.trackBits = sequence.tracks.empty()
                           ? 0u
                           : (sequence.tracks.size() >= 32
                                  ? 0xFFFFFFFFu
                                  : ((std::uint32_t{1} << sequence.tracks.size()) - 1u));

  // ---- the instrument exposure: one row per SNTp record --------------------------------------------
  out.programRow.assign(out.bank.articulations.size(), -1);
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (std::size_t recordIndex = 0; recordIndex < bank.records.size(); ++recordIndex) {
    const int row = 100 + static_cast<int>(recordIndex);
    out.programRow[recordIndex] = row;
    out.programArtIds[recordIndex] = static_cast<int>(recordIndex);  // the source articulation id
    out.instrumentRows.push_back(PsxInstrumentRow{row, static_cast<int>(recordIndex),
                                                  arts[recordIndex].label});
    codec::akao::SourceInstrument instrument;
    instrument.row = row;
    instrument.program = static_cast<int>(recordIndex);
    instrument.label = arts[recordIndex].label;
    instrument.directArt = static_cast<int>(recordIndex);
    out.sourceInstruments.instruments.push_back(std::move(instrument));
  }
  out.sourceInstruments.hasInstrumentSet = true;
  out.sourceInstruments.hasDrumKit = false;

  // ---- the report ----------------------------------------------------------------------------------
  stats.notes = notes;
  stats.ties = 0;  // the SNTp engine has no tie/slur mechanism: a note is a gate (docs/102 §7.1)
  stats.rests = rests;
  stats.programSwitches = programSwitches;
  stats.tempoEvents = static_cast<int>(tempoLane.size());
  stats.loops = loopStarts;
  stats.volumeEvents = volumeEvents;
  stats.panEvents = panEvents;
  stats.expressionEvents = expressionEvents;
  stats.reverbEvents = reverbEvents;
  stats.pitchBendCommands = pitchBendCommands;
  stats.pitchVibratoCommands = pitchVibratoCommands;
  stats.pitchAutomationQuantisations = pitchAutomationQuantisations;
  // The noise clock is chip-wide, so one carried operand represents the layer even when the 0xA0 sat
  // on a note-less setup track (Slam Shuffle's case); the synthetic track always writes it.
  stats.noiseClockCommands = noiseTriggerSites > 0 ? std::max(noiseClockCommands, 1) : 0;
  stats.noiseTriggerCommands = (noiseTriggerSites > 0 && stats.noiseNotes > 0) ? 1 : 0;
  stats.droppedEvents = droppedEvents;
  stats.unknownCommands = unknownWords;
  stats.emittedEvents = 0;
  for (const codec::akao::Track& track : sequence.tracks) {
    stats.emittedEvents += static_cast<int>(track.events.size());
  }
  {
    int endTick = 0;
    for (const codec::akao::Track& track : sequence.tracks) endTick = std::max(endTick, track.endTick);
    // seconds at the converted tempo map (the FF7 0xE8 law)
    std::vector<std::pair<int, std::uint16_t>> tempo;
    for (const codec::akao::Event& event : tempoLane) {
      if (event.opcode != 0xE8 || event.operandBytes < 2) continue;
      tempo.emplace_back(event.tick,
                         static_cast<std::uint16_t>(event.raw[0] | (static_cast<std::uint16_t>(event.raw[1]) << 8)));
    }
    std::stable_sort(tempo.begin(), tempo.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    double seconds = 0.0;
    int previousTick = 0;
    std::uint16_t period = tempo.empty() ? tempoWordForBpm(120) : tempo.front().second;
    for (const auto& point : tempo) {
      if (point.first <= 0) {
        period = point.second;
        continue;
      }
      if (point.first > endTick) break;
      if (period != 0) {
        const double bpm = static_cast<double>(period) / codec::akao::kFf7TempoDivisor;
        seconds += static_cast<double>(point.first - previousTick) * 60.0 / (bpm * 48.0);
      }
      previousTick = point.first;
      period = point.second;
    }
    if (period != 0) {
      const double bpm = static_cast<double>(period) / codec::akao::kFf7TempoDivisor;
      seconds += static_cast<double>(endTick - previousTick) * 60.0 / (bpm * 48.0);
    }
    stats.sequenceSeconds = seconds;
  }
  if (stats.droppedTracks > 0) {
    stats.note("skipped " + std::to_string(stats.droppedTracks) +
               " source track(s) with no notes (the conductor/stop track 0 and setup-only lanes; their "
               "events are counted, not audible)");
  }
  const auto countOpcode = [&out](std::uint8_t opcode) {
    int count = 0;
    for (const codec::akao::Track& track : out.sequence.tracks) {
      for (const codec::akao::Event& event : track.events) {
        if (event.opcode == opcode) ++count;
      }
    }
    return count;
  };
  stats.note("source census: tracks=" + std::to_string(header.trackCount) + " events=" +
             std::to_string(stats.sourceEvents) + " notes=" + std::to_string(notes) +
             " commands=" + std::to_string(stats.sourceEvents - notes) + " tempo_0xA5=" +
             std::to_string(sourceTempos) + " instruments=" + std::to_string(bank.count) + " table=" +
             std::to_string(bank.tableLength) + " ppqn=" + std::to_string(header.ppqn) + " version=" +
             hexByte(header.version));
  stats.note("legato (audible-onset convention, source ticks): overlaps=" + std::to_string(overlaps) +
             " butt_joints=" + std::to_string(buttJoints) + " rest_gaps=" + std::to_string(restGaps) +
             " (ties are a gate property here: the engine has no note-off/tie event)");
  stats.note("loops: " + std::to_string(loopStarts) + " loop body/bodies emitted as C8 across the lanes; " +
             std::to_string(countOpcode(0xCA)) + " close as CA (infinite), " +
             std::to_string(countOpcode(0xC9)) + " as C9 (counted); " + std::to_string(orphanLoopJumps) +
             " jump(s) with no slot definition, " + std::to_string(repeatedSlotJumps) +
             " slot(s) redefined while open, " + std::to_string(unmatchedLoopDefinitions) +
             " definition(s) never jumped to, " + std::to_string(loopBodyMarkers) + " 0xFF body marker(s)");
  stats.note("baked controls: A1=" + std::to_string(programSwitches) + " A8=" +
             std::to_string(expressionEvents) + " A3=" + std::to_string(volumeEvents) + " AA=" +
             std::to_string(panEvents) + " C2/C3=" + std::to_string(reverbEvents) + " EA=" +
             std::to_string(reverbDepthEvents) + " E8=" + std::to_string(stats.tempoEvents));
  stats.note("pitch: 0x88 transpose events=" + std::to_string(transposeEvents) +
             " (per-note state baked into the note key; the writes that land while a note sounds are carried "
             "separately as A4 steps / B4-B5-B6 vibrato below), 0xC0 "
             "pitch offsets=" + std::to_string(pitchOffsetEvents) + ", notes with sub-semitone tuning residue=" +
             std::to_string(fractionalFineResidue) + ", keys clamped into 0..127=" + std::to_string(clampedKeys) +
             ", notes with an out-of-range record index=" + std::to_string(unmatchedRecordIndexes) +
             " (the model has no per-note tuning lane; docs/102 §3.2 bit split INFERRED, measured reading used)");
  if (pitchBendCommands + pitchVibratoCommands + pitchAutomationQuantisations > 0) {
    stats.note("mid-note 0x88/0xC0 pitch automation: " + std::to_string(pitchBendCommands) +
               " A4 bend step(s) and " + std::to_string(pitchVibratoCommands) + " note(s) carried as B4/B5/B6 "
               "vibrato; " + std::to_string(pitchAutomationQuantisations) +
               " sub-semitone step(s) below the model's A4 grid were quantised (counted, not dropped)");
  }
  stats.note("bank: " + std::to_string(bank.count) + " record(s) -> " + std::to_string(stats.programs) +
             " articulation(s); " + std::to_string(sampleLoops) + " looping sample body/bodies, " +
             std::to_string(sampleOneShots) + " one-shot(s), " + std::to_string(stats.sampleBytes) +
             " ADPCM byte(s); unity key/fine tune from the record's +4 word, ADSR1/ADSR2 verbatim");
  {
    int offCentreRecords = 0;
    for (const SntpRecord& record : bank.records) {
      if (record.pan != 0x40) ++offCentreRecords;
    }
    stats.note("gain bake: A8 folds the measured note-on law (velocity x (record+2 +1)/128 x bank+0xB/128, "
               "docs/102 §5; docs/104 §4.4), bank +0xB=" + std::to_string(bank.globalVolume) +
               "; record PAN: " + std::to_string(offCentreRecords) + " of " + std::to_string(bank.count) +
               " record(s) are off-centre and are carried as a per-note 0xAA (the measured one-sided law: "
               "record 0x32=50 attenuates one side to 0.797, 0x5E=94 to 0.530, oracle-checked on FF6 "
               "Techno de Chocobo's maracas and Fanatics' jingles); a 0x84 automation INSIDE such a note "
               "applies the track pan alone, which is the named residual");
  }
  if (badRecordSamples > 0) {
    stats.note(std::to_string(badRecordSamples) +
               " record(s) name a sample that is not inside the library payload; their articulation plays the "
               "first copied sample and the record is reported rather than dropped");
  }
  {
    int resolvedPairs = 0;
    for (const SourcePlan& plan : plans) resolvedPairs += static_cast<int>(plan.loops.size());
    const int emittedPairs = loopStarts;
    if (resolvedPairs > emittedPairs) {
      stats.note("kept " + std::to_string(emittedPairs) + " of " + std::to_string(resolvedPairs) +
                 " resolved loop pair(s); the rest live on note-less setup tracks (dropped with the "
                 "track; no audible content was on them)");
    }
  }
  if (sampleTableDivergences > 0) {
    stats.note("OPEN: " + std::to_string(sampleTableDivergences) +
               " record sample id(s) whose per-song table entry differs from the library table (first: id " +
               std::to_string(firstDivergentSample) +
               "); the driver's own per-song entry was used and the library table only as a fallback");
  }
  if (sampleBodiesWithoutEnd > 0) {
    stats.note(std::to_string(sampleBodiesWithoutEnd) +
               " sample body/bodies had no ADPCM END block inside the 256 KiB scan; the library table span was used");
  }
  if (sampleRepeatWithoutStart > 0) {
    stats.note(std::to_string(sampleRepeatWithoutStart) +
               " sample(s) carry the END-block repeat flag with no LOOP START flag; treated as one-shot");
  }
  if (sampleStartsOutsidePayload > 0) {
    stats.note(std::to_string(sampleStartsOutsidePayload) +
               " sample start(s) fall outside the library payload and were not copied");
  }
  if (clampedGates > 0) {
    stats.note("clamped " + std::to_string(clampedGates) + " escaped gate(s) to " +
               std::to_string(kMaxNoteTicks) + " ticks (the model's note duration is an int)");
  }
  if (fractionalTimes > 0) {
    stats.note("rounded " + std::to_string(fractionalTimes) +
               " fractional Q14 time/duration value(s) to ticks (the corpus contains none)");
  }
  if (zeroGates > 0) {
    stats.note(std::to_string(zeroGates) +
               " source note(s) carry a 0-tick gate; kept as 0 rather than clamped to 1, because clamping "
               "moves those notes' legato pairs from butt joint to overlap (docs/103 §4.3: 9 FF6 / 21 CT)");
  }
  if (malformedTracks > 0) {
    stats.note(std::to_string(malformedTracks) +
               " track stream(s) ended without a 0x80 stop or desynced; counted in unknownCommands");
  }
  {
    std::string reverbNote = "reverb: AKAO reverb template " + std::to_string(sequence.reverbType) +
                             " (" + psxReverbTypeName(sequence.reverbType) + ")";
    if (reverbTypeArg >= 0) {
      reverbNote += " from 0xA3 type " + std::to_string(reverbTypeArg) +
                    " (the SNTp driver's own 36-entry table, mapped onto the AKAO templates)";
    } else {
      reverbNote += " - the song sets no 0xA3, so the AKAO default template is applied";
    }
    stats.note(reverbNote);
  }
  if (!pack.game.empty()) {
    stats.note("detected " + pack.game + " from the overlay load address 0x8015/0x8017 (never the file name)");
  } else {
    stats.note("WARNING: the overlay load address is not one of the two measured SNTp bases; the output is "
               "unlabelled");
  }
  stats.note("dropped/approximated: 0x8C release-mask=" + std::to_string(retriggerCommands) +
             " 0xB0-0xB8 packed config=" + std::to_string(packedConfigCommands) + " 0xA1 mix=" +
             std::to_string(mixCommands) + " 0xA4 reverb delay=" + std::to_string(reverbDelayCommands) +
             " (total " + std::to_string(droppedEvents) + "); carried: auto-pan=" +
             std::to_string(stats.autoPanCommands) + " vibrato=" + std::to_string(stats.vibratoCommands) +
             " tremolo=" + std::to_string(stats.tremoloCommands) + " pitch-slide=" +
             std::to_string(stats.pitchSlideCommands) + " 0x88-mid-note-bends=" +
             std::to_string(stats.pitchBendCommands) + " 0x88-mid-note-vibrato=" +
             std::to_string(stats.pitchVibratoCommands) + " noise-clock=" +
             std::to_string(stats.noiseClockCommands) + " noise-trigger=" +
             std::to_string(stats.noiseTriggerCommands) +
             "; silent/inert: 0x8B callback=" + std::to_string(silentCallbacks) +
             "; annotations skipped: 0x81 track id=" + std::to_string(trackIdMarkers) + " 0xFF loop marker=" +
             std::to_string(loopBodyMarkers) + " documented no-op opcodes=" + std::to_string(noopCommands));
  if (stats.noiseTriggerCommands > 0 || stats.noiseClockCommands > 0) {
    stats.note("noise layer: " + std::to_string(stats.noiseClockCommands) +
               " 0xA0 noise-clock operand(s) carried as 0xAC (the byte is SPUCNT bits 8..13, the shared "
               "generator's rate - NOT a reverb work area), " + std::to_string(stats.noiseTriggerCommands) +
               " 0x8C explicit-voice trigger(s) carried as a synthetic C4 NoiseOn track with the measured "
               "envelope ADSR1 0xBE0F/ADSR2 0 and the measured volume 128/32767" +
               (stats.noiseNotes > 0 ? "; the running noise note is not a source note and is counted separately"
                                     : "; no noise note was added") +
               "; the released 0x8C release-mask mode (" + std::to_string(noiseReleaseCommands) +
               " site(s)) stays dropped");
  }
  stats.note("pitch slide quantisation: the measured quadratic ramp is carried as a per-note key offset "
             "(whole semitones) plus integer-semitone 0xA4 ramp steps, so a note onset is within 0.5 st and "
             "each ramp step within 1 st; slide key clamps=" + std::to_string(slideKeyClamps) +
             ", clamped/oversized ramp steps=" + std::to_string(slideQuantisations));
  stats.note("slur/legato: the SNTp driver has no slur, note-off or tie opcode (docs/102 §7.1; all 128 "
             "jump-table entries are named) and the oracle abut/overlap traces confirm it: the first note's "
             "KEYOFF lands on its own gate end while an overlapping second note is already sounding, and the "
             "second note takes a new voice (KEYON mask 1 then 2) - overlap is two voices, which the "
             "importer's overlap lanes already reproduce");
  if (nestedLoopViolations > 0) {
    stats.note("OPEN: " + std::to_string(nestedLoopViolations) +
               " loop nesting level(s) exceed the target's 4-deep C8/C9 stack");
  }
  if (postLoopEvents > 0) {
    stats.note("kept " + std::to_string(postLoopEvents) +
               " event(s) written after an infinite loop's close (unreachable on the source driver; the "
               "player's loop wrap never plays them)");
  }
  stats.note("fine-tune reading: record +4 high byte = unity key, low byte = fine shift in libsnd's 1/128 "
             "semitone unit (docs/102 §3.2 calls the split INFERRED; the SPU oracle pitch of FF6 101a's "
             "instrument 9 matches this reading to ~0.4 cent)");
  stats.note("converted: " + std::to_string(sequence.tracks.size()) + " track(s), " +
             std::to_string(notes) + " note(s), " + std::to_string(stats.emittedEvents) + " emitted event(s), " +
             std::to_string(stats.sequenceSeconds) + " s at the converted tempo map");
  sequence.diagnostics = stats.diagnostics;

  if (sequence.tracks.empty()) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::EventLimit, "the SNTp song produced no playable tracks", 0}};
  }
  return Result<PsxImport>{std::move(out), Error{}};
}

}  // namespace akseq::codec::psx
