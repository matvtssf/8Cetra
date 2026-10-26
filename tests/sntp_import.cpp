// Akao Sequencer — the TOSE "SNTp" input driver (FF6 PSX, Chrono Trigger PSX), end to end.
//
// WHAT THIS PINS (docs/102 is the format reference, docs/103 the independent census + oracle
// validation, docs/104 §3/§4 the conversion laws):
//
//   [1] Detection and refusal: empty/tiny/garbage buffers are not claimed and are refused; a
//       synthetic SNTp pack is claimed as "ff6psx" from its overlay address; a corrupt descriptor is
//       neither claimed nor imported; a CT-base pack is claimed as "ctpsx".
//   [2] The synthetic pack, field by field: the descriptor, the SNTp bank header/record/table, the
//       sequence header and track table, the conductor track skipped, the note ticks/durations/keys,
//       the baked 0xA1/0xA8/0xA3/0xC2 events, the 0xE8 tempo word, the C8/CA loop pair and the bank
//       built from the library sample body (verbatim ADPCM, ADSR from the record, the loop from the
//       sample's own flag block).
//   [2b] The MEASURED modulation conversion (0xD0..0xDA -> the model's own LFO/slide vocabulary):
//       opcode-by-opcode synthetic packs fix the exact emitted event, tick and operand bytes against
//       the laws measured through the headless PSX oracle (scratch/psxresearch/impl_sntp_lfo/):
//       vibrato 0xB4/0xB5/0xB6 (triangle shape 9 or the 30 Hz two-step square shape 1), tremolo
//       0xB8/0xB9/0xBA, auto-pan 0xAA centre + 0xBC/0xBD/0xBE, and the quadratic pitch slide as a
//       per-note key offset plus 0xA4 integer-semitone ramps. The same section renders a synthetic
//       song through the real Player and proves from the PCM that the vibrato and the slide really
//       MOVE the pitch (windowed zero-crossing fundamental).
//   [3] A malformed word (a time escape at the end of a stream) is COUNTED, not silently decoded:
//       `unknownCommands` becomes non-zero while the readable part of the song still imports.
//   [4] The whole FF6 corpus: every FFAPSX/FF6 *.psf opens, is claimed as ff6psx, and the aggregate
//       census matches docs/103 §4/§6: 85 docs, 206,649 events, 78,752 notes, 877 source tracks, 987
//       bank records, 73 songs with loops, 25,552 source rest gaps. The model must carry EVERY source
//       note (no note may be lost to the monophonic target) and no model track may keep an overlapping
//       note - overlapping notes are split onto extra lanes. The carried modulator commands are pinned
//       too (34 auto-pan, 20 vibrato, 28 tremolo, 0 pitch slide): a dropped LFO would fail the count.
//   [5] The Chrono Trigger corpus, when the real ct.psflib is beside the songs (the set does not ship
//       it; a local run can point AKSEQ_CTPSX_DIR at a staged copy): 75 docs, 141,469 events,
//       84,517 notes, 798 tracks, 762 bank records, 59 loop songs, 32,834 source rest gaps, 355
//       auto-pan and 2 vibrato commands carried, no tremolo and no pitch slide in the set.
//   [4c]/[5b] THE USER'S PSX SAMPLE NAMES join by CONTENT (docs/111 section 7): FF6 101a record 0 takes
//       the committed manifest's "organl" and CT 102 record 0 "tsax"; every named label must be one of
//       the manifest's names and the instrument-row exposure carries the same names; a synthetic body
//       that is not in the manifest keeps the `SNTp record N` placeholder (the empty-name rule).
//   [6] THE FF9 CHAIN: the converted model is encoded by the real FF9 VERSION_3_2 output driver, the
//       driver base is prepended and the document is re-imported by the project's own FF9 reader;
//       each model track's notes (key AND gate) must round-trip, in order, into the first pass of the
//       re-imported track (the V3 reader unrolls the loop the writer emitted, so only the first pass
//       is comparable).
//
// Fixture-dependent: exits 3 (CTest SKIP) when neither fixture directory is usable.
// `AKSEQ_FF6PSX_DIR` / `AKSEQ_CTPSX_DIR` environment variables override the compiled-in paths.
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/psx/psx_common.h"
#include "akseq/codec/psx/psx_sample_names.h"
#include "akseq/codec/psx/sntp_import.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/timeline_expand.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifndef AKSEQ_FF6PSX_DIR
#define AKSEQ_FF6PSX_DIR ""
#endif
#ifndef AKSEQ_CTPSX_DIR
#define AKSEQ_CTPSX_DIR ""
#endif

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::psx::importSntp;
using akseq::codec::psx::looksLikeSntpImage;
using akseq::codec::psx::PsxImport;
using akseq::codec::psx::sntpGameId;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::string envOrCompiled(const char* variable, const char* compiled) {
#if defined(_MSC_VER)
  char* buffer = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&buffer, &length, variable) == 0 && buffer != nullptr) {
    std::string value(buffer);
    std::free(buffer);
    if (!value.empty()) return value;
  }
#else
  const char* fromEnv = std::getenv(variable);
  if (fromEnv != nullptr && fromEnv[0] != '\0') return std::string(fromEnv);
#endif
  return std::string(compiled);
}

// --- [synthetic pack construction] -----------------------------------------------------------------
//
// A minimal, complete SNTp image built in memory: overlay at `imageVma` (descriptor + one-record
// bank + a two-track sequence: the one-word conductor track and one note track with two notes, one
// loop around them, a program change, a track volume and a reverb-send enable), a shared library
// bank at VMA 0x801F8000 and a 32-byte sample body at 0x80180000.
struct SyntheticPack {
  std::vector<std::uint8_t> image;
  std::uint32_t imageVma = 0;
};

void putU8(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint8_t value) {
  bytes[offset] = value;
}
void putU16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}
void putU32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  putU16(bytes, offset, static_cast<std::uint16_t>(value & 0xFFFF));
  putU16(bytes, offset + 2, static_cast<std::uint16_t>(value >> 16));
}
void putMagic(std::vector<std::uint8_t>& bytes, std::size_t offset, const char* magic) {
  for (int i = 0; i < 4; ++i) bytes[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(magic[i]);
}
void putRecord(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint8_t sampleId, std::uint16_t tuneWord,
               std::uint16_t adsr1, std::uint16_t adsr2, std::uint8_t flags) {
  for (int i = 0; i < 16; ++i) bytes[at + static_cast<std::size_t>(i)] = 0;
  putU8(bytes, at + 1, sampleId);
  putU8(bytes, at + 2, 0x7F);   // instrument volume
  putU8(bytes, at + 3, 0x40);   // instrument pan: centre
  putU16(bytes, at + 4, tuneWord);
  putU8(bytes, at + 6, 0x0C);   // +6 positive 0x88 scaling
  putU8(bytes, at + 7, 0x0C);   // +7 negative 0x88 scaling
  putU16(bytes, at + 8, adsr1);
  putU16(bytes, at + 10, adsr2);
  putU16(bytes, at + 12, 0x7800);
  putU8(bytes, at + 14, flags);
}

// One event word: [delta:10][op:8][arg:14]. `delta` is the wait AFTER the event (docs/102 §7.2).
constexpr std::uint32_t makeWord(int delta, std::uint8_t opcode, std::uint16_t argument) {
  return (static_cast<std::uint32_t>(delta) << 22) | (static_cast<std::uint32_t>(opcode) << 14) | argument;
}

SyntheticPack buildSyntheticPack(std::uint32_t imageVma, bool malformedEnding) {
  SyntheticPack pack;
  pack.imageVma = imageVma;
  const std::uint32_t bankOffset = 0x801F8000u - imageVma;
  const std::uint32_t payloadOffset = 0x80180000u - imageVma;
  pack.image.assign(static_cast<std::size_t>(bankOffset) + 0x800, 0);

  // --- overlay: descriptor, SNTp bank (1 record, 2-entry table), sequence -------------------------
  // bank at 0x0C, records at +0x10, 2-entry table after them: the bank ends at 0x0C+0x10+16+4 = 0x30.
  constexpr std::uint32_t kSeqOff = 0x0C + 0x10 + 16 + 4;
  putU32(pack.image, 0, 2);
  putU32(pack.image, 4, 0x0C);
  putU32(pack.image, 8, kSeqOff);
  putMagic(pack.image, 0x0C, "SNTp");
  putU32(pack.image, 0x0C + 4, 0x1000);      // original bank size (not used by the song path)
  putU16(pack.image, 0x0C + 8, 1);           // record count
  putU16(pack.image, 0x0C + 0x0A, (0x1E << 8) | 2);  // +0xB global volume 0x1E, +0xA table len 2
  putU32(pack.image, 0x0C + 0x0C, 0);
  putRecord(pack.image, 0x0C + 0x10, 0, 0x4000, 0x80FF, 0x5FC6, 0x04);
  putU16(pack.image, 0x0C + 0x20, 0);  // table[0] = sample start 0
  putU16(pack.image, 0x0C + 0x22, 4);  // table[1] = next sample start => 32-byte body
  const std::size_t seq = kSeqOff;
  putU8(pack.image, seq + 0, 0x22);        // version
  putU8(pack.image, seq + 1, 0x30);        // ppqn 48
  putU8(pack.image, seq + 2, 120);         // header tempo BPM
  putU8(pack.image, seq + 3, 2);           // track count
  putU32(pack.image, seq + 4, 0);          // entry[0] = 0: the one-word conductor/stop track
  putU32(pack.image, seq + 8, 4);          // entry[1] = 4
  const std::size_t data = seq + 4 + 8;
  putU32(pack.image, data + 0, makeWord(0, 0x80, 0));  // track 0: 0x80 stop only
  const std::size_t track = data + 4;
  std::vector<std::uint32_t> words;
  words.push_back(makeWord(0, 0x90, 0x7F));   // loop start slot 0, repeat for ever
  words.push_back(makeWord(0, 0xFF, 0));      // loop-body marker (the driver's +4 skips it)
  words.push_back(makeWord(0, 0x89, 0));      // reverb send ON for this track
  words.push_back(makeWord(0, 0x87, 0));      // instrument/record 0
  words.push_back(makeWord(0, 0x83, 0x60));   // track volume 96
  // Two notes: key 60 velocity class 0x78 gate 48; key 64 velocity class 0x40 gate 48.
  words.push_back(makeWord(48, 60, static_cast<std::uint16_t>((0x78 << 7) | 48)));
  words.push_back(makeWord(48, 64, static_cast<std::uint16_t>((0x40 << 7) | 48)));
  words.push_back(makeWord(0, 0x85, 0));      // loop jump slot 0
  words.push_back(makeWord(0, 0x80, 0));      // track stop
  if (malformedEnding) {
    // A time escape as the very last readable word: the walker consumes the zero padding word
    // after it, then meets a zero word and counts the desync instead of decoding it.
    words.back() = makeWord(0x3FF, 0xFF, 0);
  }
  for (std::size_t i = 0; i < words.size(); ++i) {
    putU32(pack.image, track + 4 * i, words[i]);
  }

  // --- shared library bank at 0x801F8000: 1 record, 2-entry table, 2-block sample body ------------
  const std::size_t globalBank = bankOffset;
  putMagic(pack.image, globalBank, "SNTp");
  putU32(pack.image, globalBank + 4, 32);                        // payload size: 2 ADPCM blocks
  putU16(pack.image, globalBank + 8, 1);                         // record count
  putU16(pack.image, globalBank + 0x0A, (0x1E << 8) | 2);        // table len 2
  putRecord(pack.image, globalBank + 0x10, 0, 0x4000, 0x80FF, 0x5FC6, 0x04);
  putU16(pack.image, globalBank + 0x20, 0);
  putU16(pack.image, globalBank + 0x22, 4);                      // last * 8 == payload size
  // --- payload at 0x80180000: block 0 plain, block 1 END + LOOP REPEAT + LOOP START -------------
  const std::size_t payload = payloadOffset;
  putU8(pack.image, payload + 0, 0x00);
  putU8(pack.image, payload + 1, 0x00);
  putU8(pack.image, payload + 16, 0x00);
  putU8(pack.image, payload + 17, 0x07);  // end | repeat | loop start: a looping 32-byte body
  return pack;
}

// A pack whose track-1 stream is supplied by the caller, for the opcode-by-opcode conversion tests.
// When `audibleSample` is set the 32-byte ADPCM body is a square wave (16 samples +7 at shift 4, 16
// samples -7: a 1378 Hz loop at the natural pitch 4096) with LOOP START on block 0 and END|REPEAT on
// block 1, so the real Player render can measure the pitch the modulators move.
SyntheticPack buildTrackPack(std::uint32_t imageVma, const std::vector<std::uint32_t>& words,
                             bool audibleSample) {
  SyntheticPack pack;
  pack.imageVma = imageVma;
  const std::uint32_t bankOffset = 0x801F8000u - imageVma;
  const std::uint32_t payloadOffset = 0x80180000u - imageVma;
  pack.image.assign(static_cast<std::size_t>(bankOffset) + 0x800, 0);
  constexpr std::uint32_t kSeqOff = 0x0C + 0x10 + 16 + 4;
  putU32(pack.image, 0, 2);
  putU32(pack.image, 4, 0x0C);
  putU32(pack.image, 8, kSeqOff);
  putMagic(pack.image, 0x0C, "SNTp");
  putU32(pack.image, 0x0C + 4, 0x1000);
  putU16(pack.image, 0x0C + 8, 1);
  putU16(pack.image, 0x0C + 0x0A, (0x1E << 8) | 2);
  putU32(pack.image, 0x0C + 0x0C, 0);
  putRecord(pack.image, 0x0C + 0x10, 0, 0x4000, 0x80FF, 0x5FC6, 0x04);
  putU16(pack.image, 0x0C + 0x20, 0);
  putU16(pack.image, 0x0C + 0x22, 4);
  const std::size_t seq = kSeqOff;
  putU8(pack.image, seq + 0, 0x22);
  putU8(pack.image, seq + 1, 0x30);
  putU8(pack.image, seq + 2, 120);
  putU8(pack.image, seq + 3, 2);
  putU32(pack.image, seq + 4, 0);
  putU32(pack.image, seq + 8, 4);
  const std::size_t data = seq + 4 + 8;
  putU32(pack.image, data + 0, makeWord(0, 0x80, 0));
  const std::size_t track = data + 4;
  for (std::size_t i = 0; i < words.size(); ++i) putU32(pack.image, track + 4 * i, words[i]);
  const std::size_t globalBank = bankOffset;
  putMagic(pack.image, globalBank, "SNTp");
  putU32(pack.image, globalBank + 4, 32);
  putU16(pack.image, globalBank + 8, 1);
  putU16(pack.image, globalBank + 0x0A, (0x1E << 8) | 2);
  putRecord(pack.image, globalBank + 0x10, 0, 0x4000, 0x80FF, 0x5FC6, 0x04);
  putU16(pack.image, globalBank + 0x20, 0);
  putU16(pack.image, globalBank + 0x22, 4);
  const std::size_t payload = payloadOffset;
  if (audibleSample) {
    // Block 0: shift 4 / filter 0, LOOP START; 16 samples of +7 (0x77 nibbles).
    putU8(pack.image, payload + 0, 0x04);
    putU8(pack.image, payload + 1, 0x04);
    for (std::size_t i = 2; i < 16; ++i) putU8(pack.image, payload + i, 0x77);
    // Block 1: same shift, END | REPEAT; 16 samples of -7 (0x99 nibbles).
    putU8(pack.image, payload + 16, 0x04);
    putU8(pack.image, payload + 17, 0x03);
    for (std::size_t i = 18; i < 32; ++i) putU8(pack.image, payload + i, 0x99);
  } else {
    putU8(pack.image, payload + 0, 0x00);
    putU8(pack.image, payload + 1, 0x00);
    putU8(pack.image, payload + 16, 0x00);
    putU8(pack.image, payload + 17, 0x07);
  }
  return pack;
}

std::vector<const Event*> eventsWithOpcode(const PsxImport& imported, std::uint8_t opcode) {
  std::vector<const Event*> out;
  for (const auto& track : imported.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == opcode) out.push_back(&event);
    }
  }
  return out;
}

// The fundamental of one window, from the left channel's RISING zero crossings (the audible synthetic
// sample is a square wave). Interpolating each crossing between its two samples makes the period
// estimate far finer than one sample - a raw crossing count over a 2048-sample window is only ~30
// cents precise at this pitch, which would swamp the vibrato depth being measured.
double windowFundamentalHz(const std::vector<std::int16_t>& pcm, std::size_t startFrame,
                           std::size_t frames) {
  if (frames < 4) return 0.0;
  const std::int16_t* left = pcm.data() + startFrame * 2;
  double first = -1.0;
  double last = -1.0;
  int rising = 0;
  for (std::size_t i = 1; i < frames; ++i) {
    if (left[i - 1] < 0 && left[i] >= 0) {
      const double previous = static_cast<double>(left[i - 1]);
      const double current = static_cast<double>(left[i]);
      const double crossing = static_cast<double>(i - 1) + (-previous) / std::max(current - previous, 1.0);
      if (first < 0.0) first = crossing;
      last = crossing;
      ++rising;
    }
  }
  if (rising < 3 || last <= first) return 0.0;
  const double period = (last - first) / static_cast<double>(rising - 1);
  return period > 0.0 ? 44100.0 / period : 0.0;
}

struct PitchSweep {
  double minHz = 0.0;
  double maxHz = 0.0;
  double firstHz = 0.0;
  double lastHz = 0.0;
};

PitchSweep measurePitch(const std::vector<std::int16_t>& pcm) {
  PitchSweep sweep;
  constexpr std::size_t kWindow = 2048;
  constexpr std::size_t kHop = 1024;
  const std::size_t frames = pcm.size() / 2;
  bool haveFirst = false;
  for (std::size_t start = 0; start + kWindow <= frames; start += kHop) {
    const double hz = windowFundamentalHz(pcm, start, kWindow);
    if (hz <= 1.0) continue;
    if (!haveFirst) {
      sweep.firstHz = hz;
      haveFirst = true;
    }
    sweep.lastHz = hz;
    sweep.minHz = sweep.minHz <= 0.0 ? hz : std::min(sweep.minHz, hz);
    sweep.maxHz = sweep.maxHz <= 0.0 ? hz : std::max(sweep.maxHz, hz);
  }
  return sweep;
}

double centsBetween(double a, double b) {
  if (a <= 0.0 || b <= 0.0) return 0.0;
  return 1200.0 * std::log2(b / a);
}

// --- fixture loading ------------------------------------------------------------------------------
struct Loaded {
  bool ok = false;
  std::string detail;
  PsxImport import;
};

Loaded loadSong(const fs::path& file) {
  Loaded out;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    out.detail = "chain: " + std::string(akseq::base::codeName(chain.error.code)) + " " + chain.error.detail;
    return out;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = "flatten: " + program.error.detail;
    return out;
  }
  auto imported = importSntp(program.value.image, program.value.loadVma);
  if (!imported.ok()) {
    out.detail = "import: " + std::string(akseq::base::codeName(imported.error.code)) + " " +
                 imported.error.detail;
    return out;
  }
  out.import = std::move(imported.value);
  out.ok = true;
  return out;
}

// --- the corpus census (docs/103 §4/§6, computed from the CONVERTED model) ------------------------
//
// The audible-onset convention in model terms: a note's onset is its `tick`, its sound ends at
// `tick + duration`, and the next note on the same track starts at its own `tick`. A gap of 0 is an
// exact butt joint, a negative gap is a gate overlap, a positive gap a rest. Pairs involving an
// escaped-duration ("tie"/long-hold) note are excluded from the census (docs/103 §6.2); every normal
// gate is at most 1022 ticks (the 10-bit field), so a duration past that identifies the escaped ones.
// The aggregate census (docs/103 §4/§6), computed from the CONVERTED model where the metric is a
// property of the model (events, notes, bank records, loops, note-count identity) and from the
// importer's own source-level counters where the model deliberately changes the shape (`rests`).
//
// THE LEGATO SPLIT IS A SOURCE METRIC, NOT A MODEL ONE. The FF9 target is monophonic per track, so
// the importer splits each source track's overlapping notes onto lanes; after that, consecutive notes
// in one model track are only the non-overlapping source pairs. The model therefore cannot carry the
// pre-split 77,991/5,793/46,646/25,552 adjacency, and the assertions here are the invariants that
// matter for the target instead: every source note survives (model note count == source note count),
// and no emitted track keeps an overlapping note (which the V3 writer would drop). The importer still
// reports the source-level legato census in `stats.diagnostics` and the source rest-gap count in
// `stats.rests`, which is asserted below.
struct Census {
  int docs = 0;
  int events = 0;
  int notes = 0;        // stats.notes across the corpus (the source's note count)
  int modelNotes = 0;   // Note events actually present in the converted model
  int noiseNotes = 0;   // synthetic noise-generator notes (0x8C): extra, not source notes
  int sourceTracks = 0;
  int modelTracks = 0;  // lanes: one model track per lane
  int maxLanesInSong = 0;
  int bankRecords = 0;
  int loopSongs = 0;
  int loopStarts = 0;
  int rests = 0;  // source-level rest/staccato gaps (docs/103 §6.2)
  int unknownCommands = 0;
  int programSwitches = 0;
  int tempoEvents = 0;
  int samples = 0;
  int sampleBytes = 0;
  int droppedEvents = 0;
  int volumeEvents = 0;
  int panEvents = 0;
  int expressionEvents = 0;
  int reverbEvents = 0;
  // The measured modulator conversion (0xD0..0xDA): source commands CARRIED onto the model's own LFO
  // and pitch-slide vocabulary. Zero here after a corpus run would mean an LFO was dropped silently.
  int autoPanCommands = 0;
  int vibratoCommands = 0;
  int tremoloCommands = 0;
  int pitchSlideCommands = 0;
  bool noOverlaps = true;
  bool notesConsistent = true;
  // Every emitted modulator event must be one the Player and the V3 writer implement.
  bool modulationVocabularyOk = true;
};

void accumulate(const PsxImport& imported, Census& census) {
  const auto& stats = imported.stats;
  ++census.docs;
  census.events += stats.sourceEvents;
  census.notes += stats.notes;
  census.noiseNotes += stats.noiseNotes;
  census.sourceTracks += stats.sourceTracks;
  census.modelTracks += stats.keptTracks;
  census.maxLanesInSong = std::max(census.maxLanesInSong, stats.keptTracks);
  census.bankRecords += stats.programs;
  census.unknownCommands += stats.unknownCommands;
  census.programSwitches += stats.programSwitches;
  census.tempoEvents += stats.tempoEvents;
  census.samples += stats.samples;
  census.sampleBytes += stats.sampleBytes;
  census.droppedEvents += stats.droppedEvents;
  census.volumeEvents += stats.volumeEvents;
  census.panEvents += stats.panEvents;
  census.expressionEvents += stats.expressionEvents;
  census.reverbEvents += stats.reverbEvents;
  census.rests += stats.rests;
  census.autoPanCommands += stats.autoPanCommands;
  census.vibratoCommands += stats.vibratoCommands;
  census.tremoloCommands += stats.tremoloCommands;
  census.pitchSlideCommands += stats.pitchSlideCommands;
  if (stats.loops > 0) ++census.loopSongs;
  census.loopStarts += stats.loops;
  int modelNotes = 0;
  for (const auto& track : imported.sequence.tracks) {
    // The carried modulator events: only the model's own vocabulary, with its own operand widths.
    for (const Event& event : track.events) {
      const int expectedBytes = event.opcode == 0xB4 || event.opcode == 0xB8 ? 3
                                : (event.opcode == 0xA4 || event.opcode == 0xBC) ? 2
                                : (event.opcode == 0xB5 || event.opcode == 0xB9 || event.opcode == 0xBD) ? 1
                                : -1;
      const bool isModulation = event.opcode == 0xA4 || (event.opcode >= 0xB4 && event.opcode <= 0xBE);
      if (!isModulation) continue;
      if (expectedBytes < 0) {
        // 0xB6/0xBA/0xBE are the three-operand-width zero-byte "off" commands; anything else in the
        // 0xB4..0xBE span (0xB7/0xBB/0xBF are ADSR and legal) is not emitted by this importer.
        if (event.opcode != 0xB6 && event.opcode != 0xBA && event.opcode != 0xBE) {
          if (event.opcode >= 0xB4 && event.opcode <= 0xBE) census.modulationVocabularyOk = false;
        }
        continue;
      }
      if (static_cast<int>(event.operandBytes) != expectedBytes) census.modulationVocabularyOk = false;
    }
    std::vector<const Event*> notes;
    for (const Event& event : track.events) {
      if (event.category == Category::Note) notes.push_back(&event);
    }
    modelNotes += static_cast<int>(notes.size());
    // NO EMITTED TRACK MAY KEEP AN OVERLAP: the monophonic V3 writer drops a note that starts before
    // the previous note's written span has advanced the byte stream's clock. The lane split must make
    // this impossible (a lane's next note starts at or after the previous note's end).
    for (std::size_t i = 0; i + 1 < notes.size(); ++i) {
      if (notes[i + 1]->tick < notes[i]->tick + std::max(notes[i]->duration, 0)) census.noOverlaps = false;
    }
  }
  census.modelNotes += modelNotes;
  if (modelNotes != stats.notes + stats.noiseNotes) census.notesConsistent = false;
}

// Every invariant a converted song must satisfy, whatever its size.
void checkSongInvariants(const PsxImport& imported, const std::string& label) {
  const auto& stats = imported.stats;
  check(imported.hasBank, label + ": reports a synthesized bank");
  check(!imported.bank.empty(), label + ": bank carries articulations AND samples");
  check(!imported.sequence.tracks.empty(), label + ": sequence has playable tracks");
  check(imported.stats.notes > 0, label + ": emits notes");
  check(imported.sequence.ppqn == 48, label + ": ppqn is the source's 48 (1:1 ticks)");
  check(stats.unknownCommands == 0,
        label + ": no unclassified stream words (" + std::to_string(stats.unknownCommands) + ")");
  check(stats.sampleBytes > 0, label + ": copied source ADPCM bytes");
  check(imported.bank.samples.size() % 16 == 0,
        label + ": the synthesized sample section is a whole number of ADPCM blocks");
  check(static_cast<std::size_t>(stats.programs) == imported.bank.articulations.size() -
                                                     static_cast<std::size_t>(stats.noiseNotes > 0 ? 1 : 0),
        label + ": one articulation per added program (plus the synthetic noise articulation when the "
                "0x8C trigger is present)");
  // THE AKAO REVERB TEMPLATE MUST BE CARRIED, NEVER LEFT DRY. A song with 0xA3 takes the mapped AKAO
  // template (1..6); a song without one takes the AKAO default (Hall, 4) - the user's "they all need to
  // use the Akao default reverb templates" (2026-10-20). The model's 0 means "no reverb", so it is a
  // failure here.
  check(imported.sequence.reverbType >= 1 && imported.sequence.reverbType <= 6,
        label + ": carries an AKAO reverb template, not dry (reverbType " +
            std::to_string(imported.sequence.reverbType) + ")");
  // NB: the source's six-bit gate field allows a 0-tick gate, and the corpus contains nine FF6 /
  // 21 CT such notes (docs/103 §4.3: "Duration 0"). They are kept as 0 rather than clamped to 1,
  // because clamping moves those notes' legato pairs from butt joint to overlap and would stop the
  // converted sequence reproducing the corpus census. "Positive" is therefore asserted as
  // "non-negative and inside the gate range"; every non-zero gate is positive by inspection of the
  // census itself.
  bool keysOk = true;
  bool durationsOk = true;
  bool programsOk = true;
  bool endsOk = true;
  bool loopMarkersOk = true;
  bool samplesOk = true;
  const std::uint32_t sectionEnd =
      imported.bank.spuDest + static_cast<std::uint32_t>(imported.bank.sampleSize);
  for (const auto& origin : imported.samples) {
    if (origin.bankStart < imported.bank.spuDest || origin.bankStart >= sectionEnd) samplesOk = false;
    if (origin.loops) {
      if (origin.bankLoop <= origin.bankStart || origin.bankLoop >= origin.bankStart + origin.sourceLength) {
        samplesOk = false;
      }
    } else if (origin.bankLoop != origin.bankStart) {
      samplesOk = false;
    }
  }
  for (const auto& articulation : imported.bank.articulations) {
    if (articulation.spuStart < imported.bank.spuDest || articulation.spuStart >= sectionEnd) samplesOk = false;
    if (articulation.spuLoop < imported.bank.spuDest || articulation.spuLoop > sectionEnd) samplesOk = false;
  }
  for (const auto& track : imported.sequence.tracks) {
    if (!track.reachedEnd) endsOk = false;
    if (track.events.empty() || track.events.back().category != Category::End) endsOk = false;
    for (const Event& event : track.events) {
      if (event.category == Category::Note) {
        if (event.key < 0 || event.key > 127) keysOk = false;
        if (event.duration < 0 || event.duration > 65535) durationsOk = false;
      }
      if (event.opcode == 0xA1 && event.operandBytes >= 1) {
        if (event.operand < 0 || event.operand >= static_cast<int>(imported.bank.articulations.size())) {
          programsOk = false;
        }
      }
    }
    if (track.loops) {
      const bool hasOpener = std::any_of(track.events.begin(), track.events.end(),
                                         [](const Event& e) { return e.opcode == 0xC8; });
      if (!hasOpener) loopMarkersOk = false;
      const bool hasCloser = std::any_of(track.events.begin(), track.events.end(),
                                         [](const Event& e) { return e.opcode == 0xC9 || e.opcode == 0xCA; });
      if (!hasCloser) loopMarkersOk = false;
    }
  }
  check(keysOk, label + ": every note key is 0..127");
  check(durationsOk, label + ": every note gate is a sane non-negative tick count");
  check(programsOk, label + ": every baked A1 selects an articulation the bank has");
  check(endsOk, label + ": every track terminates with an End event");
  check(loopMarkersOk, label + ": every looping track has a matching C8/C9 or C8/CA pair");
  check(samplesOk, label + ": every articulation's SPU start/loop lands inside the copied section");
}

// A 2-second render through the real Player: the converted model must actually sound, not merely be
// structurally valid. The FF8/FF9 importers are tested the same way.
std::vector<std::int16_t> render(const akseq::codec::akao::Sequence& sequence,
                                 const akseq::play::AkaoBank& bank, double seconds) {
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.loop = false;
  options.playbackSeconds = seconds;
  akseq::play::Player player(sequence, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * 44100.0);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t chunk = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, chunk);
    done += chunk;
  }
  return stereo;
}

double rmsOf(const std::vector<std::int16_t>& pcm) {
  if (pcm.empty()) return 0.0;
  double sum = 0.0;
  for (const std::int16_t sample : pcm) {
    const double value = static_cast<double>(sample) / 32768.0;
    sum += value * value;
  }
  return std::sqrt(sum / static_cast<double>(pcm.size()));
}

// The aggregate census assertions, shared by the two corpora. The docs/103 figures that the model
// keeps exactly are asserted here; the legato split is a pre-split SOURCE metric (see `Census`).
void checkCensus(const Census& census, const char* label, int docs, int events, int notes, int sourceTracks,
                 int bankRecords, int loopSongs, int rests, int autoPanCommands, int vibratoCommands,
                 int tremoloCommands, int pitchSlideCommands) {
  std::printf("  %s census: docs=%d events=%d notes=%d modelNotes=%d sourceTracks=%d modelTracks=%d "
              "maxLanesInSong=%d bankRecords=%d loopSongs=%d loopStarts=%d sourceRests=%d unknowns=%d\n",
              label, census.docs, census.events, census.notes, census.modelNotes, census.sourceTracks,
              census.modelTracks, census.maxLanesInSong, census.bankRecords, census.loopSongs,
              census.loopStarts, census.rests, census.unknownCommands);
  std::printf("  %s conversion: programs=", label);
  std::printf("%d samples=%d sampleBytes=%d A1=%d A8=%d A3=%d AA=%d C2/C3=%d E8=%d dropped=%d\n",
              census.bankRecords, census.samples, census.sampleBytes, census.programSwitches,
              census.expressionEvents, census.volumeEvents, census.panEvents, census.reverbEvents,
              census.tempoEvents, census.droppedEvents);
  check(census.docs == docs, std::string(label) + ": every document imports (" + std::to_string(census.docs) +
                                 "/" + std::to_string(docs) + ")");
  check(census.events == events, std::string(label) + ": event census " + std::to_string(events) + " (docs/103 §4)");
  check(census.notes == notes, std::string(label) + ": source note census " + std::to_string(notes));
  check(census.modelNotes == notes + census.noiseNotes,
        std::string(label) + ": converted model carries every source note plus the synthetic noise note(s) (" +
            std::to_string(census.modelNotes) + "/" + std::to_string(notes) + " + " +
            std::to_string(census.noiseNotes) + ")");
  check(census.notesConsistent,
        std::string(label) + ": stats.notes equals the Note events actually in the model");
  check(census.noOverlaps,
        std::string(label) + ": no emitted model track keeps an overlapping note (the monophonic target would "
                              "drop it)");
  check(census.maxLanesInSong <= akseq::codec::akao::kMaxModelTracks,
        std::string(label) + ": overlap lanes stay inside the model's " +
            std::to_string(akseq::codec::akao::kMaxModelTracks) + "-track ceiling (max " +
            std::to_string(census.maxLanesInSong) + " lanes in one song)");
  check(census.sourceTracks == sourceTracks,
        std::string(label) + ": source track census " + std::to_string(sourceTracks));
  check(census.bankRecords == bankRecords,
        std::string(label) + ": SNTp bank record census " + std::to_string(bankRecords));
  check(census.loopSongs == loopSongs,
        std::string(label) + ": songs with a loop " + std::to_string(loopSongs) + " (docs/103 §6.1)");
  check(census.rests == rests,
        std::string(label) + ": source rest/staccato gaps " + std::to_string(rests) + " (docs/103 §6.2)");
  check(census.unknownCommands == 0, std::string(label) + ": no unclassified words in the whole corpus");
  check(census.autoPanCommands == autoPanCommands,
        std::string(label) + ": auto-pan 0xD0/0xD1 commands carried onto the pan LFO (" +
            std::to_string(census.autoPanCommands) + "/" + std::to_string(autoPanCommands) + ")");
  check(census.vibratoCommands == vibratoCommands,
        std::string(label) + ": vibrato 0xD2/0xD3 commands carried onto 0xB4/0xB5 (" +
            std::to_string(census.vibratoCommands) + "/" + std::to_string(vibratoCommands) + ")");
  check(census.tremoloCommands == tremoloCommands,
        std::string(label) + ": tremolo 0xD4/0xD5 commands carried onto 0xB8/0xB9 (" +
            std::to_string(census.tremoloCommands) + "/" + std::to_string(tremoloCommands) + ")");
  check(census.pitchSlideCommands == pitchSlideCommands,
        std::string(label) + ": pitch-slide 0xD6..0xDA commands carried onto 0xA4/key offsets (" +
            std::to_string(census.pitchSlideCommands) + "/" + std::to_string(pitchSlideCommands) + ")");
  check(census.modulationVocabularyOk,
        std::string(label) + ": every emitted modulator event is model vocabulary with its own operand width");
}

// One fixture corpus. Returns false when the directory is not usable (nothing is checked).
bool runCorpus(const char* label, const fs::path& directory, int expectedDocs, int expectedEvents,
               int expectedNotes, int expectedTracks, int expectedBankRecords, int expectedLoopSongs,
               int expectedRests, int expectedAutoPan, int expectedVibrato, int expectedTremolo,
               int expectedPitchSlide) {
  if (directory.empty() || !fs::exists(directory)) {
    std::printf("  SKIP: %s fixture directory '%s' is not present\n", label, directory.string().c_str());
    return false;
  }
  if (!fs::exists(directory / "ff6.psflib") && !fs::exists(directory / "ct.psflib")) {
    std::printf("  SKIP: %s has no psflib beside the songs (FF6 needs ff6.psflib, CT the real ct.psflib)\n",
                label);
    return false;
  }
  std::vector<fs::path> songs;
  for (const auto& entry : fs::directory_iterator(directory)) {
    if (!entry.is_regular_file()) continue;
    const std::string extension = entry.path().extension().string();
    if (extension != ".psf" && extension != ".minipsf") continue;
    songs.push_back(entry.path());
  }
  std::sort(songs.begin(), songs.end());
  if (songs.empty()) {
    std::printf("  SKIP: %s holds no .psf documents\n", label);
    return false;
  }
  std::printf("[corpus %s] %zu document(s) in %s\n", label, songs.size(), directory.string().c_str());
  const int failuresBefore = g_failures;
  Census census;
  int failedSongs = 0;
  for (const fs::path& file : songs) {
    const Loaded loaded = loadSong(file);
    if (!loaded.ok) {
      check(false, std::string(label) + ": " + file.filename().string() + " imports: " + loaded.detail);
      ++failedSongs;
      continue;
    }
    checkSongInvariants(loaded.import, std::string(label) + "/" + file.filename().string());
    accumulate(loaded.import, census);
  }
  check(failedSongs == 0, std::string(label) + ": every document imported");
  checkCensus(census, label, expectedDocs, expectedEvents, expectedNotes, expectedTracks, expectedBankRecords,
              expectedLoopSongs, expectedRests, expectedAutoPan, expectedVibrato, expectedTremolo,
              expectedPitchSlide);
  if (g_failures == failuresBefore) {
    std::printf("PASS %s corpus matches docs/103 §4/§6: %d docs, %d events, %d notes (all carried into the "
                "model), %d source tracks -> %d model lanes, %d bank records, %d loop songs, %d source rest "
                "gaps\n",
                label, census.docs, census.events, census.notes, census.sourceTracks, census.modelTracks,
                census.bankRecords, census.loopSongs, census.rests);
  }
  return true;
}

// The converted model must SOUND through the real Player, not merely satisfy structural checks.
void renderCheck(const fs::path& directory, const char* name) {
  const fs::path file = directory / name;
  if (!fs::exists(file)) {
    std::printf("  SKIP: %s is not present\n", file.string().c_str());
    return;
  }
  const Loaded loaded = loadSong(file);
  check(loaded.ok, std::string(name) + " imports for the render: " + loaded.detail);
  if (!loaded.ok) return;
  const std::vector<std::int16_t> pcm = render(loaded.import.sequence, loaded.import.bank, 4.0);
  const double rms = rmsOf(pcm);
  std::printf("  %s: 4 s render, rms %.4f\n", name, rms);
  check(rms > 1e-4, std::string(name) + " renders audible PCM through the real Player");
}

// THE FF9 CHAIN (the user's default target, docs/104): converted model -> the REAL FF9 VERSION_3_2
// output driver -> the caller's 0xF0000-byte driver base + that text tail -> the project's own FF9
// reader. The re-imported document unrolls the loop the writer emitted, so only the model's own note
// count per track is compared: those keys must be the FIRST keys of the re-imported track, in order.
void chainCheck(const fs::path& directory, const char* name, const char* label) {
  const fs::path file = directory / name;
  if (!fs::exists(file)) {
    std::printf("  SKIP: %s/%s is not present\n", label, name);
    return;
  }
  const Loaded loaded = loadSong(file);
  check(loaded.ok, std::string(label) + " " + name + " imports for the FF9 chain: " + loaded.detail);
  if (!loaded.ok) return;
  const akseq::driver::OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
  check(ff9 != nullptr, "the ff9 output driver is registered");
  if (ff9 == nullptr) return;
  const std::vector<std::uint8_t> driverBase(0xF0000, 0);
  akseq::driver::OutputRequest request;
  request.sequence = &loaded.import.sequence;
  request.bank = &loaded.import.bank;
  request.driverBase = driverBase;
  request.sourceDriverId = loaded.import.game;
  request.title = std::string("SNTp FF9 chain ") + name;
  check(ff9->canEncode(request), std::string(label) + " " + name + " is encodable by the ff9 writer");
  auto encoded = ff9->encode(request);
  check(encoded.ok(), std::string(label) + " " + name + " converts to an FF9 document: " +
                          (encoded.ok() ? std::string()
                                        : std::string(akseq::base::codeName(encoded.error.code)) + ": " +
                                              encoded.error.detail));
  if (!encoded.ok()) return;
  std::vector<std::uint8_t> image = driverBase;
  image.insert(image.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
  auto readBack = akseq::codec::akao::importFf9(image, 0x80010000);
  check(readBack.ok(), std::string(label) + " " + name + " re-imports as FF9: " +
                           (readBack.ok() ? std::string()
                                          : std::string(akseq::base::codeName(readBack.error.code)) + ": " +
                                                readBack.error.detail));
  if (!readBack.ok()) return;
  const auto& model = loaded.import.sequence;
  const auto& back = readBack.value.sequence;
  std::size_t modelNotes = 0;
  std::size_t comparedNotes = 0;
  std::size_t durationMismatches = 0;
  bool matches = back.tracks.size() >= model.tracks.size();
  std::string mismatch;
  if (!matches) {
    mismatch = "the chain produced " + std::to_string(back.tracks.size()) + " track(s), the model has " +
               std::to_string(model.tracks.size());
  }
  for (std::size_t t = 0; matches && t < model.tracks.size(); ++t) {
    std::vector<const Event*> modelNoteEvents;
    for (const Event& event : model.tracks[t].events) {
      if (event.category == Category::Note) modelNoteEvents.push_back(&event);
    }
    std::vector<const Event*> readNoteEvents;
    for (const Event& event : back.tracks[t].events) {
      if (event.category != Category::Note) continue;
      readNoteEvents.push_back(&event);
    }
    modelNotes += modelNoteEvents.size();
    if (readNoteEvents.size() < modelNoteEvents.size()) {
      matches = false;
      mismatch = "track " + std::to_string(t) + ": the chain has " + std::to_string(readNoteEvents.size()) +
                 " note(s), the model has " + std::to_string(modelNoteEvents.size());
      break;
    }
    for (std::size_t i = 0; i < modelNoteEvents.size(); ++i) {
      const Event& source = *modelNoteEvents[i];
      const Event& chain = *readNoteEvents[i];
      if (chain.key != source.key) {
        matches = false;
        mismatch = "track " + std::to_string(t) + " key " + std::to_string(i) + ": model " +
                   std::to_string(source.key) + " vs chain " + std::to_string(chain.key);
        break;
      }
      // The gate round-trips too: the writers write the model's sounding span as a note plus ties and
      // the reader folds the ties back. A model gate of 0 is written as one tick (the byte stream's
      // clock has to advance), so it reads back as 1; every non-zero gate must be exact.
      if (source.duration > 0 && chain.duration != source.duration) {
        ++durationMismatches;
        if (matches) {
          matches = false;
          mismatch = "track " + std::to_string(t) + " duration " + std::to_string(i) + ": model " +
                     std::to_string(source.duration) + " vs chain " + std::to_string(chain.duration);
        }
      }
    }
    if (!matches) break;
    comparedNotes += modelNoteEvents.size();
  }
  std::printf("  %s %-28s model %zu notes/%zu tracks -> FF9 %zu tracks, %zu note keys/durations compared, "
              "%s\n",
              label, name, modelNotes, model.tracks.size(), back.tracks.size(), comparedNotes,
              matches ? "notes round-trip" : "NOTE MISMATCH");
  check(matches, std::string(label) + " " + name +
                     " FF9 chain round-trips every model note (key and gate), per track and in order (" +
                     std::to_string(comparedNotes) + " notes compared, " +
                     std::to_string(durationMismatches) + " gate mismatch(es))" +
                     (matches ? std::string() : "; first mismatch: " + mismatch));
}

}  // namespace

int main() {
  // ---------------------------------------------------------------------------------------------
  // [1] Detection and refusal are structural: no pack descriptor, no claim; no import either.
  // ---------------------------------------------------------------------------------------------
  std::printf("[1] detection and refusal\n");
  check(!looksLikeSntpImage({}, 0), "empty buffer refused");
  const std::vector<std::uint8_t> tiny(64, 0);
  check(!looksLikeSntpImage(tiny, 0x80034500), "tiny buffer refused");
  check(sntpGameId(tiny, 0x80034500).empty(), "tiny buffer has no game id");
  {
    auto refused = importSntp({}, 0);
    check(!refused.ok(), "import refuses an empty image");
    refused = importSntp(tiny, 0x80034500);
    check(!refused.ok(), "import refuses a buffer with no SNTp pack");
  }

  // ---------------------------------------------------------------------------------------------
  // [2] The synthetic FF6 pack, field by field.
  // ---------------------------------------------------------------------------------------------
  std::printf("[2] synthetic SNTp pack\n");
  {
    SyntheticPack pack = buildSyntheticPack(0x80150000u, false);
    check(looksLikeSntpImage(pack.image, pack.imageVma), "synthetic pack is detected");
    check(sntpGameId(pack.image, pack.imageVma) == "ff6psx",
          "synthetic pack is identified as ff6psx from its overlay address");
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), std::string("synthetic pack imports: ") +
                             (imported.ok() ? std::string("ok")
                                            : std::string(akseq::base::codeName(imported.error.code)) + " " +
                                                  imported.error.detail));
    if (imported.ok()) {
      const PsxImport& result = imported.value;
      const auto& stats = result.stats;
      check(result.game == "ff6psx", "import reports game ff6psx");
      check(result.family == "tose-sntp", "import reports family tose-sntp");
      check(result.hasBank, "import reports a bank");
      check(result.bank.articulations.size() == 1, "one bank articulation for the one SNTp record");
      check(stats.programs == 1, "stats.programs counts the record's articulation");
      check(result.bank.programMapIsPerSong, "bank presents a per-song program map");
      // NO 0xA3 IN THIS SYNTHETIC SONG: the AKAO default reverb template (Hall, 4) must be applied so
      // the model is not dry (the user, 2026-10-20).
      check(result.sequence.reverbType == 4,
            "a song with no 0xA3 takes the AKAO default reverb template (Hall, 4)");
      check(stats.samples == 1 && result.samples.size() == 1, "one sample body copied");
      check(stats.sampleBytes == 32, "the 32-byte sample body is copied verbatim (" +
                                         std::to_string(stats.sampleBytes) + " bytes)");
      if (!result.samples.empty()) {
        const auto& origin = result.samples.front();
        check(origin.bankStart == akseq::codec::psx::kPsxBankSpuBase,
              "the sample lands at the synthesized bank's SPU base");
        check(origin.loops, "the ADPCM END+REPEAT block makes the sample loop");
        check(origin.bankLoop == origin.bankStart + 16, "the loop address is the sample's own LOOP START block");
        check(origin.unityKey == 64, "unity key comes from the record's +4 high byte");
        check(origin.adsr1 == 0x80FF && origin.adsr2 == 0x5FC6, "ADSR1/ADSR2 copied from the record");
      }
      check(result.sequence.tracks.size() == 1, "the one-word conductor track is skipped");
      check(result.sequence.ppqn == 48, "sequence ppqn is 48");
      check(result.sequence.noteCount == 2, "sequence noteCount is 2");
      check(stats.sourceTracks == 2 && stats.keptTracks == 1 && stats.droppedTracks == 1,
            "source/kept/dropped track counts are 2/1/1");
      check(stats.sourceEvents == 10, "source event census includes the conductor track's stop word (" +
                                          std::to_string(stats.sourceEvents) + ")");
      check(stats.notes == 2, "two notes emitted");
      check(stats.loops == 1, "the 0x90/0x85 pair becomes one loop");
      check(stats.programSwitches == 1, "the first note bakes one A1");
      check(stats.expressionEvents == 2,
            "the velocity x instrument-gain bake writes one A8 per distinct note level (" +
                std::to_string(stats.expressionEvents) + ")");
      check(stats.volumeEvents == 1, "the 0x83 bakes one A3");
      check(stats.reverbEvents == 1, "the 0x89 + the record's reverb flag bake one C2");
      check(stats.tempoEvents == 1, "the header tempo bakes one E8");
      check(stats.unknownCommands == 0, "the synthetic stream decodes with no unclassified words");

      const auto& track = result.sequence.tracks.front();
      check(track.reachedEnd && !track.events.empty() && track.events.back().category == Category::End,
            "the converted track ends with End");
      // The tempo word is the measured FF7 0xE8 law for 120 BPM.
      bool tempoOk = false;
      bool programOk = false;
      bool expressionOk = false;
      bool volumeOk = false;
      bool reverbOk = false;
      std::vector<const Event*> notes;
      int c8Index = -1;
      int caIndex = -1;
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const Event& event = track.events[i];
        if (event.opcode == 0xE8 && event.operandBytes >= 2) {
          const int period = event.raw[0] | (static_cast<int>(event.raw[1]) << 8);
          tempoOk = period == 25799 || period == 25800;  // round(120 * 214.998204) = 25799.78
        }
        if (event.opcode == 0xC8) {
          c8Index = static_cast<int>(i);
          check(event.tick == 0, "the C8 loop start sits at the loop body's first tick");
        }
        if (event.opcode == 0xCA) {
          caIndex = static_cast<int>(i);
          check(event.tick == 96, "the CA loop close sits at the source's jump tick");
        }
        if (event.opcode == 0xA1) programOk = event.operand == 0;
        // A8 folds the measured note-on law: velocity * (record volume + 1)/128 * bank +0xB/128
        // (docs/102 §5). Note 2 is velocity class 0x40 with record volume 127 and bank volume 0x1E:
        // 64 * 128 * 30 / 16643 = 14.8 -> 15.
        if (event.opcode == 0xA8) expressionOk = event.operand == 15;
        if (event.opcode == 0xA3) volumeOk = event.operand == 96;
        if (event.opcode == 0xC2) reverbOk = true;
        if (event.category == Category::Note) notes.push_back(&event);
      }
      check(tempoOk, "the header BPM 120 becomes the FF7 model's 0xE8 tempo word");
      check(c8Index >= 0 && caIndex > c8Index, "a C8 ... CA loop pair is emitted");
      check(track.loops, "the model track reports a loop");
      check(programOk, "A1 selects the record-0 program");
      check(expressionOk, "A8 carries the rescaled velocity class folded with the instrument gain law");
      check(volumeOk, "A3 carries the source track volume");
      check(reverbOk, "C2 carries the effective reverb send");
      check(notes.size() == 2, "the model track holds exactly two note events");
      if (notes.size() == 2) {
        check(notes[0]->tick == 0 && notes[0]->duration == 48 && notes[0]->key == 60,
              "note 1: audible onset 0, gate 48, key 60");
        check(notes[1]->tick == 48 && notes[1]->duration == 48 && notes[1]->key == 64,
              "note 2: audible onset 48 (the first word's delta is the wait AFTER its event), gate 48, key 64");
        check(notes[1]->deltaTime == 48, "the model's written span is the source word's own delta");
      }
      // The instrument exposure: one row per record, program = record index.
      check(result.instrumentRows.size() == 1 && result.instrumentRows[0].program == 0,
            "the instrument row auditions program 0");
      check(result.programRow.size() == 1 && result.programRow[0] == 100,
            "program 0 belongs to source instrument row 100 (direct art 0)");
      check(result.sourceInstruments.hasInstrumentSet && result.sourceInstruments.instruments.size() == 1,
            "the source instrument set lists the song's one SNTp record");
      check(!result.stats.diagnostics.empty(), "the import writes diagnostics");
    }
  }

  // A CT-base pack is identified as ctpsx (the overlay address is the only structural difference).
  {
    SyntheticPack pack = buildSyntheticPack(0x80170000u, false);
    check(sntpGameId(pack.image, pack.imageVma) == "ctpsx",
          "the same pack at 0x80170000 is identified as ctpsx");
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok() && imported.value.game == "ctpsx", "the CT-base pack imports and reports ctpsx");
  }

  // ---------------------------------------------------------------------------------------------
  // [2b] THE MEASURED MODULATION CONVERSION (0xD0..0xDA -> the model's own LFO/slide vocabulary).
  //
  // Each pack arms one source command; the assertion fixes the exact model event, tick and operand
  // bytes against the measured laws (the synthetic-oracle evidence is in
  // scratch/psxresearch/impl_sntp_lfo/: measure_vibrato.py, measure_tremolo.py,
  // measure_pan_slide_legato.py). The render sub-section then proves a vibrato and a pitch slide
  // really MOVE the pitch of a song rendered by the real Player, not merely emit events.
  // ---------------------------------------------------------------------------------------------
  std::printf("[2b] measured LFO / pitch-slide conversion (synthetic)\n");
  const auto addWord = [](std::vector<std::uint32_t>& words, int delta, std::uint8_t opcode,
                          std::uint16_t argument) { words.push_back(makeWord(delta, opcode, argument)); };
  {
    // --- vibrato, triangle case: 0xD3 limit 0x400 (amplitude +-0.25 st = +-25 cents), 0xD2 depth
    //     0x40 (step 64/frame against 1024: 0.9375 Hz = 15*64/1024) ---
    std::vector<std::uint32_t> words;
    addWord(words, 0, 0x81, 0);
    addWord(words, 0, 0x87, 0);
    addWord(words, 0, 0x8A, 0);
    addWord(words, 0, 0x83, 0x7F);
    addWord(words, 0, 0x84, 0x41);
    addWord(words, 0, 0xD3, 0x0400);
    addWord(words, 0, 0xD2, 0x0040);
    addWord(words, 400, 60, static_cast<std::uint16_t>((0x78 << 7) | 400));
    addWord(words, 0, 0xD2, 0x0000);
    addWord(words, 0, 0x80, 0);
    SyntheticPack pack = buildTrackPack(0x80150000u, words, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "synthetic vibrato pack imports");
    if (imported.ok()) {
      const auto depth = eventsWithOpcode(imported.value, 0xB5);
      const auto arm = eventsWithOpcode(imported.value, 0xB4);
      const auto off = eventsWithOpcode(imported.value, 0xB6);
      check(imported.value.stats.vibratoCommands == 3,
            "vibrato: all three source commands (0xD3 + 0xD2 + 0xD2 off) are carried");
      check(depth.size() == 1 && depth[0]->tick == 0 && depth[0]->operand == 43,
            "vibrato: L=0x400 selects the model depth operand 43 (its measured +-25-cent swing)");
      check(arm.size() == 1 && arm[0]->tick == 0 && arm[0]->operandBytes == 3 && arm[0]->raw[0] == 0 &&
                arm[0]->raw[1] == 16 && arm[0]->raw[2] == 9,
            "vibrato: 0.9375 Hz becomes rate code 16 on shape 9 (the 16-step triangle)");

      check(off.size() == 1 && off[0]->tick == 400 && off[0]->operandBytes == 0,
            "vibrato: 0xD2 depth 0 emits 0xB6 VibratoOff at its own tick");
      check(imported.value.stats.autoPanCommands == 0 && imported.value.stats.tremoloCommands == 0 &&
                imported.value.stats.pitchSlideCommands == 0,
            "vibrato pack: no other modulator command is counted");
    }
  }
  {
    // --- vibrato, fast case: 0xD3 limit 0x1F4, 0xD2 depth 0x1FFF (step > 2*limit) => the engine
    //     bounces every frame: a 30 Hz two-step square (shape 1, rate code 4 = 243.75/(4*2)) ---
    std::vector<std::uint32_t> words;
    addWord(words, 0, 0x81, 0);
    addWord(words, 0, 0x87, 0);
    addWord(words, 0, 0x8A, 0);
    addWord(words, 0, 0x83, 0x7F);
    addWord(words, 0, 0x84, 0x41);
    addWord(words, 0, 0xD3, 0x01F4);
    addWord(words, 0, 0xD2, 0x1FFF);
    addWord(words, 0, 60, static_cast<std::uint16_t>((0x78 << 7) | 400));
    addWord(words, 0, 0x80, 0);
    SyntheticPack pack = buildTrackPack(0x80150000u, words, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "synthetic fast-vibrato pack imports");
    if (imported.ok()) {
      const auto depth = eventsWithOpcode(imported.value, 0xB5);
      const auto arm = eventsWithOpcode(imported.value, 0xB4);
      check(depth.size() == 1 && depth[0]->operand == 21,
            "fast vibrato: L=0x1F4 selects depth operand 21 (+-12.2-cent swing)");
      check(arm.size() == 1 && arm[0]->raw[1] == 4 && arm[0]->raw[2] == 1,
            "fast vibrato: an every-frame bounce becomes the 30 Hz square (shape 1, rate code 4)");
    }
  }
  {
    // --- tremolo: track volume 61, 0xD5 depth 0x19 (25), 0xD4 rate 2 => the engine's triangle is
    //     -25..+25 (range 50) and 30*2/50 = 1.2 Hz; the model operand is round(128*25/61) = 52 ---
    std::vector<std::uint32_t> words;
    addWord(words, 0, 0x81, 0);
    addWord(words, 0, 0x87, 0);
    addWord(words, 0, 0x8A, 0);
    addWord(words, 0, 0x83, 61);
    addWord(words, 0, 0x84, 0x41);
    addWord(words, 0, 0xD5, 0x0019);
    addWord(words, 0, 0xD4, 0x0002);
    addWord(words, 300, 60, static_cast<std::uint16_t>((0x78 << 7) | 300));
    addWord(words, 0, 0xD4, 0x0000);
    addWord(words, 0, 0x80, 0);
    SyntheticPack pack = buildTrackPack(0x80150000u, words, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "synthetic tremolo pack imports");
    if (imported.ok()) {
      const auto depth = eventsWithOpcode(imported.value, 0xB9);
      const auto arm = eventsWithOpcode(imported.value, 0xB8);
      const auto off = eventsWithOpcode(imported.value, 0xBA);
      check(imported.value.stats.tremoloCommands == 3,
            "tremolo: all three source commands (0xD5 + 0xD4 + 0xD4 off) are carried");
      check(depth.size() == 1 && depth[0]->operand == 52,
            "tremolo: 25 of the track volume 61 becomes depth operand 52");
      check(arm.size() == 1 && arm[0]->raw[0] == 0 && arm[0]->raw[1] == 13 && arm[0]->raw[2] == 9,
            "tremolo: 1.2 Hz becomes rate code 13 on shape 9");
      check(off.size() == 1 && off[0]->tick == 300, "tremolo: 0xD4 rate 0 emits 0xBA TremoloOff");
    }
  }
  {
    // --- auto-pan: 0xD0 depth -45 (0x3FD3), 0xD1 limits 0x3F80 => pan endpoints 1 and 128 (the whole
    //     range): the quiet side is 0 at both ends, so the model pan swing is full (depth 127) around
    //     the mapped centre 64; 30*45/8128 = 0.166 Hz => rate code 92 on shape 9 ---
    std::vector<std::uint32_t> words;
    addWord(words, 0, 0x81, 0);
    addWord(words, 0, 0x87, 0);
    addWord(words, 0, 0x8A, 0);
    addWord(words, 0, 0x83, 0x7F);
    addWord(words, 0, 0x84, 0x41);
    addWord(words, 0, 0xD0, 0x3FD3);
    addWord(words, 0, 0xD1, 0x3F80);
    addWord(words, 300, 60, static_cast<std::uint16_t>((0x78 << 7) | 300));
    addWord(words, 0, 0xD0, 0x0000);
    addWord(words, 0, 0x80, 0);
    SyntheticPack pack = buildTrackPack(0x80150000u, words, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "synthetic auto-pan pack imports");
    if (imported.ok()) {
      const auto pan = eventsWithOpcode(imported.value, 0xAA);
      const auto depth = eventsWithOpcode(imported.value, 0xBD);
      const auto arm = eventsWithOpcode(imported.value, 0xBC);
      const auto off = eventsWithOpcode(imported.value, 0xBE);
      check(imported.value.stats.autoPanCommands == 3,
            "auto-pan: both arm commands and the depth-0 command are carried");
      check(pan.size() == 1 && pan[0]->tick == 0 && pan[0]->operand == 64,
            "auto-pan: a full sweep sets the model pan centre 64 (0xAA)");
      check(depth.size() == 1 && depth[0]->operand == 127,
            "auto-pan: endpoints 1..128 give the model pan-LFO depth operand 127");
      check(arm.size() == 1 && arm[0]->raw[0] == 92 && arm[0]->raw[1] == 9,
            "auto-pan: 0.166 Hz becomes rate code 92 on shape 9");
      check(off.size() == 1 && off[0]->tick == 300, "auto-pan: 0xD0 depth 0 emits 0xBE PanLfoOff");
    }
  }
  {
    // --- pitch slide: 0xD6 start 0x400 (+4 st over the traversal), 0xD7 target 64 frames => 102
    //     ticks at 120 BPM; the note onsets at tick 2, so the quadratic 4*x^2 reaches +1 st at tick
    //     52, +2 st at 77 and +4 st (the measured final value) at 102 ---
    std::vector<std::uint32_t> words;
    addWord(words, 0, 0x81, 0);
    addWord(words, 0, 0x87, 0);
    addWord(words, 0, 0x8A, 0);
    addWord(words, 0, 0x83, 0x7F);
    addWord(words, 0, 0x84, 0x41);
    addWord(words, 0, 0xD6, 0x0400);
    addWord(words, 2, 0xD7, 0x0040);
    addWord(words, 200, 60, static_cast<std::uint16_t>((0x78 << 7) | 200));
    addWord(words, 0, 0x80, 0);
    SyntheticPack pack = buildTrackPack(0x80150000u, words, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "synthetic pitch-slide pack imports");
    if (imported.ok()) {
      check(imported.value.stats.pitchSlideCommands == 2, "pitch slide: both source commands are carried");
      const auto ramps = eventsWithOpcode(imported.value, 0xA4);
      check(ramps.size() == 3, "pitch slide: the quadratic becomes three 0xA4 ramp segments (" +
                                   std::to_string(ramps.size()) + ")");
      if (ramps.size() == 3) {
        check(ramps[0]->tick == 2 && ramps[0]->raw[0] == 50 && ramps[0]->raw[1] == 1,
              "pitch slide ramp 1: tick 2, 50 ticks, +1 st");
        check(ramps[1]->tick == 52 && ramps[1]->raw[0] == 25 && ramps[1]->raw[1] == 1,
              "pitch slide ramp 2: tick 52, 25 ticks, +1 st");
        check(ramps[2]->tick == 77 && ramps[2]->raw[0] == 25 && ramps[2]->raw[1] == 2,
              "pitch slide ramp 3: tick 77, 25 ticks, +2 st (the measured +4 st final value)");
      }
    }
  }
  {
    // --- pitch slide starting mid-note: the target is baked into the note key and the 0xA4 chain is
    //     RELATIVE to it (the model's slide resets at every note-on, the source's does not) ---
    std::vector<std::uint32_t> words;
    addWord(words, 0, 0x81, 0);
    addWord(words, 0, 0x87, 0);
    addWord(words, 0, 0x8A, 0);
    addWord(words, 0, 0x83, 0x7F);
    addWord(words, 0, 0x84, 0x41);
    addWord(words, 0, 0xD6, 0x0400);
    addWord(words, 60, 0xD7, 0x0040);
    addWord(words, 0, 60, static_cast<std::uint16_t>((0x78 << 7) | 200));
    addWord(words, 0, 0x80, 0);
    SyntheticPack pack = buildTrackPack(0x80150000u, words, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "synthetic mid-slide pack imports");
    if (imported.ok()) {
      const auto notes = eventsWithOpcode(imported.value, 0x80);  // unreachable
      (void)notes;
      const auto ramps = eventsWithOpcode(imported.value, 0xA4);
      int noteKey = -1;
      for (const auto& track : imported.value.sequence.tracks) {
        for (const Event& event : track.events) {
          if (event.category == Category::Note) noteKey = event.key;
        }
      }
      check(noteKey == 61, "mid-slide note: the measured +1.38 st offset is baked into the key (61)");
      check(ramps.size() == 2, "mid-slide note: the remaining motion is two relative ramps (" +
                                   std::to_string(ramps.size()) + ")");
      if (ramps.size() == 2) {
        check(ramps[0]->tick == 60 && ramps[0]->raw[0] == 21 && ramps[0]->raw[1] == 2,
              "mid-slide ramp 1: tick 60, 21 ticks, +2 st (relative to the baked key)");
        check(ramps[1]->tick == 81 && ramps[1]->raw[0] == 21 && ramps[1]->raw[1] == 1,
              "mid-slide ramp 2: tick 81, 21 ticks, +1 st");
      }
    }
  }
  {
    // --- Player render check: the vibrato must MOVE the pitch of the sounding voice. The audible
    //     synthetic sample is a 1378 Hz square loop, so the windowed fundamental is exact. ---
    const auto renderPack = [&addWord](bool vibrato, bool slide) {
      std::vector<std::uint32_t> words;
      addWord(words, 0, 0x81, 0);
      addWord(words, 0, 0x87, 0);
      addWord(words, 0, 0x8A, 0);
      addWord(words, 0, 0x83, 0x7F);
      addWord(words, 0, 0x84, 0x41);
      if (vibrato) {
        addWord(words, 0, 0xD3, 0x1000);  // +-1 st amplitude
        addWord(words, 0, 0xD2, 0x0800);  // 7.5 Hz triangle
      }
      if (slide) {
        addWord(words, 0, 0xD6, 0x0400);  // +4 st target over the traversal
        addWord(words, 0, 0xD7, 0x0040);  // 64 frames
      }
      addWord(words, 0, 60, static_cast<std::uint16_t>((0x78 << 7) | 400));
      addWord(words, 400, 0x80, 0);
      return buildTrackPack(0x80150000u, words, true);
    };
    auto vibratoImport = importSntp(renderPack(true, false).image, 0x80150000u);
    auto plainImport = importSntp(renderPack(false, false).image, 0x80150000u);
    check(vibratoImport.ok() && plainImport.ok(), "render packs import");
    if (vibratoImport.ok() && plainImport.ok()) {
      const std::vector<std::int16_t> wobble = render(vibratoImport.value.sequence, vibratoImport.value.bank, 1.2);
      const std::vector<std::int16_t> flat = render(plainImport.value.sequence, plainImport.value.bank, 1.2);
      check(rmsOf(wobble) > 1e-4 && rmsOf(flat) > 1e-4,
            "render: the synthetic square sample sounds through the Player (rms " +
                std::to_string(rmsOf(wobble)) + " / " + std::to_string(rmsOf(flat)) + ")");

      const PitchSweep wobblePitch = measurePitch(wobble);
      const PitchSweep flatPitch = measurePitch(flat);
      const double wobbleSpan = centsBetween(wobblePitch.minHz, wobblePitch.maxHz);
      const double flatSpan = centsBetween(flatPitch.minHz, flatPitch.maxHz);
      std::printf("  render: vibrato sweep %.0f cents, plain %.1f cents (%.1f..%.1f Hz vs %.1f..%.1f Hz)\n",
                  wobbleSpan, flatSpan, wobblePitch.minHz, wobblePitch.maxHz, flatPitch.minHz,
                  flatPitch.maxHz);
      check(wobbleSpan > 120.0,
            "render: the converted vibrato really moves the voice pitch (span > 120 cents)");
      check(flatSpan < 30.0, "render: without the vibrato the same song is steady (span < 30 cents)");
    }
    auto slideImport = importSntp(renderPack(false, true).image, 0x80150000u);
    auto slidePlain = importSntp(renderPack(false, false).image, 0x80150000u);
    check(slideImport.ok() && slidePlain.ok(), "slide render packs import");
    if (slideImport.ok() && slidePlain.ok()) {
      const std::vector<std::int16_t> glided = render(slideImport.value.sequence, slideImport.value.bank, 1.6);
      const PitchSweep sweep = measurePitch(glided);
      const double rise = centsBetween(sweep.firstHz, sweep.lastHz);
      std::printf("  render: pitch slide rises %.0f cents (%.1f..%.1f Hz)\n", rise, sweep.firstHz,
                  sweep.lastHz);
      check(rmsOf(glided) > 1e-4, "render: the slide song sounds");
      check(rise > 250.0, "render: the converted pitch slide really glides the voice up (rise > 250 cents)");
    }
  }
  // ---------------------------------------------------------------------------------------------
  // [3] A malformed word is COUNTED, not silently decoded; a corrupt descriptor is refused.
  // ---------------------------------------------------------------------------------------------
  std::printf("[3] malformed words and corrupt descriptors\n");
  {
    SyntheticPack pack = buildSyntheticPack(0x80150000u, true);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "a pack with a truncated stream still imports its readable part");
    if (imported.ok()) {
      check(imported.value.stats.unknownCommands >= 1,
            "the desynced/malformed word is counted in unknownCommands (" +
                std::to_string(imported.value.stats.unknownCommands) + ")");
      bool named = false;
      for (const std::string& line : imported.value.stats.diagnostics) {
        if (line.find("unknownCommands") != std::string::npos ||
            line.find("without a 0x80 stop") != std::string::npos) {
          named = true;
        }
      }
      check(named, "the malformed stream is named in the diagnostics");
    }
  }
  {
    SyntheticPack pack = buildSyntheticPack(0x80150000u, false);
    putU32(pack.image, 0, 3);  // descriptor version 3: not an SNTp pack
    check(!looksLikeSntpImage(pack.image, pack.imageVma), "a corrupt descriptor is not claimed");
    auto imported = importSntp(pack.image, pack.imageVma);
    check(!imported.ok(), "a corrupt descriptor is refused by the import");
  }

  // ---------------------------------------------------------------------------------------------
  // [4] The FF6 fixture corpus (docs/103 §4/§6 figures).
  // ---------------------------------------------------------------------------------------------
  const fs::path ff6Dir = envOrCompiled("AKSEQ_FF6PSX_DIR", AKSEQ_FF6PSX_DIR);
  const fs::path ctDir = envOrCompiled("AKSEQ_CTPSX_DIR", AKSEQ_CTPSX_DIR);
  std::printf("[4] FF6 PSX corpus: %s\n", ff6Dir.string().c_str());
  // 0xD0/0xD1 = 34 carried auto-pan commands, 0xD2/0xD3 = 20 vibrato, 0xD4/0xD5 = 28 tremolo: the
  // remaining source occurrences sit on note-less setup tracks that are dropped whole (their events are
  // still counted in `stats.sourceEvents`), and there are no pitch slides in either corpus.
  const bool ff6Ran = runCorpus("FF6", ff6Dir, 85, 206649, 78752, 877, 987, 73, 25552, 34, 20, 28, 0);
  if (ff6Ran) {
    std::printf("[4b] playable-model render (FF6)\n");
    renderCheck(ff6Dir, "106 Fanfare.psf");
    renderCheck(ff6Dir, "105 Battle Theme.psf");
    renderCheck(ff6Dir, "102 The Mines of Narshe.psf");
  }

  // ---------------------------------------------------------------------------------------------
  // [4c] THE USER'S PSX NAMES WIRE IN THROUGH THE CONTENT JOIN (docs/111 section 7). The manifests are
  // the committed ones the naming tool filled in; every articulation label must either be one of those
  // names or the placeholder, and the FF6 101a intro record is pinned by name so a join that stops
  // firing reports the label it actually got.
  // ---------------------------------------------------------------------------------------------
  std::printf("[4c] PSX sample-name manifests (content SHA-256 join)\n");
  {
    namespace px = akseq::codec::psx;
    const std::map<std::string, std::string>& ff6Names = px::psxSampleNames("ff6psx");
    const std::map<std::string, std::string>& ctNames = px::psxSampleNames("ctpsx");
    check(!ff6Names.empty() && !ctNames.empty(),
          "both committed PSX name manifests resolve from the instrument catalogue");
    if (ff6Ran) {
      const Loaded named = loadSong(ff6Dir / "101a Opening Theme (part 1).psf");
      check(named.ok, "101a Opening Theme loads (" + named.detail + ")");
      if (named.ok) {
        const std::string first = named.import.bank.articulationNames.empty()
                                      ? std::string()
                                      : named.import.bank.articulationNames.front();
        check(first == "organl",
              "FF6 101a record 0 carries the manifest name 'organl' (got '" + first + "')");
        int namedRecords = 0;
        int placeholders = 0;
        bool labelsAreManifestNames = true;
        for (const std::string& label : named.import.bank.articulationNames) {
          if (label.rfind("SNTp record ", 0) == 0) {
            ++placeholders;
            continue;
          }
          bool found = false;
          for (const auto& entry : ff6Names) {
            if (entry.second == label) {
              found = true;
              break;
            }
          }
          if (found) {
            ++namedRecords;
          } else {
            labelsAreManifestNames = false;
          }
        }
        check(labelsAreManifestNames,
              "every non-placeholder articulation label is a name from the committed manifest");
        check(namedRecords > 0, "named articulation(s): " + std::to_string(namedRecords) +
                                    ", placeholders: " + std::to_string(placeholders));
        check(!named.import.instrumentRows.empty() &&
                  named.import.instrumentRows.front().label == "organl",
              "the instrument-row exposure carries the same name");
      }
    }
    // THE FALLBACK IS THE POINT OF THE EMPTY-NAME RULE: a synthetic body that is not in the manifest
    // keeps the placeholder. Fixture-free, so this half runs even when the corpora are absent.
    SyntheticPack pack = buildSyntheticPack(0x80150000u, false);
    auto imported = importSntp(pack.image, pack.imageVma);
    check(imported.ok(), "the synthetic pack still imports");
    if (imported.ok()) {
      check(!imported.value.bank.articulationNames.empty() &&
                imported.value.bank.articulationNames.front().rfind("SNTp record ", 0) == 0,
            "a body that is not in the manifest keeps the placeholder (an empty name never beats it)");
    }
  }

  // ---------------------------------------------------------------------------------------------
  // [5] The Chrono Trigger corpus (needs the real ct.psflib beside the songs).
  // ---------------------------------------------------------------------------------------------
  std::printf("[5] Chrono Trigger PSX corpus: %s\n", ctDir.string().c_str());
  const bool ctRan = runCorpus("CT", ctDir, 75, 141469, 84517, 798, 762, 59, 32834, 355, 2, 0, 0);
  if (ctRan) {
    // [5b] the same content join on the CT set: 102 Chrono Trigger's first record takes the name the
    // naming tool wrote for its body, and every named label is one of the manifest's own names.
    const Loaded named = loadSong(ctDir / "102 Chrono Trigger.psf");
    check(named.ok, "102 Chrono Trigger loads (" + named.detail + ")");
    if (named.ok) {
      const std::string first = named.import.bank.articulationNames.empty()
                                    ? std::string()
                                    : named.import.bank.articulationNames.front();
      check(first == "tsax", "CT 102 record 0 carries the manifest name 'tsax' (got '" + first + "')");
      const std::map<std::string, std::string>& ctNames =
          akseq::codec::psx::psxSampleNames("ctpsx");
      int namedRecords = 0;
      for (const std::string& label : named.import.bank.articulationNames) {
        for (const auto& entry : ctNames) {
          if (entry.second == label) {
            ++namedRecords;
            break;
          }
        }
      }
      check(namedRecords > 0, "named CT articulation(s): " + std::to_string(namedRecords));
    }
  }

  // ---------------------------------------------------------------------------------------------
  // [6] THE FF9 CHAIN: converted model -> FF9 VERSION_3_2 writer -> base -> importFf9 -> keys.
  //
  // The user's default target for these imports is the FF9 driver (docs/104). The chain must round-trip
  // the model's NOTES: each converted model track's keys, in order, must reappear as the first keys of
  // the re-imported FF9 track. Loops unroll on re-import, so only the model's own note count is
  // compared per track (the first pass is the music before the loop repeats).
  // ---------------------------------------------------------------------------------------------
  std::printf("[6] FF9 chain (convert -> ff9 writer -> base -> importFf9)\n");
  if (ff6Ran) {
    chainCheck(ff6Dir, "102 The Mines of Narshe.psf", "FF6");
    chainCheck(ff6Dir, "106 Fanfare.psf", "FF6");
  }
  if (ctRan) {
    chainCheck(ctDir, "102 Chrono Trigger.psf", "CT");
    chainCheck(ctDir, "201 Ruined World.psf", "CT");
  }

  // ---------------------------------------------------------------------------------------------
  // [7] LOOP NESTING AND THE EXPANDED TIMELINE (Slam Shuffle, the user's "goes way out of sync as
  //     the sequence is getting jumbled"). The source track ends one section and starts the next on
  //     the SAME tick (582: the jump `85 00` executes before the `91`/`92` slot definitions that
  //     follow it in the stream). The marks must therefore be ordered at that tick as close-then-
  //     starts; the old insertion put the close last and the Player's LIFO closed the wrong loop.
  //     The expanded timeline is the Player's own; its note rate is the audible counterpart of the
  //     oracle's KEYON rate (PSF-SPU MCP: 497 key-ons in the first 40 s of the retail driver).
  // ---------------------------------------------------------------------------------------------
  if (ff6Ran) {
    std::printf("[7] loop nesting and expanded timeline (205 Slam Shuffle)\n");
    const Loaded loaded = loadSong(ff6Dir / "205 Slam Shuffle.psf");
    check(loaded.ok, "205 Slam Shuffle loads (" + loaded.detail + ")");
    if (loaded.ok) {
      const auto& sequence = loaded.import.sequence;
      // The same-tick rule: wherever one tick carries both a close and a start, every close must
      // precede every start (the LIFO stack would otherwise close the wrong loop). Counted here so
      // a regression reports how many ticks exercised the rule.
      bool tickOrderOk = true;
      int mixedTicks = 0;
      for (const auto& track : sequence.tracks) {
        std::size_t i = 0;
        while (i < track.events.size()) {
          const int tick = track.events[i].tick;
          std::size_t j = i;
          std::size_t firstClose = track.events.size();
          std::size_t lastStart = 0;
          bool haveStart = false;
          bool haveClose = false;
          while (j < track.events.size() && track.events[j].tick == tick) {
            const std::uint8_t op = track.events[j].opcode;
            if (op == 0xC8) {
              lastStart = j;
              haveStart = true;
            } else if (op == 0xC9 || op == 0xCA) {
              if (firstClose == track.events.size()) firstClose = j;
              haveClose = true;
            }
            ++j;
          }
          if (haveStart && haveClose) {
            ++mixedTicks;
            if (firstClose > lastStart) tickOrderOk = false;
          }
          i = j;
        }
      }
      check(tickOrderOk && mixedTicks > 0,
            "same-tick loop marks are ordered close-then-start (" + std::to_string(mixedTicks) +
                " tick(s) carry both)");
      // The playback loop of the intro track is its OUTERMOST infinite pair, not the first C8.
      bool loopPointBelongsToInfinite = false;
      for (const auto& track : sequence.tracks) {
        if (!track.loops) continue;
        bool hasInfinite = false;
        for (const auto& e : track.events) hasInfinite = hasInfinite || e.opcode == 0xCA;
        if (!hasInfinite) continue;
        for (const auto& e : track.events) {
          if (e.opcode == 0xCA && e.offset == track.loopEnd) loopPointBelongsToInfinite = true;
        }
      }
      check(loopPointBelongsToInfinite, "a looping track's loopEnd is its own 0xCA, not a counted closer");
      // The expanded timeline and its note rate in the first 40 s of playback.
      const akseq::play::ExpandedTimeline timeline = akseq::play::buildExpandedTimeline(sequence);
      int expandedNotes = 0;
      int earlyNotes = 0;
      int bins[8] = {0};
      std::int32_t maxTicks = 0;
      for (const auto& track : timeline.tracks) {
        for (const auto& e : track.events) {
          maxTicks = std::max(maxTicks, e.tick);
          if (e.category != akseq::codec::akao::Category::Note) continue;
          ++expandedNotes;
          if (e.tick < 3736) {  // ~41.2 s of model time at this song's tempo map
            ++earlyNotes;
            const int bin = static_cast<int>(e.tick / 400);
            if (bin >= 0 && bin < 8) ++bins[bin];
          }
        }
      }
      std::printf("  expanded timeline: %d note(s), last tick %d, first-40s note(s) %d; per 400-tick bins %d %d %d %d %d %d %d %d\n",
                  expandedNotes, static_cast<int>(maxTicks), earlyNotes, bins[0], bins[1], bins[2], bins[3],
                  bins[4], bins[5], bins[6], bins[7]);
      check(expandedNotes >= 850,
            "the source's loops expand to a full-length timeline (measured 888 notes; the decoded pass is 354)");
      check(earlyNotes >= 490 && earlyNotes <= 510,
            "the first 40 s carry the oracle's key-on density (measured 499; retail driver 497 key-ons)");
    }
    // Fanatics: the user's "repeats aren't working correctly". Same expansion, same measurement
    // shape as Slam Shuffle. Tempo is constant (75) so 20 s of model time is 1200 ticks.
    {
      const Loaded fan = loadSong(ff6Dir / "312 Fanatics.psf");
      check(fan.ok, "312 Fanatics loads (" + fan.detail + ")");
      if (fan.ok) {
        const akseq::play::ExpandedTimeline timeline =
            akseq::play::buildExpandedTimeline(fan.import.sequence);
        int expandedNotes = 0;
        int first20s = 0;
        int bins[6] = {0};
        for (const auto& track : timeline.tracks) {
          for (const auto& e : track.events) {
            if (e.category != akseq::codec::akao::Category::Note) continue;
            ++expandedNotes;
            if (e.tick < 1200) {
              ++first20s;
              const int bin = static_cast<int>(e.tick / 200);
              if (bin >= 0 && bin < 6) ++bins[bin];
            }
          }
        }
        std::printf("  312 Fanatics expanded timeline: %d note(s), first-20s note(s) %d; per 200-tick bins %d %d %d %d %d %d\n",
                    expandedNotes, first20s, bins[0], bins[1], bins[2], bins[3], bins[4], bins[5]);
        // Ground truth is a direct simulation of the driver's slot/counter execution on the same
        // decoded stream: 404 notes in the first 1200 ticks (the oracle's own KEYON count for the
        // same window is 389, which is the oracle's start-offset/clock approximation, not a defect:
        // Slam Shuffle's equivalent figures were 497 oracle vs 499 simulated vs 499 model).
        check(first20s >= 399 && first20s <= 409,
              "Fanatics' first 20 s match the source-slot simulation (measured " +
                  std::to_string(first20s) + "; simulation 404)");
      }
    }
  }

  if (!ff6Ran && !ctRan) {
    std::printf(
        "  SKIP: no usable SNTp fixture corpus. FF6 expects FFAPSX/FF6 with ff6.psflib; CT expects the real "
        "ct.psflib beside the songs (the shipped set has none - set AKSEQ_CTPSX_DIR to a staged copy).\n");
    std::printf("sntp_import: %d checks, %d failure(s), fixture sections skipped\n", g_checks, g_failures);
    return g_failures == 0 ? 3 : 1;
  }
  std::printf("sntp_import: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
