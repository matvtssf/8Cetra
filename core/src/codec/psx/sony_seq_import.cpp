// Akao Sequencer — Sony PSY-Q SEQ + VAB input driver (see `sony_seq_import.h`).
//
// THIS FILE IS THE DECODER. `looksLikeSonySeqImage` / `sonySeqGameId` are the structural detection;
// `importSonySeq` decodes the pack into the canonical model. The format references are docs/100
// (FF5 PSX, the measured layout and event census) and docs/101 (FF1 Origins, the RAM-resident pair);
// the conversion laws are docs/104 §2/§4.
//
// WHAT THE OUTPUT IS, in the FF7-shaped model the Player already speaks:
//   * ONE MODEL TRACK PER OVERLAP LANE: a Sony channel is polyphonic in the source driver, the model's
//     track is monophonic, so a channel's notes are split into lanes by a greedy interval assignment and
//     every lane becomes a track (deterministic order: channel ascending, lane index ascending). A
//     model track is therefore non-overlapping. When the lane total would exceed the target's track
//     ceiling (32), the notes are packed onto tracks by the same greedy rule over all channels, so no
//     note is lost; only a song that needs it mixes channels on one track, and every lane handoff is a
//     clean state boundary because all the effect state is written per note.
//   * one bank ARTICULATION PER SOURCE TONE RECORD. A VAB program is a key-split multisample and the
//     FF7 model is one articulation per program, so the split is baked the way the FF8 importer bakes
//     FF8's: every note resolves its tone from the current program + key and a `0xA1` names the bank
//     program for that tone before the note when it changes.
//   * the sample bodies are COPIED VERBATIM (both sides are PSX ADPCM): FF5 PSX's 39 shared bodies out
//     of `ff5.psflib` at 0x80120000 in VAG-id order, FF1 Origins' own bodies after its VAB tables.
//   * the driver's measured effect laws are baked into the stream because the model has no
//     instrument-level home for them (docs/104 §4.4): velocity² and CC7² into `0xA8`/`0xA3`, the
//     squared pan split into the Player's linear `0xAA` law, programme/tone volume folded into the
//     expression lane, the tone's reverb flag into `0xC2`/`0xC3`. Every value is written ABSOLUTE at the
//     note that needs it (from the state snapshot taken when the note started), so a track carrying
//     several lanes still gives each note exactly its own channel's state; the channel's CC7/CC10
//     events are additionally replicated inside that channel's span so a mid-note change still lands.
//   * pitch bend (14-bit LSB-first, range in semitones per tone) is approximated and COUNTED: a
//     periodic run becomes `0xB4`/`0xB5`/`0xB6` vibrato, a ramp becomes a chain of `0xA4` slides, and
//     what cannot be expressed is tallied rather than dropped silently — the classification totals
//     always add up to the source's bend count.
//   * loops: the Sony protocol's `CC99=20` / `CC6=127` / `CC99=30` marks become a `0xC8`/`0xCA` pair on
//     EVERY track (they are timeline points), and each track ends with `0xA0`.
#include "akseq/codec/psx/sony_seq_import.h"

#include "akseq/config/instrument_standard.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::codec::psx {

// The model types live in the sibling AKAO namespace; the contract in psx_common.h spells them fully
// qualified, so the decoder keeps a short local alias rather than repeating the qualification.
using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::SourceInstrument;
using codec::akao::SourceInstrumentRegion;
using codec::akao::Track;
using codec::akao::VoiceKind;

namespace {

// ---------------------------------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------------------------------

constexpr std::uint8_t kPQes[4] = {'p', 'Q', 'E', 'S'};
constexpr std::uint8_t kPBav[4] = {'p', 'B', 'A', 'V'};

// The shared FF5 PSX sample bank: 39 raw VAG bodies, concatenated in VAG-id order, inside ff5.psflib
// (docs/100 §1.3). The per-song VAB size table gives each body's length.
constexpr std::uint32_t kFf5SampleBankVma = 0x80120000;
// The PSF host's three config bytes (rdepth/rtype/seqvol) inside ff5.psflib (docs/100 §1.2): the host's
// own marker strings sit at the start of the lib's text (`0x80010008` is `rtype`), and only a flattened
// image that actually carries that host has a config byte to read. A synthetic/overlay-only image must
// not treat whatever lies at the config VMA as a Sony rtype.
constexpr std::uint32_t kFf5HostConfigVma = 0x80020000;
constexpr std::uint32_t kFf5HostRtypeNameVma = 0x80010008;  // "rtype", docs/100 §1.2

[[nodiscard]] bool ff5PsfHostPresent(const Image& image) noexcept {
  return image.u8(kFf5HostRtypeNameVma + 0) == static_cast<std::uint8_t>('r') &&
         image.u8(kFf5HostRtypeNameVma + 1) == static_cast<std::uint8_t>('t') &&
         image.u8(kFf5HostRtypeNameVma + 2) == static_cast<std::uint8_t>('y') &&
         image.u8(kFf5HostRtypeNameVma + 3) == static_cast<std::uint8_t>('p') &&
         image.u8(kFf5HostRtypeNameVma + 4) == static_cast<std::uint8_t>('e');
}

// A VAB's fixed tables: header 0x20, the 128-slot ProgAtr table 0x800, 16 tone records of 32 bytes per
// declared program, and the 256-entry u16 VAG size table (docs/100 §3.1).
constexpr std::uint32_t kVabHeaderBytes = 0x20;
constexpr std::uint32_t kVabProgramTableBytes = 16 * 128;
constexpr std::uint32_t kVabToneRecordBytes = 32;
constexpr std::uint32_t kVabToneSlots = 16;
constexpr std::uint32_t kVagSizeTableBytes = 2 * 256;

// One model track per Sony channel, and a hard cap on a single song's event stream.
constexpr int kSonyChannels = 16;
constexpr int kMaxSeqEvents = 400000;

// The FF7 model's tempo law: 0xE8 carries a period, BPM = period / 214.998204 (docs/104 §4.1; the
// FF8 importer's own rescale uses the same divisor).
constexpr double kFf7TempoDivisor = 214.998204;
constexpr double kSourceTempoUnit = 60000000.0;  // microseconds per quarter -> BPM

std::uint32_t vabTablesSize(int programs) {
  return kVabHeaderBytes + kVabProgramTableBytes +
         kVabToneRecordBytes * kVabToneSlots * static_cast<std::uint32_t>(programs) +
         kVagSizeTableBytes;
}

// ---------------------------------------------------------------------------------------------------
// Byte and magic helpers
// ---------------------------------------------------------------------------------------------------

bool magicAt(const Image& image, std::uint32_t vma, const std::uint8_t* magic, std::size_t bytes) {
  const auto span = image.spanAt(vma, bytes);
  return span.size() == bytes && std::memcmp(span.data(), magic, bytes) == 0;
}

std::uint16_t be16(const Image& image, std::uint32_t vma) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(image.u8(vma)) << 8) | image.u8(vma + 1));
}

std::uint32_t be24(const Image& image, std::uint32_t vma) {
  return (static_cast<std::uint32_t>(image.u8(vma)) << 16) |
         (static_cast<std::uint32_t>(image.u8(vma + 1)) << 8) | image.u8(vma + 2);
}

std::uint32_t be32(const Image& image, std::uint32_t vma) {
  return (static_cast<std::uint32_t>(image.u8(vma)) << 24) |
         (static_cast<std::uint32_t>(image.u8(vma + 1)) << 16) |
         (static_cast<std::uint32_t>(image.u8(vma + 2)) << 8) | image.u8(vma + 3);
}

// Is the byte stream a plausible Sony SEQ event stream? The FIRST byte is a delta VLQ, not a status,
// so it may be a continuation byte (>= 0x80) — FF1 Origins' `136 Ending Theme` starts with `85 46`
// (delta 710) because its loop opens with the first event. So the check walks the first VLQ and asks
// the byte after it to be a status this format can start with.
bool plausibleSeqStream(const Image& image, std::uint32_t dataVma) {
  std::uint32_t pos = dataVma;
  int groups = 0;
  for (;;) {
    if (!image.contains(pos) || groups >= 4) return false;
    const std::uint8_t byte = image.u8(pos);
    ++pos;
    ++groups;
    if ((byte & 0x80) == 0) break;
  }
  if (!image.contains(pos)) return false;
  const std::uint8_t status = image.u8(pos);
  if (status == 0xFF) return true;
  const std::uint8_t high = static_cast<std::uint8_t>(status & 0xF0);
  return high == 0x90 || high == 0x80 || high == 0xB0 || high == 0xC0 || high == 0xE0;
}

// A plausible Sony SEQ v1 header: `pQES`, version 0..2, a musical resolution, a non-zero tempo and
// an event stream that starts with a delta/status pair (docs/100 §2.2).
bool validSeqHeader(const Image& image, std::uint32_t vma) {
  if (!magicAt(image, vma, kPQes, 4) || !image.contains(vma, 0x10)) return false;
  const std::uint32_t version = be32(image, vma + 4);
  if (version > 2) return false;
  const std::uint16_t resolution = be16(image, vma + 8);
  if (resolution < 24 || resolution > 960) return false;
  if (be24(image, vma + 0x0A) == 0) return false;
  return plausibleSeqStream(image, vma + 0x0F);
}

// A plausible VAB v7 header (docs/100 §3.1): LE version 3..8, program count <= 128, sane tables.
bool validVabHeader(const Image& image, std::uint32_t vma) {
  if (!magicAt(image, vma, kPBav, 4) || !image.contains(vma, kVabHeaderBytes)) return false;
  const std::uint32_t version = image.u32(vma + 4);
  if (version < 3 || version > 8) return false;
  const std::uint16_t programs = image.u16(vma + 0x12);
  if (programs > 128 || programs == 0) return false;
  return true;
}

// Where a song's pack is, and which packaging was measured for it.
struct PackLocation {
  std::string game;  // "ff5psx" or "ff1psx"
  std::uint32_t vabVma = 0;
  std::uint32_t seqVma = 0;
};

// The VAG size table's declared payload: sum of the `vs` entries, each u16 * 8 bytes (docs/100 §3.1).
std::uint32_t declaredSampleBytes(const Image& image, std::uint32_t vabVma, int programs, int vags,
                                  bool& inBounds) {
  const std::uint32_t tableVma = vabVma + kVabHeaderBytes + kVabProgramTableBytes +
                                 kVabToneRecordBytes * kVabToneSlots *
                                     static_cast<std::uint32_t>(programs);
  std::uint32_t total = 0;
  inBounds = true;
  for (int i = 0; i < vags; ++i) {
    if (!image.contains(tableVma + static_cast<std::uint32_t>(2 * (i + 1)), 2)) {
      inBounds = false;
      return total;
    }
    total += static_cast<std::uint32_t>(image.u16(tableVma + static_cast<std::uint32_t>(2 * (i + 1)))) * 8u;
  }
  return total;
}

// Find the song's own pack. This is the IMPORT's locator and it is deliberately stricter than the cheap
// detection predicates above (which stay allocation-free and are what the driver registry asks): a
// candidate must satisfy the measured structural arithmetic of one of the two packagings.
//   FF5 PSX    descriptor {2, 0x0C, seq_off} 12 bytes before `pBAV`; the VAB tables end exactly on the
//              `pQES`; the shared sample bank is in the flattened ff5.psflib image.
//   FF1 PSX    the VAB is complete: `total_size` lands exactly on the `pQES`, and
//              `total_size == tables_size + sum(VAG sizes)`.
bool locatePack(const Image& image, PackLocation& out) {
  const auto bytes = image.bytes();
  if (bytes.size() < 0x40) return false;
  std::vector<std::uint32_t> candidates;
  for (std::size_t i = 0; i + 4 <= bytes.size();) {
    const void* hit = std::memchr(bytes.data() + i, 'p', bytes.size() - i);
    if (hit == nullptr) break;
    const auto* at = static_cast<const std::uint8_t*>(hit);
    if (at + 4 <= bytes.data() + bytes.size() && std::memcmp(at, kPBav, 4) == 0) {
      candidates.push_back(image.baseVma() + static_cast<std::uint32_t>(at - bytes.data()));
    }
    i = static_cast<std::size_t>(at - bytes.data()) + 1;
  }
  // FF5 first: the descriptor packaging is unambiguous.
  for (const std::uint32_t vma : candidates) {
    if (!validVabHeader(image, vma)) continue;
    if (vma < image.baseVma() + 12) continue;
    if (image.u32(vma - 12) != 2 || image.u32(vma - 8) != 0x0C) continue;
    const std::uint32_t seqOffset = image.u32(vma - 4);
    if (seqOffset < 12) continue;
    const std::uint32_t seqVma = vma - 12 + seqOffset;
    if (!validSeqHeader(image, seqVma)) continue;
    const int programs = image.u16(vma + 0x12);
    if (vma + vabTablesSize(programs) != seqVma) continue;
    out.game = "ff5psx";
    out.vabVma = vma;
    out.seqVma = seqVma;
    return true;
  }
  // FF1 Origins: the complete VAB whose declared size lands on its sequence.
  for (const std::uint32_t vma : candidates) {
    if (!validVabHeader(image, vma)) continue;
    const int programs = image.u16(vma + 0x12);
    const int vags = image.u16(vma + 0x16);
    if (vags <= 0) continue;
    const std::uint32_t totalSize = image.u32(vma + 0x0C);
    if (totalSize < vabTablesSize(programs)) continue;
    const std::uint32_t seqVma = vma + totalSize;
    if (!validSeqHeader(image, seqVma)) continue;
    bool inBounds = false;
    const std::uint32_t sampleBytes = declaredSampleBytes(image, vma, programs, vags, inBounds);
    if (!inBounds || vabTablesSize(programs) + sampleBytes != totalSize) continue;
    out.game = "ff1psx";
    out.vabVma = vma;
    out.seqVma = seqVma;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------
// VAB v7 (docs/100 §3.1, docs/101 §1.3)
// ---------------------------------------------------------------------------------------------------

struct VabTone {
  int programSlot = 0;
  int toneSlot = 0;
  int prior = 0;
  int mode = 0;  // bit 2 (value 4) = reverb applied (docs/100 §1.4)
  int vol = 127;
  int pan = 64;
  int center = 60;  // the unity key
  int shift = 0;
  int keyLow = 0;
  int keyHigh = 127;
  int vibW = 0;
  int vibT = 0;
  int porW = 0;
  int porT = 0;
  int pbmin = 0;
  int pbmax = 0;
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  int parentProgram = 0;
  int vag = 0;  // 1-based VAG id
  int artIndex = -1;
};

struct VabProgram {
  int slot = 0;
  int tones = 0;
  int mvol = 127;
  int mpan = 64;
  int prior = 0;
  int mode = 0;
  std::vector<int> toneIndices;
};

struct Vab {
  bool valid = false;
  std::uint32_t version = 0;
  std::uint32_t totalSize = 0;
  std::uint32_t vma = 0;
  int declaredPrograms = 0;  // header `ps`
  int declaredTones = 0;     // header `ts` (stale on FF5: docs/100 §1.4 — not used)
  int declaredVags = 0;      // header `vs`
  int masterVolume = 127;
  int masterPan = 64;
  int bankAttr1 = 0;
  int bankAttr2 = 0;
  std::vector<VabProgram> programs;
  std::vector<VabTone> tones;           // flat; artIndex == index
  std::vector<std::uint32_t> vagSizes;  // index 0 is VAG 1
  std::uint32_t sampleDataVma = 0;
  std::uint32_t sampleBytes = 0;
};

bool parseVab(const Image& image, std::uint32_t vma, std::string_view game, Vab& out, Error& error) {
  if (!validVabHeader(image, vma)) {
    error = Error{Code::CorruptHeader, "the VAB header at 0x" + std::to_string(vma) + " is not a pBAV v3..v8",
                  vma};
    return false;
  }
  out.valid = true;
  out.vma = vma;
  out.version = image.u32(vma + 4);
  out.totalSize = image.u32(vma + 0x0C);
  out.declaredPrograms = image.u16(vma + 0x12);
  out.declaredTones = image.u16(vma + 0x14);
  out.declaredVags = image.u16(vma + 0x16);
  out.masterVolume = image.u8(vma + 0x18);
  out.masterPan = image.u8(vma + 0x19);
  out.bankAttr1 = image.u8(vma + 0x1A);
  out.bankAttr2 = image.u8(vma + 0x1B);
  const int programs = out.declaredPrograms;
  const int vags = out.declaredVags;
  if (programs <= 0 || programs > 128) {
    error = Error{Code::CorruptHeader,
                  "the VAB declares " + std::to_string(programs) + " program(s)", vma + 0x12};
    return false;
  }
  if (vags <= 0 || vags > 256) {
    error = Error{Code::CorruptHeader, "the VAB declares " + std::to_string(vags) + " VAG(s)",
                  vma + 0x16};
    return false;
  }
  const std::uint32_t tablesSize = vabTablesSize(programs);
  if (!image.contains(vma, tablesSize)) {
    error = Error{Code::CorruptHeader, "the VAB tables at 0x" + std::to_string(vma) +
                                           " run past the end of the image",
                  vma};
    return false;
  }

  // PROGRAM AND TONE TABLES. The program table is the SDK's fixed 128 slots, but the tone table holds
  // one 512-byte block per DECLARED program (`ps`), packed in VALID-PROGRAM ORDER — measured on FF1
  // (docs/101 §1.3: slots 6..9 -> blocks 0..3) and on FF5 song 103 (valid slots 0..5, 7..10), so a
  // converter that indexes blocks by program slot decodes the wrong instruments.
  int block = 0;
  for (int slot = 0; slot < 128 && block < programs; ++slot) {
    const std::uint32_t progVma = vma + kVabHeaderBytes + static_cast<std::uint32_t>(16 * slot);
    const int toneCount = image.u8(progVma);
    if (toneCount == 0) continue;
    VabProgram program;
    program.slot = slot;
    program.tones = std::min(toneCount, static_cast<int>(kVabToneSlots));
    program.mvol = image.u8(progVma + 1);
    program.prior = image.u8(progVma + 2);
    program.mode = image.u8(progVma + 3);
    program.mpan = image.u8(progVma + 4);
    for (int t = 0; t < program.tones; ++t) {
      const std::uint32_t toneVma = vma + kVabHeaderBytes + kVabProgramTableBytes +
                                    static_cast<std::uint32_t>(block) *
                                        (kVabToneSlots * kVabToneRecordBytes) +
                                    static_cast<std::uint32_t>(t) * kVabToneRecordBytes;
      VabTone tone;
      tone.programSlot = slot;
      tone.toneSlot = t;
      tone.prior = image.u8(toneVma + 0);
      tone.mode = image.u8(toneVma + 1);
      tone.vol = image.u8(toneVma + 2);
      tone.pan = image.u8(toneVma + 3);
      tone.center = image.u8(toneVma + 4) & 0x7F;
      tone.shift = image.u8(toneVma + 5);
      tone.keyLow = image.u8(toneVma + 6) & 0x7F;
      tone.keyHigh = image.u8(toneVma + 7) & 0x7F;
      tone.vibW = image.u8(toneVma + 8);
      tone.vibT = image.u8(toneVma + 9);
      tone.porW = image.u8(toneVma + 10);
      tone.porT = image.u8(toneVma + 11);
      tone.pbmin = image.u8(toneVma + 12);
      tone.pbmax = image.u8(toneVma + 13);
      tone.adsr1 = image.u16(toneVma + 16);
      tone.adsr2 = image.u16(toneVma + 18);
      tone.parentProgram = image.u16(toneVma + 20);
      tone.vag = image.u16(toneVma + 22);
      tone.artIndex = static_cast<int>(out.tones.size());
      program.toneIndices.push_back(tone.artIndex);
      out.tones.push_back(tone);
    }
    out.programs.push_back(std::move(program));
    ++block;
  }

  // VAG SIZE TABLE and the bodies it indexes.
  const std::uint32_t sizeTableVma = vma + kVabHeaderBytes + kVabProgramTableBytes +
                                     kVabToneRecordBytes * kVabToneSlots *
                                         static_cast<std::uint32_t>(programs);
  out.sampleDataVma = sizeTableVma + kVagSizeTableBytes;
  out.sampleBytes = 0;
  for (int i = 0; i < vags; ++i) {
    if (!image.contains(sizeTableVma + static_cast<std::uint32_t>(2 * (i + 1)), 2)) {
      error = Error{Code::CorruptHeader, "the VAG size table runs past the end of the image",
                    sizeTableVma};
      return false;
    }
    const std::uint32_t bytes = static_cast<std::uint32_t>(image.u16(sizeTableVma + static_cast<std::uint32_t>(2 * (i + 1)))) * 8u;
    out.vagSizes.push_back(bytes);
    out.sampleBytes += bytes;
  }
  if (out.sampleBytes == 0) {
    error = Error{Code::CorruptHeader, "the VAB's VAG size table is empty", sizeTableVma};
    return false;
  }

  if (game == "ff5psx") {
    // The bodies live in the shared ff5.psflib image, not after the per-song tables.
    if (!image.contains(kFf5SampleBankVma, out.sampleBytes)) {
      error = Error{Code::NoSequence,
                    "the shared ff5.psflib sample bank at 0x80120000 is missing: the image carries "
                    "the per-song VAB tables but not the library's " +
                        std::to_string(out.sampleBytes) + " bytes of VAG bodies (a .psf whose _lib "
                        "did not resolve)",
                    vma};
      return false;
    }
    out.sampleDataVma = kFf5SampleBankVma;
  } else {
    if (!image.contains(out.sampleDataVma, out.sampleBytes)) {
      error = Error{Code::CorruptHeader, "the VAB's sample bodies run past the end of the image",
                    out.sampleDataVma};
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------
// Sony SEQ v1 (docs/100 §2)
// ---------------------------------------------------------------------------------------------------

enum class SeqKind : std::uint8_t { NoteOn, NoteOff, Control, ProgramChange, PitchBend, Tempo, End };

struct SeqEvent {
  SeqKind kind = SeqKind::End;
  std::int32_t tick = 0;  // source ticks (resolution from the header)
  std::uint32_t offset = 0;
  std::uint8_t channel = 0;
  std::uint8_t key = 0;
  std::uint8_t velocity = 0;
  std::uint8_t control = 0;
  std::uint8_t value = 0;
  std::uint8_t program = 0;
  std::uint16_t bend = 0x2000;  // 14-bit, centre 0x2000
  std::uint32_t tempoUs = 0;
};

struct SonySeq {
  bool valid = false;
  std::uint32_t vma = 0;
  std::uint32_t version = 0;
  std::uint16_t resolution = 480;
  std::uint32_t tempoUs = 500000;
  int rhythmNumerator = 0;
  int rhythmDenominator = 0;
  std::vector<SeqEvent> events;
};

// One event of the SMF-style stream. Running status covers 0xFF too (docs/100 §2.3): the corpus writes
// repeated tempo events as `delta 51 xx xx xx` with the previous `FF 51` status still in effect.
bool parseSeq(const Image& image, std::uint32_t vma, SonySeq& out, Error& error) {
  if (!validSeqHeader(image, vma)) {
    error = Error{Code::CorruptHeader, "the pQES header at 0x" + std::to_string(vma) + " is not a Sony SEQ", vma};
    return false;
  }
  out.valid = true;
  out.vma = vma;
  out.version = be32(image, vma + 4);
  if (out.version != 1) {
    error = Error{Code::UnsupportedVersion,
                  "Sony SEQ version " + std::to_string(out.version) + " is not supported (measured: 1)",
                  vma + 4};
    return false;
  }
  out.resolution = be16(image, vma + 8);
  out.tempoUs = be24(image, vma + 0x0A);
  out.rhythmNumerator = image.u8(vma + 0x0D);
  out.rhythmDenominator = image.u8(vma + 0x0E);

  const std::uint32_t endVma = image.endVma();
  std::uint32_t pos = vma + 0x0F;
  std::uint8_t running = 0;
  std::int32_t tick = 0;
  bool reachedEnd = false;
  int guard = 0;
  while (pos < endVma) {
    if (++guard > kMaxSeqEvents) {
      error = Error{Code::EventLimit,
                    "the sequence produced more than " + std::to_string(kMaxSeqEvents) + " events",
                    pos};
      return false;
    }
    // Delta: SMF-style 7-bit groups, big-endian, at most four bytes (docs/100 §2.3).
    std::int32_t delta = 0;
    int groups = 0;
    for (;;) {
      if (!image.contains(pos)) {
        error = Error{Code::CorruptHeader, "the event stream ends inside a delta time", pos};
        return false;
      }
      const std::uint8_t byte = image.u8(pos);
      ++pos;
      ++groups;
      delta = (delta << 7) | static_cast<std::int32_t>(byte & 0x7F);
      if ((byte & 0x80) == 0) break;
      if (groups >= 4) {
        error = Error{Code::CorruptHeader, "a delta time is longer than four VLQ bytes", pos};
        return false;
      }
    }
    if (tick > 0x7FFFFFFF - delta) {
      error = Error{Code::CorruptHeader, "the sequence's absolute tick overflows", pos};
      return false;
    }
    tick += delta;
    if (!image.contains(pos)) {
      error = Error{Code::CorruptHeader, "the event stream ends after a delta time", pos};
      return false;
    }
    std::uint8_t status = image.u8(pos);
    if (status < 0x80) {
      if (running == 0) {
        error = Error{Code::UnknownOpcode,
                      "data byte 0x" + std::to_string(status) + " with no running status in force", pos};
        return false;
      }
      status = running;
    } else {
      running = status;
      ++pos;
    }
    SeqEvent event;
    event.tick = tick;
    event.offset = pos;
    event.channel = static_cast<std::uint8_t>(status & 0x0F);
    const std::uint8_t high = static_cast<std::uint8_t>(status & 0xF0);
    if (high == 0x90 || high == 0x80) {
      if (!image.contains(pos, 2)) {
        error = Error{Code::CorruptHeader, "a note event is truncated at the end of the image", pos};
        return false;
      }
      event.key = image.u8(pos);
      event.velocity = image.u8(pos + 1);
      pos += 2;
      // All note-offs are note-on velocity 0 (docs/100 §2.4); the corpus has no 0x8x at all, but the
      // status is legal and is decoded as its own off.
      event.kind = (high == 0x90 && event.velocity > 0) ? SeqKind::NoteOn : SeqKind::NoteOff;
    } else if (high == 0xB0) {
      if (!image.contains(pos, 2)) {
        error = Error{Code::CorruptHeader, "a control-change event is truncated", pos};
        return false;
      }
      event.kind = SeqKind::Control;
      event.control = image.u8(pos);
      event.value = image.u8(pos + 1);
      pos += 2;
    } else if (high == 0xC0) {
      if (!image.contains(pos)) {
        error = Error{Code::CorruptHeader, "a program-change event is truncated", pos};
        return false;
      }
      event.kind = SeqKind::ProgramChange;
      event.program = image.u8(pos);
      ++pos;
    } else if (high == 0xE0) {
      if (!image.contains(pos, 2)) {
        error = Error{Code::CorruptHeader, "a pitch-bend event is truncated", pos};
        return false;
      }
      event.kind = SeqKind::PitchBend;
      // 14-bit, LSB first, centre 0x2000 (docs/100 §4.4).
      event.bend = static_cast<std::uint16_t>(((static_cast<std::uint16_t>(image.u8(pos + 1)) & 0x7F) << 7) |
                                              (static_cast<std::uint16_t>(image.u8(pos)) & 0x7F));
      pos += 2;
    } else if (status == 0xFF) {
      if (!image.contains(pos)) {
        error = Error{Code::CorruptHeader, "a meta event is truncated", pos};
        return false;
      }
      const std::uint8_t type = image.u8(pos);
      ++pos;
      if (type == 0x51) {
        if (!image.contains(pos, 3)) {
          error = Error{Code::CorruptHeader, "a tempo meta event is truncated", pos};
          return false;
        }
        event.kind = SeqKind::Tempo;
        event.tempoUs = be24(image, pos);
        pos += 3;
      } else if (type == 0x2F) {
        event.kind = SeqKind::End;
        out.events.push_back(event);
        reachedEnd = true;
        break;
      } else {
        error = Error{Code::UnknownOpcode,
                      "meta event 0x" + std::to_string(type) + " is not used by this format", pos};
        return false;
      }
    } else {
      error = Error{Code::UnknownOpcode,
                    "status byte 0x" + std::to_string(status) + " is not a Sony SEQ event", pos};
      return false;
    }
    out.events.push_back(event);
  }
  if (!reachedEnd) {
    error = Error{Code::CorruptHeader, "the event stream ended without FF 2F", pos};
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------
// Conversion helpers
// ---------------------------------------------------------------------------------------------------

// Source tick -> model tick. The corpus is 480 ticks/quarter and the model is 48, so this is the
// docs/104 §4.1 law (`ff7_tick = round(source_tick * 48 / resolution)`) on absolute ticks.
int toModelTick(std::int32_t sourceTick, int resolution) {
  if (sourceTick <= 0) return 0;
  if (resolution <= 0) resolution = 480;
  const long long scaled = static_cast<long long>(sourceTick) * codec::akao::kPpqn +
                           static_cast<long long>(resolution) / 2;
  const long long model = scaled / resolution;
  if (model > 0x7FFFFFFFLL) return 0x7FFFFFFF;
  return static_cast<int>(model);
}

// The source's own driver converts its microseconds-per-quarter to an INTEGER BPM (docs/100 §1.2:
// `div 0x03938700` rounded), and the model's 0xE8 carries a period through the FF7 divisor. Mirroring
// `akako_ff8_import.cpp`'s tempo rescale is exactly `round(bpm * 214.998204)`.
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

// The measured volume laws (docs/100 §4.2): velocity and channel volume are applied squared by the
// source driver, while the model's Volume/Expression path is a linear multiplier, so the operand is
// `round(127 * (v/127)^2)`.
int squaredVolumeOperand(int value) {
  const double v = static_cast<double>(std::clamp(value, 0, 127));
  return std::clamp(static_cast<int>(std::lround(127.0 * (v / 127.0) * (v / 127.0))), 0, 127);
}

// The measured pan law (docs/100 §4.3): the source splits L/R by the SQUARE of the distance from the
// centre with a hard centre, while the Player's law is two linear ramps (player.cpp). Inverting the
// target's ramp gives the operand that reproduces the source's gains.
int squaredPanOperand(int pan) {
  const int value = std::clamp(pan, 0, 127);
  if (value <= 64) {
    const double normalized = static_cast<double>(value) / 64.0;
    return std::clamp(static_cast<int>(std::lround(64.0 * normalized * normalized)), 0, 64);
  }
  const double normalized = static_cast<double>(127 - value) / 63.0;
  return std::clamp(127 - static_cast<int>(std::lround(63.0 * normalized * normalized)), 64, 127);
}

// The VAB tone `shift`: measured as 1/128 of a semitone, up (docs/100 §1.4, docs/104 §4.3), i.e.
// 100/128 cents per unit, which is the only tuning field an FF7 articulation has.
double shiftCents(int shift) { return static_cast<double>(shift) * 100.0 / 128.0; }

// The FF7 note opcode for a key and a sounding span. The Player schedules from `Event::duration`, so
// the opcode only has to be a legal note byte whose delta index is the closest table value at or below
// the span (the FF8 importer's rule).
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
// Pitch-bend approximation
// ---------------------------------------------------------------------------------------------------
//
// The source's bend is a 14-bit wheel with a per-tone semitone range. The model has no wheel: `0xA4` is
// a one-shot slide and `0xB4`/`0xB5`/`0xB6` an LFO, so a run of bends is analysed into one of those
// and every event is COUNTED into exactly one class (the totals are asserted in the test):
//   * inaudible — no note sounding, a tone with zero range, or a value at the centre;
//   * vibrato   — a periodic run becomes B4 (delay 0, rate) + B5 (depth) + B6 off;
//   * slide     — a non-periodic run becomes a chain of A4 slides, one per whole semitone crossed;
//   * dropped   — recognised but not representable (sub-semitone movement), counted and reported.
struct BendPoint {
  int tick = 0;  // model ticks
  double cents = 0.0;
};

struct BendCounts {
  int total = 0;
  int inaudible = 0;
  int vibrato = 0;
  int slide = 0;
  int dropped = 0;
  int vibratoRuns = 0;
  int slideRuns = 0;
  int a4Events = 0;
  int b4Events = 0;
};

// The B5 depth operand that produces `cents` half-swing at the driver's unity pitch register, through
// the measured depth law (player.cpp / docs/82 §1.3). The fine half (bit 7 clear) is the register-
// relative range; the coarse half (bit 7 set) covers the large swings.
int vibratoDepthOperand(double cents) {
  const double amplitude = std::max(cents, 0.0);
  if (amplitude <= 55.0) {
    // fine: depth16 = floor(d * 240/128); at the unity register the positive swing is ~depth16
    // register units, i.e. ~0.79 cents per operand unit.
    const int depth = static_cast<int>(std::lround(amplitude / 0.79));
    return std::clamp(depth, 1, 127);
  }
  // coarse: depth16 = 32*d, so the offset ratio is 1 + 32*d/4096.
  const double ratio = std::pow(2.0, amplitude / 1200.0) - 1.0;
  const int depth = static_cast<int>(std::lround(ratio * 4096.0 / 32.0));
  return 0x80 | std::clamp(depth, 1, 127);
}

// The B4 rate operand for a cycle frequency: the Player's own law is `rateHz = 6.25 / code` for the
// standard vibrato shape (player.h kAkaoVibratoRate1Hz / code).
int vibratoRateOperand(double hz) {
  if (hz <= 0.0) return 6;
  return std::clamp(static_cast<int>(std::lround(6.25 / hz)), 1, 127);
}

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

// The tempo map of the CONVERTED sequence, in model ticks and BPM: the header tempo at tick 0 plus
// every FF 51 event at its own tick. Used for the length report and for the vibrato rate.
struct TempoPoint {
  int tick = 0;
  double bpm = 120.0;
};

std::vector<TempoPoint> buildTempoMap(const SonySeq& seq, int resolution, int& clampedEvents) {
  std::vector<TempoPoint> points;
  bool clamped = false;
  points.push_back(TempoPoint{0, kSourceTempoUnit / static_cast<double>(std::max<std::uint32_t>(seq.tempoUs, 1))});
  clampedEvents = 0;
  for (const SeqEvent& event : seq.events) {
    if (event.kind != SeqKind::Tempo) continue;
    const std::uint16_t period = tempoPeriodForUs(event.tempoUs, clamped);
    if (clamped) ++clampedEvents;
    points.push_back(TempoPoint{toModelTick(event.tick, resolution),
                                kFf7TempoDivisor > 0.0
                                    ? static_cast<double>(period) / kFf7TempoDivisor
                                    : 120.0});
  }
  std::stable_sort(points.begin(), points.end(),
                   [](const TempoPoint& a, const TempoPoint& b) { return a.tick < b.tick; });
  return points;
}

double secondsForTicks(const std::vector<TempoPoint>& map, int endTick) {
  if (map.empty() || endTick <= 0) return 0.0;
  double seconds = 0.0;
  int previousTick = 0;
  double bpm = map.front().bpm;
  for (const TempoPoint& point : map) {
    if (point.tick <= 0) {
      bpm = point.bpm;
      continue;
    }
    if (point.tick > endTick) break;
    const double perTick = 60.0 / (bpm * static_cast<double>(codec::akao::kPpqn));
    seconds += static_cast<double>(point.tick - previousTick) * perTick;
    previousTick = point.tick;
    bpm = point.bpm;
  }
  const double perTick = 60.0 / (bpm * static_cast<double>(codec::akao::kPpqn));
  seconds += static_cast<double>(endTick - previousTick) * perTick;
  return seconds;
}

double secondsPerTickAt(const std::vector<TempoPoint>& map, int tick) {
  if (map.empty()) return 60.0 / (120.0 * static_cast<double>(codec::akao::kPpqn));
  double bpm = map.front().bpm;
  for (const TempoPoint& point : map) {
    if (point.tick > tick) break;
    bpm = point.bpm;
  }
  return 60.0 / (bpm * static_cast<double>(codec::akao::kPpqn));
}

// ---------------------------------------------------------------------------------------------------
// The import proper
// ---------------------------------------------------------------------------------------------------

struct NoteRecord {
  int channel = 0;
  int startTick = 0;   // model ticks
  int duration = 0;    // model ticks, at least 1
  int key = 60;        // the source key (the model's absolute key; the opcode's pitch class follows it)
  int toneIndex = -1;  // index into Vab::tones (== bank program)
  int velocity = 0;
  // THE CHANNEL STATE IN FORCE WHEN THE NOTE STARTED. A lane exists to hold a note that a monophonic
  // track cannot share, and the channel-level state around it has to travel to that lane too: these
  // snapshots are what the per-lane bake computes `A8`/`AA` from (the source's own channel state).
  int programSlot = 0;
  int expressionAtNote = 127;  // CC11 in force when the note started
  int volumeAtNote = 127;      // CC7 in force when the note started
  int panAtNote = 64;          // CC10 in force when the note started
  bool panSeenAtNote = false;
  bool closed = false;
  int lane = -1;  // index into the channel's lane vector
};

}  // namespace

// ---------------------------------------------------------------------------------------------------
// Detection (kept structural and cheap: the registry asks these before importing)
// ---------------------------------------------------------------------------------------------------

bool looksLikeSonySeqImage(std::span<const std::uint8_t> imageBytes,
                           std::uint32_t imageVma) noexcept {
  const Image image(imageBytes, imageVma);
  if (image.size() < 0x40) return false;
  // Walk every `pBAV` in the image: the sequences are small and the scan is one pass over the text.
  for (std::uint32_t offset = 0; offset + 4 <= image.size(); ++offset) {
    const std::uint32_t vma = imageVma + offset;
    const auto bytes = image.spanAt(vma, 4);
    if (bytes.size() != 4 || std::memcmp(bytes.data(), kPBav, 4) != 0) continue;
    if (!validVabHeader(image, vma)) continue;
    // FF5 PSX: the 12-byte pack descriptor immediately before the VAB names the SEQ offset.
    if (vma >= imageVma + 12 && image.u32(vma - 12) == 2 && image.u32(vma - 8) == 0x0C) {
      const std::uint32_t seqOff = image.u32(vma - 4);
      if (seqOff >= 12 && validSeqHeader(image, vma - 12 + seqOff)) return true;
    }
    // FF1 Origins: the song's VAB is complete and the SEQ begins exactly at vab + total_size.
    const std::uint32_t totalSize = image.u32(vma + 0x0C);
    if (totalSize >= 0x20 && totalSize < image.size() &&
        validSeqHeader(image, vma + totalSize)) {
      return true;
    }
  }
  return false;
}

std::string sonySeqGameId(std::span<const std::uint8_t> imageBytes,
                          std::uint32_t imageVma) noexcept {
  const Image image(imageBytes, imageVma);
  for (std::uint32_t offset = 0; offset + 4 <= image.size(); ++offset) {
    const std::uint32_t vma = imageVma + offset;
    const auto bytes = image.spanAt(vma, 4);
    if (bytes.size() != 4 || std::memcmp(bytes.data(), kPBav, 4) != 0) continue;
    if (!validVabHeader(image, vma)) continue;
    if (vma >= imageVma + 12 && image.u32(vma - 12) == 2 && image.u32(vma - 8) == 0x0C) {
      return "ff5psx";
    }
    const std::uint32_t totalSize = image.u32(vma + 0x0C);
    if (totalSize >= 0x20 && totalSize < image.size() &&
        validSeqHeader(image, vma + totalSize)) {
      return "ff1psx";
    }
  }
  return {};
}

// ---------------------------------------------------------------------------------------------------
// The decoder
// ---------------------------------------------------------------------------------------------------

Result<PsxImport> importSonySeq(std::span<const std::uint8_t> imageBytes, std::uint32_t imageVma,
                                const PsxImportOptions& options) {
  PsxImport out;
  if (imageBytes.empty()) {
    return Result<PsxImport>{PsxImport{}, Error{Code::TooSmall, "empty image", 0}};
  }
  const Image image(imageBytes, imageVma);
  if (image.size() < 0x40) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::TooSmall, "the image is smaller than a Sony SEQ+VAB pack", 0}};
  }
  PackLocation pack;
  if (!locatePack(image, pack)) {
    return Result<PsxImport>{
        PsxImport{},
        Error{Code::NoSequence, "no Sony SEQ+VAB pack (a pBAV whose tables or declared size land on "
                                "a pQES) in the image",
              0}};
  }
  out.game = pack.game;
  out.family = "sony-seq";

  Error error;
  Vab vab;
  if (!parseVab(image, pack.vabVma, pack.game, vab, error)) {
    return Result<PsxImport>{PsxImport{}, error};
  }
  SonySeq seq;
  if (!parseSeq(image, pack.seqVma, seq, error)) {
    return Result<PsxImport>{PsxImport{}, error};
  }
  PsxImportStats& stats = out.stats;
  const int resolution = seq.resolution > 0 ? static_cast<int>(seq.resolution) : 480;

  // ---- the source event census, as the report states it -----------------------------------------
  int sourceNoteOffs = 0;
  int sourceControls = 0;
  int sourceProgramChanges = 0;
  int sourceTempos = 0;
  int sourceBends = 0;
  for (const SeqEvent& event : seq.events) {
    switch (event.kind) {
      case SeqKind::NoteOn: break;
      case SeqKind::NoteOff: ++sourceNoteOffs; break;
      case SeqKind::Control: ++sourceControls; break;
      case SeqKind::ProgramChange: ++sourceProgramChanges; break;
      case SeqKind::Tempo: ++sourceTempos; break;
      case SeqKind::PitchBend: ++sourceBends; break;
      case SeqKind::End: break;
    }
  }

  // ---- the sample bodies and the bank ------------------------------------------------------------
  //
  // One sample spec per VAG in VAG-ID ORDER: FF5's bodies are the shared ff5.psflib block, FF1's are
  // inline after the tables (both resolved by parseVab). Copied verbatim — never decoded/re-encoded.
  //
  // THE LOOP IS THE SAMPLE'S OWN FLAG STREAM. Sony's VAG convention marks the FIRST block whose flags
  // byte (block byte 1, NOT byte 0) carries LOOP START (bit 2), which is what `findPsxLoopOffset`
  // returns; a one-shot's END block without a loop start yields no loop. The shared helper's other
  // caller (the TOSE SNTp path) instead passes an explicit `loopOffset` measured from its engine, so
  // the two are not interchangeable — `loops = true` here means "expect a loop and find it in the
  // flags", not "this sample loops" (see psx_common.h / psx_common.cpp, docs/100 §1.6, docs/102 §3.3).
  std::vector<PsxSampleSpec> samples;
  samples.reserve(vab.vagSizes.size());
  {
    std::uint32_t cursor = vab.sampleDataVma - image.baseVma();
    for (std::size_t i = 0; i < vab.vagSizes.size(); ++i) {
      PsxSampleSpec spec;
      spec.imageOffset = cursor;
      spec.bytes = vab.vagSizes[i];
      spec.loops = true;   // the loop comes from the ADPCM block flags (findPsxLoopOffset)
      spec.loopOffset = 0;
      spec.sourceIndex = static_cast<int>(i) + 1;
      samples.push_back(spec);
      cursor += vab.vagSizes[i];
    }
  }

  // One articulation per TONE RECORD (the FF7 model's instrument granularity): the art carries the
  // tone's own sample, unity key, fine tune and the raw PSX ADSR words, which the bank stores verbatim.
  std::vector<PsxArtSpec> arts;
  arts.reserve(vab.tones.size());
  int badToneSamples = 0;
  for (const VabTone& tone : vab.tones) {
    PsxArtSpec art;
    int sampleIndex = tone.vag - 1;
    if (sampleIndex < 0 || sampleIndex >= static_cast<int>(samples.size())) {
      sampleIndex = std::clamp(sampleIndex, 0, static_cast<int>(samples.size()) - 1);
      ++badToneSamples;
    }
    art.sampleIndex = sampleIndex;
    art.adsr1 = tone.adsr1;
    art.adsr2 = tone.adsr2;
    art.unityKey = tone.center;
    art.fineTuneCents = shiftCents(tone.shift);
    art.label = "VAB p" + std::to_string(tone.programSlot) + " t" + std::to_string(tone.toneSlot) +
                " (VAG " + std::to_string(tone.vag) + ")";
    arts.push_back(std::move(art));
  }
  if (arts.empty()) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::CorruptHeader, "the VAB defines no tone record to build a bank from",
                           pack.vabVma}};
  }
  {
    PsxBankBuild build = buildPsxBank(image, samples, arts);
    out.bank = std::move(build.bank);
    out.samples = std::move(build.origins);
    stats.programs = static_cast<int>(out.bank.articulations.size());
    stats.samples = static_cast<int>(out.samples.size());
    stats.sampleBytes = static_cast<int>(out.bank.samples.size());
  }
  out.hasBank = true;
  {
    const bool ff5 = pack.game == "ff5psx";
    out.bankLabel = "Sony SEQ+VAB (" + pack.game + "): VAB v" + std::to_string(vab.version) + ", " +
                    std::to_string(vab.programs.size()) + " program(s), " +
                    std::to_string(vab.tones.size()) + " tone record(s), " +
                    std::to_string(vab.vagSizes.size()) + " VAG(s), " +
                    std::to_string(stats.sampleBytes) + " byte(s)" +
                    (ff5 ? " from the shared ff5.psflib bank at 0x80120000" : " inline after the VAB tables");
  }

  // ---- which channels carry music, and the overlap lanes they become ------------------------------
  //
  // THE MODEL'S TRACK IS MONOPHONIC, THE SOURCE'S CHANNEL IS NOT. The Sony SEQ driver allocates SPU
  // voices, so one channel can sound several notes at once (docs/100 §2.6 measures 10.33% of FF5
  // note-ons starting while a note is already sounding; FF1 Origins is 37% under the same definition,
  // and one FF1 document peaks at six simultaneous notes on a single channel). FF7-shaped model tracks
  // carry one voice, and the FF9 writer's target tracks are monophonic too, so two overlapping notes
  // kept on ONE track cannot both survive an export — the second replaces the first. Each used channel
  // is therefore split into LANES by a greedy interval assignment:
  //
  //     a note joins the FIRST lane whose previous note ends at or before the note's start;
  //     if no lane is free at that tick, a new lane is created.
  //
  // Every lane becomes one model track. The order is deterministic: CHANNEL ASCENDING, then LANE INDEX
  // ASCENDING (a lane's index is the order the greedy assignment created it, so the same input always
  // produces the same track list).
  //
  // WHEN THE LANE TOTAL EXCEEDS THE TARGET'S TRACK CEILING (`PsxImportOptions::maxModelTracks`, 32 for
  // the app's FF9 target) the lanes are PACKED onto shared tracks instead of being dropped: the lanes
  // are visited by first-note tick and each joins the first track whose previous lane ends at or before
  // its first note, otherwise a new track is opened. Lanes only share a track when their notes do not
  // overlap in time, so every track stays monophonic and NO NOTE IS LOST. (Measured: FF5 never needs
  // this — widest song 20 lanes. FF1's widest document needs 42 lanes but only 17 voices at once, so the
  // packing fits it comfortably.) At every lane handoff the track state is reset, because the next
  // lane's channel state must not inherit the previous one's.
  //
  // CHANNEL-LEVEL STATE IS BAKED AT EACH NOTE (docs/104 §4.4's bake): program (`A1`), volume (`A3`,
  // CC7²), expression (`A8`, velocity² × tone × program × master × CC11), pan (`AA`, the squared source
  // split), reverb routing (`C2`/`C3`) and the pitch-bend gestures all come from the state snapshot the
  // note was created with. That is what makes a lane self-contained, and therefore mergeable.
  // GLOBAL events (the header tempo and every `FF 51`) are written ONCE, on the first track.
  std::array<bool, kSonyChannels> channelUsed{};
  int sourceTracks = 0;
  for (const SeqEvent& event : seq.events) {
    if (event.kind == SeqKind::Tempo || event.kind == SeqKind::End) continue;
    const int channel = event.channel;
    if (channel < 0 || channel >= kSonyChannels) continue;
    if (!channelUsed[static_cast<std::size_t>(channel)]) {
      channelUsed[static_cast<std::size_t>(channel)] = true;
      ++sourceTracks;
    }
  }
  if (sourceTracks == 0) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::EventLimit, "the sequence carries no channel events to convert", 0}};
  }
  const int maxTracks = std::clamp(options.maxModelTracks, 1, codec::akao::kMaxModelTracks);

  // ---- per-channel source state ------------------------------------------------------------------
  std::array<int, kSonyChannels> channelProgram{};
  channelProgram.fill(0);  // libsnd's channel state starts on VAB program 0
  std::array<int, kSonyChannels> channelExpression{};
  channelExpression.fill(127);
  std::array<int, kSonyChannels> channelVolume{};
  channelVolume.fill(127);
  std::array<int, kSonyChannels> channelPan{};
  channelPan.fill(64);
  std::array<bool, kSonyChannels> channelPanSeen{};
  channelPanSeen.fill(false);

  // ---- the loop marks (docs/100 §2.9, docs/104 §4.6) ---------------------------------------------
  struct LoopMark {
    bool present = false;
    int startTick = 0;  // model ticks
    int endTick = 0;
    int count = 0;  // CC6 value, 127 = continuous
    bool continuous = false;
  };
  LoopMark loop;
  int loopStarts = 0;
  int loopEnds = 0;
  int unpairedLoopMarks = 0;
  int loopCountValue = -1;
  {
    bool haveStart = false;
    for (const SeqEvent& event : seq.events) {
      if (event.kind != SeqKind::Control || event.control != 99) continue;
      if (event.value == 20) {
        ++loopStarts;
        if (!haveStart) {
          loop.startTick = toModelTick(event.tick, resolution);
          haveStart = true;
        } else {
          ++unpairedLoopMarks;
        }
      } else if (event.value == 30) {
        ++loopEnds;
        if (haveStart && !loop.present) {
          loop.endTick = toModelTick(event.tick, resolution);
          loop.present = loop.endTick > loop.startTick;
        } else {
          ++unpairedLoopMarks;
        }
      }
    }
    for (const SeqEvent& event : seq.events) {
      if (event.kind == SeqKind::Control && event.control == 6) {
        loopCountValue = event.value;
        break;
      }
    }
    loop.count = loopCountValue >= 0 ? loopCountValue : 127;
    loop.continuous = loop.count == 127;
    if (loop.present) ++stats.loops;
  }

  // ---- the analysis walk: notes with their channel-state snapshots, tempo and bend capture ------
  //
  // No track events are written here. The walk records WHAT the source played (notes with their spans
  // and the state in force around them) so the lane assignment can decide which model track each note
  // belongs to; the per-track emission below writes the events, once per lane.
  std::vector<NoteRecord> notes;
  notes.reserve(seq.events.size() / 2 + 1);
  struct BendRecord {
    int tick = 0;  // model ticks
    int value = 0x2000;
  };
  std::array<std::vector<BendRecord>, kSonyChannels> channelBends;
  // The channel-level level/pan events, replicated onto every track that carries notes of that channel:
  // the first note's bake already carries the state AT its onset, and these keep a mid-note CC7/CC10
  // change in force where the source applied it.
  enum class ChannelControlKind : std::uint8_t { Volume, Pan };
  struct ChannelControlEvent {
    int tick = 0;  // model ticks
    ChannelControlKind kind = ChannelControlKind::Volume;
    int operand = 127;  // 0xA3 / 0xAA operand, already through the squared law
  };
  std::array<std::vector<ChannelControlEvent>, kSonyChannels> channelControls;
  std::vector<std::pair<int, std::uint16_t>> tempoEvents;  // (model tick, period)
  std::array<std::map<int, std::size_t>, kSonyChannels> pending;  // key -> index into `notes`
  int retriggers = 0;
  int overlaps = 0;
  int unmatchedOffs = 0;
  int hangingNotes = 0;
  int toneMisses = 0;
  int invalidProgramNotes = 0;
  int droppedControlEvents = 0;
  int ignoredControls = 0;
  int foldedExpressionControls = 0;
  int tempoClamped = 0;
  int sourceNoteOns = 0;

  // The tone of a program that contains the key, or a deterministic nearest-tone fallback (the source
  // would select nothing and stay silent; the conversion keeps the note and reports it).
  auto resolveTone = [&](int programSlot, int key, bool& missed) -> int {
    missed = false;
    const VabProgram* program = nullptr;
    for (const VabProgram& candidate : vab.programs) {
      if (candidate.slot == programSlot) {
        program = &candidate;
        break;
      }
    }
    const auto match = [&](const VabProgram& p, int noteKey) -> int {
      for (const int toneIndex : p.toneIndices) {
        const VabTone& tone = vab.tones[static_cast<std::size_t>(toneIndex)];
        if (noteKey >= tone.keyLow && noteKey <= tone.keyHigh) return toneIndex;
      }
      return -1;
    };
    if (program != nullptr && !program->toneIndices.empty()) {
      const int found = match(*program, key);
      if (found >= 0) return found;
      // No range contains the key: pick the tone whose range is closest.
      int best = program->toneIndices.front();
      int bestDistance = 0x7FFFFFFF;
      for (const int toneIndex : program->toneIndices) {
        const VabTone& tone = vab.tones[static_cast<std::size_t>(toneIndex)];
        const int distance = key < tone.keyLow ? tone.keyLow - key
                                              : (key > tone.keyHigh ? key - tone.keyHigh : 0);
        if (distance < bestDistance) {
          bestDistance = distance;
          best = toneIndex;
        }
      }
      missed = true;
      return best;
    }
    // The program is not a valid VAB slot (a "no instrument" sentinel or a stale program change): use
    // the first tone of the first defined program so the note still sounds, and report it.
    missed = true;
    return vab.tones.front().artIndex;
  };
  const auto programVolumeFor = [&vab](int slot) -> int {
    for (const VabProgram& program : vab.programs) {
      if (program.slot == slot) return program.mvol;
    }
    return 127;
  };
  const auto programDefined = [&vab](int slot) -> bool {
    for (const VabProgram& program : vab.programs) {
      if (program.slot == slot) return true;
    }
    return false;
  };

  for (const SeqEvent& event : seq.events) {
    const int channel = static_cast<int>(event.channel);
    const int modelTick = toModelTick(event.tick, resolution);
    switch (event.kind) {
      case SeqKind::NoteOn: {
        ++sourceNoteOns;
        // The docs census counts a note-on while any note is already sounding on the channel (including
        // a same-key re-trigger): 6,590 over the FF5 corpus (docs/100 §2.6, §2.10).
        if (!pending[static_cast<std::size_t>(channel)].empty()) ++overlaps;
        // A re-trigger closes the note already sounding on this key at the new note's tick: the source
        // driver re-keys the same voice, and a lane holds one voice at a time, so the older note ends
        // here (and its lane is free again at this tick).
        auto& active = pending[static_cast<std::size_t>(channel)];
        const auto existing = active.find(event.key);
        if (existing != active.end()) {
          NoteRecord& prior = notes[existing->second];
          if (!prior.closed) {
            prior.duration = std::max(modelTick - prior.startTick, 1);
            prior.closed = true;
          }
          active.erase(existing);
          ++retriggers;
        }
        bool missed = false;
        const int toneIndex =
            resolveTone(channelProgram[static_cast<std::size_t>(channel)], event.key, missed);
        if (missed) ++toneMisses;
        if (!programDefined(channelProgram[static_cast<std::size_t>(channel)])) ++invalidProgramNotes;
        NoteRecord record;
        record.channel = channel;
        record.startTick = modelTick;
        record.duration = 1;  // filled on close
        record.key = event.key;
        record.toneIndex = toneIndex;
        record.velocity = event.velocity;
        record.programSlot = channelProgram[static_cast<std::size_t>(channel)];
        record.expressionAtNote = channelExpression[static_cast<std::size_t>(channel)];
        record.volumeAtNote = channelVolume[static_cast<std::size_t>(channel)];
        record.panAtNote = channelPan[static_cast<std::size_t>(channel)];
        record.panSeenAtNote = channelPanSeen[static_cast<std::size_t>(channel)];
        active[event.key] = notes.size();
        notes.push_back(record);
        break;
      }
      case SeqKind::NoteOff: {
        auto& active = pending[static_cast<std::size_t>(channel)];
        const auto existing = active.find(event.key);
        if (existing == active.end()) {
          ++unmatchedOffs;
          break;
        }
        NoteRecord& record = notes[existing->second];
        if (!record.closed) {
          record.duration = std::max(modelTick - record.startTick, 1);
          record.closed = true;
        }
        active.erase(existing);
        break;
      }
      case SeqKind::Control: {
        switch (event.control) {
          case 7:  // channel volume, gain (cc/127)²
            channelVolume[static_cast<std::size_t>(channel)] = event.value;
            channelControls[static_cast<std::size_t>(channel)].push_back(
                ChannelControlEvent{modelTick, ChannelControlKind::Volume,
                                    squaredVolumeOperand(event.value)});
            break;
          case 10:  // pan, squared L/R split with a hard centre
            channelPan[static_cast<std::size_t>(channel)] = event.value;
            channelPanSeen[static_cast<std::size_t>(channel)] = true;
            channelControls[static_cast<std::size_t>(channel)].push_back(
                ChannelControlEvent{modelTick, ChannelControlKind::Pan,
                                    squaredPanOperand(event.value)});
            break;
          case 11:  // expression: the source's channel expression multiplies the note velocity
            channelExpression[static_cast<std::size_t>(channel)] = event.value;
            ++foldedExpressionControls;
            break;
          case 99:  // the loop protocol's marker: consumed by the song-level loop, not a lane
          case 6:   // the loop count
            ++ignoredControls;
            break;
          case 0:  // VAB bank switch; the corpus only selects the current bank (value 0)
            ++ignoredControls;
            break;
          default:
            ++droppedControlEvents;
            break;
        }
        break;
      }
      case SeqKind::ProgramChange:
        channelProgram[static_cast<std::size_t>(channel)] = event.program;
        break;
      case SeqKind::PitchBend:
        channelBends[static_cast<std::size_t>(channel)].push_back(BendRecord{modelTick, event.bend});
        break;
      case SeqKind::Tempo: {
        bool clamped = false;
        const std::uint16_t period = tempoPeriodForUs(event.tempoUs, clamped);
        if (clamped) ++tempoClamped;
        tempoEvents.emplace_back(modelTick, period);
        break;
      }
      case SeqKind::End:
        break;
    }
    if (event.kind == SeqKind::End) break;
  }

  // Notes still sounding at FF 2F are closed at the sequence's own end tick.
  const int sequenceEndTick = toModelTick(seq.events.back().tick, resolution);
  for (NoteRecord& record : notes) {
    if (!record.closed) {
      record.duration = std::max(sequenceEndTick - record.startTick, 1);
      record.closed = true;
      ++hangingNotes;
    }
  }
  stats.sourceEvents = static_cast<int>(seq.events.size());

  // ---- overlap lanes: greedy interval assignment, then the deterministic channel/lane order ------
  struct Lane {
    int channel = 0;
    std::vector<std::size_t> noteIndices;
    int firstStartTick = 0;  // first note's start (model ticks)
    int lastEndTick = -1;    // the end of the last note assigned to this lane (model ticks)
  };
  std::array<std::vector<Lane>, kSonyChannels> channelLanes;
  for (std::size_t i = 0; i < notes.size(); ++i) {
    const NoteRecord& note = notes[i];
    std::vector<Lane>& lanes = channelLanes[static_cast<std::size_t>(note.channel)];
    int chosen = -1;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
      // "ends at or before this note's start": two notes that touch exactly may share a lane, because
      // the model and the driver both key the next note on at the previous note's release frame.
      if (lanes[lane].lastEndTick <= note.startTick) {
        chosen = static_cast<int>(lane);
        break;
      }
    }
    if (chosen < 0) {
      Lane lane;
      lane.channel = note.channel;
      chosen = static_cast<int>(lanes.size());
      lanes.push_back(std::move(lane));
    }
    Lane& lane = lanes[static_cast<std::size_t>(chosen)];
    if (lane.noteIndices.empty()) lane.firstStartTick = note.startTick;
    lane.noteIndices.push_back(i);
    lane.lastEndTick = std::max(lane.lastEndTick, note.startTick + note.duration);
    notes[i].lane = chosen;
  }

  // The deterministic lane list: channel ascending, lane index ascending.
  struct LaneRef {
    int channel = 0;
    int lane = 0;
    int track = -1;  // the model track this lane is written to; -1 only if the lane had to be dropped
  };
  std::vector<LaneRef> laneOrder;
  for (int channel = 0; channel < kSonyChannels; ++channel) {
    const std::vector<Lane>& lanes = channelLanes[static_cast<std::size_t>(channel)];
    for (int lane = 0; lane < static_cast<int>(lanes.size()); ++lane) {
      laneOrder.push_back(LaneRef{channel, lane, -1});
    }
  }
  const int totalLanes = static_cast<int>(laneOrder.size());
  if (totalLanes == 0) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::EventLimit, "the sequence carries no note-on event to convert", 0}};
  }
  int channelLaneCount = 0;  // channels that own at least one lane
  for (const std::vector<Lane>& lanes : channelLanes) {
    if (!lanes.empty()) ++channelLaneCount;
  }

  // ---- the model's tracks: lanes 1:1 when they fit, else note-level non-overlap packing ----------
  //
  // A TRACK IS A LIST OF NOTES (monophonic by construction). In the ordinary case each channel lane is
  // its own track, in the deterministic channel/lane order built above. When the lane total exceeds the
  // target's track ceiling, the lanes are not dropped: the notes are packed onto tracks directly by the
  // same greedy interval rule the lanes used, over ALL channels together. That is optimal for interval
  // graphs, so the track count falls to the song's widest SIMULTANEOUS note count (FF1's widest document
  // has 42 lanes but only 30 voices at once), and no note is lost. Only songs that exceed the ceiling
  // ever mix channels on one track; every other song keeps channel-per-track, exactly as built.
  std::vector<std::vector<std::size_t>> trackNotes;
  int droppedNotes = 0;
  if (totalLanes <= maxTracks) {
    trackNotes.reserve(static_cast<std::size_t>(totalLanes));
    for (int i = 0; i < totalLanes; ++i) {
      const LaneRef& ref = laneOrder[static_cast<std::size_t>(i)];
      const Lane& lane =
          channelLanes[static_cast<std::size_t>(ref.channel)][static_cast<std::size_t>(ref.lane)];
      trackNotes.push_back(lane.noteIndices);
    }
  } else {
    // Global greedy interval packing: visit notes by start tick and give each the first track whose
    // previous note ends at or before this note's start (equality shares a track: the target keys the
    // next note on at the last note's release frame).
    std::vector<int> order(notes.size(), 0);
    for (std::size_t i = 0; i < notes.size(); ++i) order[i] = static_cast<int>(i);
    std::stable_sort(order.begin(), order.end(), [&notes](int a, int b) {
      if (notes[static_cast<std::size_t>(a)].startTick != notes[static_cast<std::size_t>(b)].startTick) {
        return notes[static_cast<std::size_t>(a)].startTick < notes[static_cast<std::size_t>(b)].startTick;
      }
      return a < b;
    });
    std::vector<int> trackEnd(static_cast<std::size_t>(maxTracks), -1);
    for (const int noteIndex : order) {
      const NoteRecord& note = notes[static_cast<std::size_t>(noteIndex)];
      int chosen = -1;
      for (int track = 0; track < static_cast<int>(trackNotes.size()); ++track) {
        if (trackEnd[static_cast<std::size_t>(track)] <= note.startTick) {
          chosen = track;
          break;
        }
      }
      if (chosen < 0 && static_cast<int>(trackNotes.size()) < maxTracks) {
        chosen = static_cast<int>(trackNotes.size());
        trackNotes.emplace_back();
      }
      if (chosen < 0) {
        ++droppedNotes;
        continue;
      }
      trackNotes[static_cast<std::size_t>(chosen)].push_back(static_cast<std::size_t>(noteIndex));
      trackEnd[static_cast<std::size_t>(chosen)] =
          std::max(trackEnd[static_cast<std::size_t>(chosen)], note.startTick + note.duration);
    }
  }
  const int trackCount = static_cast<int>(trackNotes.size());
  if (trackCount == 0) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::EventLimit, "the sequence produced no model track", 0}};
  }
  stats.sourceTracks = sourceTracks;
  stats.mergedLanes = totalLanes;
  stats.mergedTracks = std::max(0, totalLanes - trackCount);  // lanes that share a model track
  stats.mergeFailed = droppedNotes > 0;
  stats.droppedTracks = droppedNotes;
  stats.droppedEvents += droppedNotes;

  // ---- pitch bend: classify per sounding note ONCE per channel -----------------------------------
  //
  // A bend is CHANNEL state in the source driver: it moves every voice sounding on the channel. The
  // classification therefore runs on the channel's whole note set (lanes do not change the intervals);
  // each lane then receives the gestures that fall inside its own time window below (a lane's
  // concurrent notes are exactly the source voices a bend would move).
  std::array<std::vector<Event>, kSonyChannels> channelBendEvents;
  BendCounts bendCounts;
  for (const std::vector<BendRecord>& bends : channelBends) {
    bendCounts.total += static_cast<int>(bends.size());
  }
  if (bendCounts.total > 0) {
    const std::vector<TempoPoint> tempoMap = buildTempoMap(seq, resolution, tempoClamped);
    std::array<std::vector<std::size_t>, kSonyChannels> notesOfChannel;
    for (std::size_t i = 0; i < notes.size(); ++i) {
      notesOfChannel[static_cast<std::size_t>(notes[i].channel)].push_back(i);
    }
    for (auto& list : notesOfChannel) {
      std::stable_sort(list.begin(), list.end(), [&notes](std::size_t a, std::size_t b) {
        return notes[a].startTick < notes[b].startTick;
      });
    }
    std::map<std::size_t, std::vector<BendPoint>> perNote;
    for (int channel = 0; channel < kSonyChannels; ++channel) {
      const auto& list = notesOfChannel[static_cast<std::size_t>(channel)];
      for (const BendRecord& bend : channelBends[static_cast<std::size_t>(channel)]) {
        std::size_t sounding = static_cast<std::size_t>(-1);
        // The most recent note whose span contains the tick. With overlap lanes several notes may be
        // sounding; the gesture is shared by the lane windows below, so attributing it to the newest
        // key-on (the model's own "the last key-on owns the voice" rule) is enough here.
        for (auto it = list.rbegin(); it != list.rend(); ++it) {
          const NoteRecord& candidate = notes[*it];
          if (candidate.startTick > bend.tick) continue;
          if (bend.tick >= candidate.startTick && bend.tick < candidate.startTick + candidate.duration) {
            sounding = *it;
            break;
          }
        }
        if (sounding == static_cast<std::size_t>(-1)) {
          ++bendCounts.inaudible;
          continue;
        }
        const NoteRecord& note = notes[sounding];
        const VabTone& tone = vab.tones[static_cast<std::size_t>(note.toneIndex)];
        if (tone.pbmin == 0 && tone.pbmax == 0) {
          ++bendCounts.inaudible;
          continue;
        }
        const double value = static_cast<double>(bend.value) - 8192.0;
        if (std::abs(value) < 0.5) {
          ++bendCounts.inaudible;
          continue;
        }
        const double range =
            value > 0.0 ? static_cast<double>(tone.pbmax) : static_cast<double>(tone.pbmin);
        const double cents = value / 8192.0 * range * 100.0;
        perNote[sounding].push_back(BendPoint{bend.tick, cents});
      }
    }

    for (auto& [noteIndex, points] : perNote) {
      const NoteRecord& note = notes[noteIndex];
      std::vector<Event>& events = channelBendEvents[static_cast<std::size_t>(note.channel)];
      const int noteEnd = note.startTick + note.duration;
      std::stable_sort(points.begin(), points.end(),
                       [](const BendPoint& a, const BendPoint& b) { return a.tick < b.tick; });
      double minimum = 1e9;
      double maximum = -1e9;
      for (const BendPoint& point : points) {
        minimum = std::min(minimum, point.cents);
        maximum = std::max(maximum, point.cents);
      }
      const double amplitude = (maximum - minimum) * 0.5;
      // Periodic run: at least three samples, one direction change and a real swing. FF5's common bend
      // gesture is a fine ±5-cent square wave sampled five times inside a note, which is exactly what a
      // B4/B5 LFO should carry — dropping it for want of a sixth sample would lose the corpus's most
      // common modulation.
      int directionChanges = 0;
      int previousDirection = 0;
      for (std::size_t i = 1; i < points.size(); ++i) {
        const double delta = points[i].cents - points[i - 1].cents;
        const int direction = delta > 1e-9 ? 1 : (delta < -1e-9 ? -1 : 0);
        if (direction != 0 && previousDirection != 0 && direction != previousDirection) {
          ++directionChanges;
        }
        if (direction != 0) previousDirection = direction;
      }
      const bool periodic = points.size() >= 3 && directionChanges >= 1 && amplitude >= 2.0;
      if (periodic) {
        // The swing's period: the mean gap between alternating extrema, doubled.
        std::vector<int> extremaTicks;
        for (std::size_t i = 1; i + 1 < points.size(); ++i) {
          const bool peak = points[i].cents >= points[i - 1].cents && points[i].cents >= points[i + 1].cents;
          const bool trough = points[i].cents <= points[i - 1].cents && points[i].cents <= points[i + 1].cents;
          if (peak || trough) extremaTicks.push_back(points[i].tick);
        }
        double halfPeriodTicks = 0.0;
        if (extremaTicks.size() >= 2) {
          halfPeriodTicks = static_cast<double>(extremaTicks.back() - extremaTicks.front()) /
                            static_cast<double>(extremaTicks.size() - 1);
        }
        if (halfPeriodTicks <= 0.0) {
          halfPeriodTicks = static_cast<double>(std::max(note.duration, 1)) / 2.0;
        }
        const double cycleSeconds = 2.0 * halfPeriodTicks * secondsPerTickAt(tempoMap, note.startTick);
        const double hz = cycleSeconds > 0.0 ? 1.0 / cycleSeconds : 5.0;
        const int rateOperand = vibratoRateOperand(hz);
        const int depthOperand = vibratoDepthOperand(amplitude);
        Event arm;
        arm.tick = note.startTick;
        arm.opcode = 0xB4;
        arm.category = Category::Control;
        arm.mnemonic = "Vibrato";
        arm.operandBytes = 3;
        arm.raw[0] = 0;  // delay ticks
        arm.raw[1] = static_cast<std::uint8_t>(rateOperand & 0x7F);
        arm.raw[2] = 6;  // the standard vibrato wave form
        arm.operand = rateOperand;
        events.push_back(arm);
        Event depth;
        depth.tick = note.startTick;
        depth.opcode = 0xB5;
        depth.category = Category::Control;
        depth.mnemonic = "VibratoDepth";
        depth.operandBytes = 1;
        depth.raw[0] = static_cast<std::uint8_t>(depthOperand & 0xFF);
        depth.operand = depthOperand;
        events.push_back(depth);
        Event off;
        off.tick = std::max(noteEnd, note.startTick + 1);
        off.opcode = 0xB6;
        off.category = Category::Control;
        off.mnemonic = "VibratoOff";
        off.operandBytes = 0;
        events.push_back(off);
        bendCounts.vibrato += static_cast<int>(points.size());
        ++bendCounts.vibratoRuns;
        bendCounts.b4Events += 2;
        continue;
      }
      // Non-periodic: a chain of A4 slides, one per whole semitone crossed. Everything that never
      // reaches a whole semitone is counted as dropped (the model's slide operand is in semitones).
      ++bendCounts.slideRuns;
      int emittedSemitones = 0;
      for (std::size_t i = 0; i < points.size(); ++i) {
        const int target = std::clamp(static_cast<int>(std::lround(points[i].cents / 100.0)), -24, 24);
        if (target == emittedSemitones) {
          ++bendCounts.dropped;
          continue;
        }
        const int nextTick =
            i + 1 < points.size() ? points[i + 1].tick : std::max(noteEnd, points[i].tick + 1);
        const int length = std::clamp(nextTick - points[i].tick, 1, 255);
        Event slide;
        slide.tick = points[i].tick;
        slide.opcode = 0xA4;
        slide.category = Category::Control;
        slide.mnemonic = "PitchSlide";
        slide.operandBytes = 2;
        slide.raw[0] = static_cast<std::uint8_t>(length & 0xFF);
        slide.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
            std::clamp(target - emittedSemitones, -127, 127)));
        slide.operand = length;
        events.push_back(slide);
        ++bendCounts.a4Events;
        emittedSemitones = target;
        ++bendCounts.slide;
      }
    }
  }
  stats.droppedEvents += bendCounts.dropped;

  // ---- per-track emission: each note with its baked state, then the channel's bend gestures ------
  //
  // Every state byte a note needs is written as an ABSOLUTE value at the note from the snapshot the note
  // was created with: `A1` tone, `A3` CC7 volume, `A8` expression, `AA` pan, `C2`/`C3` reverb. The
  // Player starts a track on 127/127/64/off, so a value equal to that is simply not written and any
  // other value is; a track may therefore carry notes from different channels and every note still gets
  // exactly the state its source channel had at its onset (this is what makes the packing above safe).
  std::vector<std::vector<Event>> trackEvents(static_cast<std::size_t>(trackCount));
  const double masterGain = static_cast<double>(std::clamp(vab.masterVolume, 0, 127)) / 127.0;
  int emittedNotes = 0;
  for (int t = 0; t < trackCount; ++t) {
    std::vector<std::size_t>& trackNoteList = trackNotes[static_cast<std::size_t>(t)];
    std::stable_sort(trackNoteList.begin(), trackNoteList.end(),
                     [&notes](std::size_t a, std::size_t b) {
                       if (notes[a].startTick != notes[b].startTick) {
                         return notes[a].startTick < notes[b].startTick;
                       }
                       return a < b;
                     });
    std::vector<Event>& events = trackEvents[static_cast<std::size_t>(t)];
    int stateExpression = 127;
    int stateVolume = 127;
    int statePan = 64;
    int stateProgram = -1;
    bool stateReverb = false;
    for (const std::size_t noteIndex : trackNoteList) {
      const NoteRecord& note = notes[noteIndex];
      const VabTone& tone = vab.tones[static_cast<std::size_t>(note.toneIndex)];
      // 0xA1: the bank program IS the tone record, so the key split travels as program changes.
      if (stateProgram != note.toneIndex) {
        events.push_back(makeControlEvent(note.startTick, 0xA1, Category::Control, "ProgramChange",
                                          note.toneIndex, 1));
        stateProgram = note.toneIndex;
        ++stats.programSwitches;
      }
      // 0xA3: CC7 channel volume, the source's gain (cc/127)².
      {
        const int volume = squaredVolumeOperand(note.volumeAtNote);
        if (stateVolume != volume) {
          events.push_back(
              makeControlEvent(note.startTick, 0xA3, Category::Control, "Volume", volume, 1));
          stateVolume = volume;
          ++stats.volumeEvents;
        }
      }
      // 0xA8: velocity² × tone volume × program volume × master volume × CC11, the source's own product
      // folded into the expression lane (docs/104 §4.4; the exact product law is [INFERRED]).
      {
        const double velocity = static_cast<double>(std::clamp<int>(note.velocity, 0, 127)) / 127.0;
        const double toneGain = static_cast<double>(std::clamp(tone.vol, 0, 127)) / 127.0;
        const double programGain =
            static_cast<double>(std::clamp(programVolumeFor(note.programSlot), 0, 127)) / 127.0;
        const double expressionGain =
            static_cast<double>(std::clamp(note.expressionAtNote, 0, 127)) / 127.0;
        const int expression = std::clamp(
            static_cast<int>(std::lround(127.0 * velocity * velocity * toneGain * programGain *
                                         masterGain * expressionGain)),
            0, 127);
        if (stateExpression != expression) {
          events.push_back(makeControlEvent(note.startTick, 0xA8, Category::Control, "Expression",
                                            expression, 1));
          stateExpression = expression;
          ++stats.expressionEvents;
        }
      }
      // 0xAA: pan. A CC10 on the channel wins (it is the channel's pan); otherwise the tone's own pan is
      // used. The source splits L/R squared and the Player's law is linear, hence the conversion.
      {
        const int panValue = note.panSeenAtNote ? squaredPanOperand(note.panAtNote)
                                                : squaredPanOperand(tone.pan);
        if (statePan != panValue) {
          events.push_back(
              makeControlEvent(note.startTick, 0xAA, Category::Control, "Pan", panValue, 1));
          statePan = panValue;
          ++stats.panEvents;
        }
      }
      // 0xC2/0xC3: the per-tone reverb flag (mode bit 2). The source has no depth, only routing.
      {
        const bool reverb = (tone.mode & 0x04) != 0;
        if (stateReverb != reverb) {
          events.push_back(makeControlEvent(note.startTick, reverb ? 0xC2 : 0xC3,
                                            Category::Control, reverb ? "ReverbOn" : "ReverbOff", 0,
                                            0));
          stateReverb = reverb;
          ++stats.reverbEvents;
        }
      }
      Event noteEvent;
      noteEvent.tick = note.startTick;
      // The key and duration are the model's ground truth; the opcode byte carries the key's pitch class
      // and the closest delta-table entry at or below the sounding span (the FF8 rule).
      noteEvent.key = std::clamp<int>(note.key, 0, 127);
      noteEvent.opcode = noteOpcodeFor(noteEvent.key, note.duration);
      noteEvent.category = Category::Note;
      noteEvent.mnemonic = "Note";
      noteEvent.duration = note.duration;
      noteEvent.deltaTime = note.duration;
      noteEvent.operandBytes = 0;
      events.push_back(std::move(noteEvent));
      ++emittedNotes;
    }
    // The pitch-bend gestures of every channel this track carries, windowed to that channel's own notes
    // here: in the source a bend moves all voices of its channel, so a track that happens to carry
    // several channels' notes sequentially gets each channel's gestures only over that channel's span.
    std::array<int, kSonyChannels> firstTick{};
    std::array<int, kSonyChannels> lastTick{};
    firstTick.fill(0x7FFFFFFF);
    lastTick.fill(-1);
    for (const std::size_t noteIndex : trackNoteList) {
      const NoteRecord& note = notes[noteIndex];
      firstTick[static_cast<std::size_t>(note.channel)] =
          std::min(firstTick[static_cast<std::size_t>(note.channel)], note.startTick);
      lastTick[static_cast<std::size_t>(note.channel)] =
          std::max(lastTick[static_cast<std::size_t>(note.channel)], note.startTick + note.duration);
    }
    for (int channel = 0; channel < kSonyChannels; ++channel) {
      if (lastTick[static_cast<std::size_t>(channel)] < 0) continue;
      // The channel's own CC7/CC10 events inside this track's span for that channel: the first note's
      // bake set the value at its onset, so only changes AFTER that onset are (re)emitted here. That is
      // what makes a mid-note volume/pan change survive on every track carrying the channel, which is
      // requirement (2) of the overlap-lane contract.
      for (const ChannelControlEvent& control :
           channelControls[static_cast<std::size_t>(channel)]) {
        if (control.tick <= firstTick[static_cast<std::size_t>(channel)] ||
            control.tick > lastTick[static_cast<std::size_t>(channel)]) {
          continue;
        }
        if (control.kind == ChannelControlKind::Volume) {
          events.push_back(makeControlEvent(control.tick, 0xA3, Category::Control, "Volume",
                                            control.operand, 1));
          ++stats.volumeEvents;
        } else {
          events.push_back(makeControlEvent(control.tick, 0xAA, Category::Control, "Pan",
                                            control.operand, 1));
          ++stats.panEvents;
        }
      }
      for (const Event& bendEvent : channelBendEvents[static_cast<std::size_t>(channel)]) {
        if (bendEvent.tick < firstTick[static_cast<std::size_t>(channel)] ||
            bendEvent.tick > lastTick[static_cast<std::size_t>(channel)] + 1) {
          continue;
        }
        events.push_back(bendEvent);
      }
    }
  }
  stats.notes = emittedNotes;

  // ---- the header tempo at tick 0, and every FF 51 at its own tick, ONCE on the first track ------
  if (trackCount > 0) {
    bool clamped = false;
    const std::uint16_t period = tempoPeriodForUs(seq.tempoUs, clamped);
    if (clamped) ++tempoClamped;
    std::vector<Event>& tempoTrack = trackEvents.front();
    tempoTrack.push_back(makeControlEvent(0, 0xE8, Category::Tempo, "Tempo",
                                          static_cast<int>(period), 2));
    ++stats.tempoEvents;
    for (const auto& [tick, tempoPeriod] : tempoEvents) {
      tempoTrack.push_back(
          makeControlEvent(tick, 0xE8, Category::Tempo, "Tempo", static_cast<int>(tempoPeriod), 2));
      ++stats.tempoEvents;
    }
  }

  // ---- loop markers, track end and the sequence's own header -------------------------------------
  //
  // `0xC8`/`0xCA` are TIMELINE points, not per-channel events: every track gets the pair even when its
  // own music starts after the loop point or ends before it. A track whose body is empty gets the
  // markers but not the model's `loops` flag (the Player derives its loop from that flag and an empty
  // body has no range to repeat).
  int loopTracks = 0;
  int postLoopEvents = 0;
  int postLoopNotes = 0;
  for (std::size_t track = 0; track < trackEvents.size(); ++track) {
    std::vector<Event>& events = trackEvents[track];
    if (events.empty()) continue;
    std::stable_sort(events.begin(), events.end(),
                     [](const Event& a, const Event& b) { return a.tick < b.tick; });
    bool loops = false;
    std::size_t loopPoint = 0;
    std::size_t loopEnd = 0;
    if (loop.present) {
      std::size_t first = 0;
      while (first < events.size() && events[first].tick < loop.startTick) ++first;
      std::size_t after = 0;
      while (after < events.size() && events[after].tick <= loop.endTick) ++after;
      const bool bodyNonEmpty = first < events.size() && events[first].tick <= loop.endTick;
      // The marker sits AT the loop tick on every track (the body's first event may be later), so the
      // model's loop start is the source's written loop start rather than one channel's next event.
      Event start = makeControlEvent(loop.startTick, 0xC8, Category::Loop, "LoopStart", 0, 0);
      events.insert(events.begin() + static_cast<std::ptrdiff_t>(first), start);
      Event end = makeControlEvent(loop.endTick, 0xCA, Category::Loop, "LoopAgain", 0, 0);
      events.insert(events.begin() + static_cast<std::ptrdiff_t>(after + 1), end);
      loops = bodyNonEmpty;
      if (bodyNonEmpty) {
        loopPoint = first + 1;  // the body's first event, after the LoopStart
        loopEnd = after + 1;    // the inserted LoopAgain
        ++loopTracks;
        for (std::size_t i = loopEnd + 1; i < events.size(); ++i) {
          ++postLoopEvents;
          if (events[i].category == Category::Note) ++postLoopNotes;
        }
      }
    }
    Event end;
    end.tick = events.empty() ? 0 : events.back().tick + 1;
    end.opcode = 0xA0;
    end.category = Category::End;
    end.mnemonic = "End";
    events.push_back(end);
    for (std::size_t i = 0; i < events.size(); ++i) events[i].offset = static_cast<std::uint32_t>(i);
    Track& modelTrack = out.sequence.tracks.emplace_back();
    modelTrack.events = std::move(events);
    modelTrack.endTick = end.tick;
    modelTrack.reachedEnd = true;
    modelTrack.loops = loops;
    modelTrack.voiceKind = VoiceKind::Melodic;
    if (loops) {
      modelTrack.loopPoint = modelTrack.events[loopPoint].offset;
      modelTrack.loopEnd = modelTrack.events[loopEnd].offset;
    }
    for (const Event& event : modelTrack.events) {
      if (event.category == Category::Note) ++out.sequence.noteCount;
    }
  }

  Sequence& sequence = out.sequence;
  stats.keptTracks = static_cast<int>(sequence.tracks.size());
  if (sequence.tracks.empty()) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::EventLimit, "the Sony SEQ produced no playable tracks", 0}};
  }
  sequence.offset = pack.seqVma - image.baseVma();
  sequence.vma = pack.seqVma;
  // The Sony SEQ header has no sequence id (only a format version), so the converted sequence takes
  // id 1: the Player reserves id 82 for its One-Winged Angel override and id 0 is "no sequence".
  sequence.id = 1;
  sequence.size = 0;
  sequence.length = 0;
  sequence.ppqn = codec::akao::kPpqn;
  sequence.driver = SourceDriver::Akao;
  // THE REVERB PRESET: the AKAO default template set, parsed from the source where a field exists.
  //
  // A Sony SEQ header carries no reverb field. FF5's rip host supplies the sony libsnd `rtype` at the
  // documented config byte (docs/100 §1.2; the shipped set has byte 1 = Room), so it is parsed and mapped
  // onto the AKAO templates; FF1 Origins has no host config in its self-contained image, so it takes the
  // AKAO default (Hall, 4). Mapping onto the AKAO template set and never leaving 0 means the model, the
  // Player and the FF9 export agree — the FF9 writer already turned a model 0 into 4 — so imported songs
  // are not dry/clicky (the user, 2026-10-20). The per-tone reverb SEND bit is baked as C2/C3 separately;
  // this is the preset that makes that routing audible.
  if (pack.game == "ff5psx" && ff5PsfHostPresent(image)) {
    sequence.reverbType = reverbTypeForSonyHost(image.u8(kFf5HostConfigVma + 1));
  } else {
    sequence.reverbType = kPsxAkaoDefaultReverbType;
  }
  sequence.trackBits = sequence.tracks.empty()
                            ? 0u
                            : (sequence.tracks.size() >= 32
                                   ? 0xFFFFFFFFu
                                   : ((std::uint32_t{1} << sequence.tracks.size()) - 1u));

  // ---- the source instrument set: one row per VAB program ---------------------------------------
  //
  // The instrument pane lists the SONG's programs, not the conversion's bank programs: each row names
  // the program slot and its key-split regions, and `regions[].art` is the bank program that plays
  // that tone. `programRow` is the reverse projection (bank program -> source program row), which is
  // what the mapping modal needs.
  out.programRow.assign(out.bank.articulations.size(), -1);
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (const VabTone& tone : vab.tones) {
    if (tone.artIndex < 0 || static_cast<std::size_t>(tone.artIndex) >= out.programRow.size()) continue;
    out.programRow[static_cast<std::size_t>(tone.artIndex)] = tone.programSlot;
    // The source tone record's own id: its program slot and slot index in the program's 16-record
    // block, which is the address the VAB table stores it at.
    out.programArtIds[static_cast<std::size_t>(tone.artIndex)] = tone.programSlot * 16 + tone.toneSlot;
  }
  out.sourceInstruments.hasInstrumentSet = true;
  out.sourceInstruments.hasDrumKit = false;
  for (const VabProgram& program : vab.programs) {
    SourceInstrument instrument;
    instrument.row = program.slot;
    instrument.label = "VAB program " + std::to_string(program.slot) + " (" +
                       std::to_string(program.toneIndices.size()) + " tone(s), master vol " +
                       std::to_string(program.mvol) + ", pan " + std::to_string(program.mpan) + ")";
    instrument.program = program.toneIndices.empty() ? -1 : program.toneIndices.front();
    for (const int toneIndex : program.toneIndices) {
      const VabTone& tone = vab.tones[static_cast<std::size_t>(toneIndex)];
      const config::InstrumentEnvelope envelope =
          config::envelopeFromComposedRegisters(tone.adsr1, tone.adsr2);
      SourceInstrumentRegion region;
      region.art = toneIndex;
      region.keyLow = tone.keyLow;
      region.keyHigh = tone.keyHigh;
      region.attack = envelope.attack;
      region.sustainRate = envelope.sustainRate;
      region.sustainMode = envelope.sustainMode;
      region.releaseRate = envelope.releaseRate;
      region.volume = tone.vol;
      instrument.regions.push_back(region);
    }
    out.instrumentRows.push_back(PsxInstrumentRow{
        program.slot, instrument.program,
        "VAB program " + std::to_string(program.slot) + " (" +
            std::to_string(program.toneIndices.size()) + " tone(s))"});
    out.sourceInstruments.instruments.push_back(std::move(instrument));
  }

  // ---- the report --------------------------------------------------------------------------------
  stats.emittedEvents = 0;
  for (const Track& track : sequence.tracks) {
    stats.emittedEvents += static_cast<int>(track.events.size());
  }
  {
    int endTick = 0;
    for (const Track& track : sequence.tracks) endTick = std::max(endTick, track.endTick);
    std::vector<TempoPoint> map;
    map.push_back(TempoPoint{0, kSourceTempoUnit / static_cast<double>(std::max<std::uint32_t>(seq.tempoUs, 1))});
    for (const auto& [tick, period] : tempoEvents) {
      map.push_back(TempoPoint{tick, static_cast<double>(period) / kFf7TempoDivisor});
    }
    std::stable_sort(map.begin(), map.end(),
                     [](const TempoPoint& a, const TempoPoint& b) { return a.tick < b.tick; });
    stats.sequenceSeconds = secondsForTicks(map, endTick);
  }

  stats.note("source census: events=" + std::to_string(seq.events.size()) + " notes=" +
             std::to_string(sourceNoteOns) + " emitted=" + std::to_string(emittedNotes) +
             " noteoffs=" + std::to_string(sourceNoteOffs) +
             " programs=" + std::to_string(sourceProgramChanges) + " controls=" +
             std::to_string(sourceControls) + " bends=" + std::to_string(sourceBends) + " tempos=" +
             std::to_string(sourceTempos) + " loops=" + std::to_string(loop.present ? 1 : 0) +
             " loopstarts=" + std::to_string(loopStarts) + " loopends=" +
             std::to_string(loopEnds));
  {
    int widestChannel = 0;
    for (const std::vector<Lane>& lanes : channelLanes) {
      widestChannel = std::max(widestChannel, static_cast<int>(lanes.size()));
    }
    const int overlapLanes = totalLanes - channelLaneCount;
    // The widest simultaneous note count, from the notes' own spans: the lane count can never be more
    // than this (interval packing), and it is the number a listener would call the source's polyphony.
    int widestSimultaneous = 0;
    {
      std::vector<std::pair<int, int>> edges;  // (tick, +1 start / -1 end)
      edges.reserve(notes.size() * 2);
      for (const NoteRecord& note : notes) {
        edges.emplace_back(note.startTick, 1);
        edges.emplace_back(note.startTick + note.duration, -1);
      }
      std::stable_sort(edges.begin(), edges.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second > b.second;  // a start at the end tick counts as sounding before the release
      });
      int active = 0;
      for (const auto& edge : edges) {
        active += edge.second;
        widestSimultaneous = std::max(widestSimultaneous, active);
      }
    }
    stats.note("overlap lanes: " + std::to_string(totalLanes) + " lane(s) over " +
               std::to_string(sourceTracks) + " channel(s) (widest channel " +
               std::to_string(widestChannel) + " lane(s), " + std::to_string(overlapLanes) +
               " lane(s) created by source note overlap, widest simultaneous " +
               std::to_string(widestSimultaneous) + " note(s)); " + std::to_string(trackCount) +
               " model track(s)");
    if (trackCount < totalLanes) {
      stats.note("consolidated " + std::to_string(totalLanes) + " lane(s) onto " +
                 std::to_string(trackCount) +
                 " track(s) by note-level non-overlap packing (the target's " +
                 std::to_string(maxTracks) + "-track ceiling); no notes lost");
    }
    if (droppedNotes > 0) {
      stats.note("dropped " + std::to_string(droppedNotes) + " note(s) that could not be placed on " +
                 std::to_string(maxTracks) + " track(s)");
    }
  }
  stats.note("bend conversion: total=" + std::to_string(bendCounts.total) + " inaudible=" +
             std::to_string(bendCounts.inaudible) + " vibrato=" + std::to_string(bendCounts.vibrato) +
             " slide=" + std::to_string(bendCounts.slide) + " dropped=" +
             std::to_string(bendCounts.dropped) + " vibrato_runs=" +
             std::to_string(bendCounts.vibratoRuns) + " slide_runs=" +
             std::to_string(bendCounts.slideRuns) + " a4=" + std::to_string(bendCounts.a4Events) +
             " b4=" + std::to_string(bendCounts.b4Events));
  stats.note("note pairing: overlaps=" + std::to_string(overlaps) + " retriggers=" +
             std::to_string(retriggers) + " unmatched_offs=" + std::to_string(unmatchedOffs) +
             " hanging=" + std::to_string(hangingNotes) + " tone_misses=" +
             std::to_string(toneMisses) + " invalid_programs=" + std::to_string(invalidProgramNotes));
  stats.droppedEvents += droppedControlEvents;
  if (droppedControlEvents > 0) {
    stats.note("dropped " + std::to_string(droppedControlEvents) +
               " control change(s) with no model lane (no expression/damper/NRPN lane in this corpus)");
  }
  if (ignoredControls > 0) {
    stats.note("consumed " + std::to_string(ignoredControls) +
               " loop/bank control change(s) at the song level (CC99/CC6 loop protocol, CC0 bank switch)");
  }
  if (foldedExpressionControls > 0) {
    stats.note("folded " + std::to_string(foldedExpressionControls) +
               " CC11 expression event(s) into the expression lane");
  }
  if (loop.present) {
    stats.note("loop: CC99=20 at tick " + std::to_string(loop.startTick) + " -> CC99=30 at tick " +
               std::to_string(loop.endTick) + " (CC6=" + std::to_string(loop.count) +
               (loop.continuous ? ", continuous" : ", counted") + "); C8/CA on all " +
               std::to_string(sequence.tracks.size()) + " lane(s), loop range on " +
               std::to_string(loopTracks) + " of them");
  } else {
    stats.note("no loop marks: the converted song ends linearly at FF 2F");
  }
  if (unpairedLoopMarks > 0) {
    stats.note("ignored " + std::to_string(unpairedLoopMarks) +
               " unpaired loop mark(s) (extra CC99=20/30 outside the first pair)");
  }
  if (postLoopEvents > 0) {
    stats.note("kept " + std::to_string(postLoopEvents) + " event(s) (" +
               std::to_string(postLoopNotes) +
               " note(s)) written after the loop end; the source's continuous loop never plays them");
  }
  if (stats.droppedTracks > 0) {
    stats.note("dropped " + std::to_string(stats.droppedTracks) + " overlap lane(s) and " +
               std::to_string(droppedNotes) + " note(s) beyond the target's " +
               std::to_string(maxTracks) + " tracks");
  }
  if (tempoClamped > 0) {
    stats.note("clamped " + std::to_string(tempoClamped) +
               " tempo event(s) into the FF7 0xE8 period range (the 1600 BPM placeholder is one of them)");
  }
  if (badToneSamples > 0) {
    stats.note("clamped " + std::to_string(badToneSamples) +
               " tone(s) whose VAG id is outside the bank (the first sample is used)");
  }
  if (pack.game == "ff5psx" && ff5PsfHostPresent(image)) {
    const std::uint8_t hostReverb = image.u8(kFf5HostConfigVma + 1);
    stats.note("ff5.psflib host reverb type byte = " + std::to_string(hostReverb) +
               " (sony libsnd rtype, docs/100 §1.2) -> AKAO reverb template " +
               std::to_string(sequence.reverbType) + " (" + psxReverbTypeName(sequence.reverbType) +
               "); the per-tone reverb send is baked as C2/C3");
  } else {
    stats.note("the source carries no reverb field (a Sony SEQ header has none and this image has no "
               "PSF host config): AKAO default reverb template " +
               std::to_string(sequence.reverbType) + " (" + psxReverbTypeName(sequence.reverbType) +
               ") applied, per-tone reverb send baked as C2/C3");
  }
  stats.note("the Sony SEQ header has no sequence id: converted id 1 (the Player reserves id 82 and "
             "treats id 0 as no sequence)");
  if (vab.declaredTones != static_cast<int>(vab.tones.size())) {
    stats.note("VAB header declares " + std::to_string(vab.declaredTones) + " tone(s) but " +
               std::to_string(vab.tones.size()) + " are defined (FF5's `ts` is stale: docs/100 §1.4)");
  }
  stats.note("converted: " + std::to_string(sequence.tracks.size()) + " track(s), " +
             std::to_string(stats.notes) + " note(s), " + std::to_string(stats.emittedEvents) +
             " emitted event(s), " + std::to_string(stats.programs) + " articulation(s) from " +
             std::to_string(vab.tones.size()) + " tone record(s)");
  stats.note("velocity², CC7² and the squared pan split baked for the model's linear lanes (docs/100 "
             "§4.2/§4.3; docs/104 §4.4); tone x program x master volume folded into the expression "
             "lane (product law [INFERRED])");
  sequence.diagnostics = stats.diagnostics;

  if (sequence.tracks.empty()) {
    return Result<PsxImport>{
        PsxImport{}, Error{Code::EventLimit, "the Sony SEQ produced no playable tracks", 0}};
  }
  return Result<PsxImport>{std::move(out), Error{}};
}

}  // namespace akseq::codec::psx
