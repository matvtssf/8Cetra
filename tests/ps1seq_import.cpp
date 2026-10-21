// Akao Sequencer — the Sony PSY-Q SEQ+VAB input driver (FF5 PSX, FF Origins FF1), end to end.
//
// WHAT THIS PINS (docs/100 and docs/101 are the measured references; docs/104 §2/§4 the conversion
// laws):
//
//   [1] Detection: an empty/tiny/foreign buffer is not claimed, and a `/lib`-less FF5 overlay (a pack
//       whose shared sample bank is missing) is REFUSED rather than guessed at.
//   [2] A synthetic FF5 pack built in memory, field by field: the descriptor packaging, the VAB v7
//       tables (including FF1's and FF5 song 103's packed valid-program tone order), the SEQ v1 header,
//       one note with its off, the baked `0xA1`, the loop pair and the bank's articulation.
//   [3] A synthetic FF1 Origins pack: the RAM pair rule (`total_size` landing on `pQES`), inline sample
//       bodies, and the malformed-event refusals (`CorruptHeader` / `UnknownOpcode` with the byte
//       offset), plus the "stream ends without FF 2F" refusal.
//   [4] The whole FF5 corpus: every FFAPSX/FF5 *.psf flattens and imports (56/56), and the aggregate
//       census matches docs/100 §2.6: 150,951 events / 63,795 notes / 492 program changes / 6,528 CCs /
//       16,117 pitch bends / 168 FF 51 tempos / 54 loop marks. Every note carries a positive duration
//       and a key in 0..127, every emitted program names a bank articulation, every articulation points
//       inside the copied sample section, and the total pitch-bend classification adds up to the source
//       bend count (nothing is dropped silently).
//   [5] The FF1 Origins corpus: all 36 documents (the 1xx files plus 901/902) locate the RAM-resident
//       VAB+SEQ pair and import; the aggregate matches docs/101 §2: 113,576 events / 46,987 notes.
//   [4b]/[5b] THE OVERLAP-LANE CONTRACT, checked on every one of the 92 documents: the converted model's
//       note count equals the source note-on count (no note lost), every model track is non-overlapping,
//       every track carries the loop pair, and the channel-lane counts stay inside the 32-track ceiling.
//   [6] The FF9 export chain the user's default target exercises: model -> OutputDriver "ff9" ->
//       importFf9, on FF5 101/109 and FF1 104/133. Each reimported track must keep the model's track
//       count, lose no notes, and reproduce the model's note keys in order (first pass only: the
//       reimport unrolls the C8..CA loop).
//
// Fixture-dependent: exits 3 (CTest SKIP) when the fixture directories are absent, like the other
// import tests here. `AKSEQ_FF5PSX_DIR` / `AKSEQ_FF1PSX_DIR` give the paths.
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/psx/psx_common.h"
#include "akseq/codec/psx/sony_seq_import.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::psx::importSonySeq;
using akseq::codec::psx::looksLikeSonySeqImage;
using akseq::codec::psx::PsxImport;
using akseq::codec::psx::sonySeqGameId;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (condition) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("FAIL %s\n", what.c_str());
  }
}

// ---------------------------------------------------------------------------------------------------
// Synthetic pack builders (fixture-free structural tests)
// ---------------------------------------------------------------------------------------------------

void putLe16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void putLe32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) bytes[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
}

void putBe16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value >> 8);
  bytes[offset + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

void putBe24(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[offset + 2] = static_cast<std::uint8_t>(value & 0xFF);
}

void putBe32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    bytes[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((value >> (24 - 8 * i)) & 0xFF);
  }
}

void putMagic(std::vector<std::uint8_t>& bytes, std::size_t offset, const char* magic) {
  std::memcpy(bytes.data() + offset, magic, 4);
}

struct SyntheticPack {
  std::vector<std::uint8_t> image;
  std::uint32_t vma = 0x80010000;
};

// A VAB v7 header at `vab`, with `programs` declared programs, `vags` VAGs and the fixed tables. The
// caller fills the program/tone tables and the size table afterwards.
void buildVabHeader(std::vector<std::uint8_t>& bytes, std::size_t vab, std::uint32_t totalSize,
                    std::uint16_t programs, std::uint16_t tones, std::uint16_t vags,
                    std::uint8_t masterVolume, std::uint8_t masterPan) {
  putMagic(bytes, vab, "pBAV");
  putLe32(bytes, vab + 4, 7);  // version
  putLe32(bytes, vab + 8, 0);  // id
  putLe32(bytes, vab + 0x0C, totalSize);
  putLe16(bytes, vab + 0x10, 0xEEEE);
  putLe16(bytes, vab + 0x12, programs);
  putLe16(bytes, vab + 0x14, tones);
  putLe16(bytes, vab + 0x16, vags);
  bytes[vab + 0x18] = masterVolume;
  bytes[vab + 0x19] = masterPan;
  bytes[vab + 0x1A] = 0;
  bytes[vab + 0x1B] = 0;
  putLe32(bytes, vab + 0x1C, 0xFFFFFFFF);
}

// One ProgAtr slot (16 bytes) and one 32-byte tone record.
void putProgram(std::vector<std::uint8_t>& bytes, std::size_t progVma, int tones, int mvol, int mpan) {
  bytes[progVma + 0] = static_cast<std::uint8_t>(tones);
  bytes[progVma + 1] = static_cast<std::uint8_t>(mvol);
  bytes[progVma + 2] = 0;  // priority
  bytes[progVma + 3] = 0;  // mode
  bytes[progVma + 4] = static_cast<std::uint8_t>(mpan);
  bytes[progVma + 5] = 0;
  putLe16(bytes, progVma + 6, 0);
  putLe32(bytes, progVma + 8, 0);
  putLe32(bytes, progVma + 12, 0);
}

void putTone(std::vector<std::uint8_t>& bytes, std::size_t toneVma, int mode, int vol, int pan,
             int center, int shift, int keyLow, int keyHigh, int pbmin, int pbmax,
             std::uint16_t adsr1, std::uint16_t adsr2, int vag) {
  bytes[toneVma + 0] = 0;  // priority
  bytes[toneVma + 1] = static_cast<std::uint8_t>(mode);
  bytes[toneVma + 2] = static_cast<std::uint8_t>(vol);
  bytes[toneVma + 3] = static_cast<std::uint8_t>(pan);
  bytes[toneVma + 4] = static_cast<std::uint8_t>(center);
  bytes[toneVma + 5] = static_cast<std::uint8_t>(shift);
  bytes[toneVma + 6] = static_cast<std::uint8_t>(keyLow);
  bytes[toneVma + 7] = static_cast<std::uint8_t>(keyHigh);
  bytes[toneVma + 8] = 0;   // vibW
  bytes[toneVma + 9] = 0;   // vibT
  bytes[toneVma + 10] = 0;  // porW
  bytes[toneVma + 11] = 0;  // porT
  bytes[toneVma + 12] = static_cast<std::uint8_t>(pbmin);
  bytes[toneVma + 13] = static_cast<std::uint8_t>(pbmax);
  bytes[toneVma + 14] = 0;
  bytes[toneVma + 15] = 0;
  putLe16(bytes, toneVma + 16, adsr1);
  putLe16(bytes, toneVma + 18, adsr2);
  putLe16(bytes, toneVma + 20, 0);  // parent program
  putLe16(bytes, toneVma + 22, static_cast<std::uint16_t>(vag));
  for (int i = 0; i < 8; ++i) bytes[toneVma + 24 + static_cast<std::size_t>(i)] = 0;  // reserved[4]
}

// A 32-byte VAG body: two PSX ADPCM blocks. BYTE 1 of each block is the flags byte (bit 0 END, bit 1
// LOOP REPEAT, bit 2 LOOP START — chip/spu_adpcm.h); `loop` puts LOOP START|END on block 1 (the loop is
// the whole second block), a one-shot puts END on block 0.
void putVagBody(std::vector<std::uint8_t>& bytes, std::size_t at, bool loop) {
  for (int i = 0; i < 32; ++i) bytes[at + static_cast<std::size_t>(i)] = 0;
  if (loop) {
    bytes[at + 1] = 0x00;
    bytes[at + 17] = 0x07;  // END | LOOP REPEAT | LOOP START
  } else {
    bytes[at + 1] = 0x01;  // END, no loop
  }
}

// A PS-X EXE-shaped FF5 PSX pack: descriptor {2, 0x0C, seqOff}, pBAV at +0x0C (two programs, the
// second in slot 2 so the packed valid-program tone order is exercised), pQES at +seqOff, and the shared
// sample bank at 0x80120000. The SEQ body and the two VAG sample bodies are parameters: the round-3
// measured-law tests build packs with controller / bend / RPN event streams and a real looped sine body,
// while the structural tests keep the two-note default below.
SyntheticPack buildSyntheticFf5PackEx(const std::vector<std::uint8_t>& seqEvents, int tone0Pbmin = 2,
                                      int tone0Pbmax = 2, int tone0Vol = 100,
                                      std::vector<std::uint8_t> firstBody = {},
                                      std::vector<std::uint8_t> secondBody = {}) {
  constexpr std::size_t kBav = 0x0C;
  constexpr std::size_t kPrograms = 2;
  constexpr std::size_t kTables = 0x20 + 0x800 + 512 * kPrograms + 512;  // 0xE20
  constexpr std::size_t kSeqOff = kBav + kTables;                         // 0xE2C
  constexpr std::size_t kSampleBankOff = 0x110000;                        // VMA 0x80120000
  const auto pad16 = [](std::vector<std::uint8_t>& body) {
    while (body.size() % 16 != 0) body.push_back(0);
  };
  if (firstBody.empty()) {
    // Default body 1: two zero blocks with LOOP START|END on block 1 (a whole-second-block loop).
    firstBody.assign(32, 0);
    firstBody[1] = 0x00;
    firstBody[17] = 0x07;
  }
  if (secondBody.empty()) {
    secondBody.assign(32, 0);
    secondBody[1] = 0x01;
  }
  pad16(firstBody);
  pad16(secondBody);
  const std::size_t sampleBytes = firstBody.size() + secondBody.size();
  SyntheticPack pack;
  pack.vma = 0x80010000;
  pack.image.assign(kSampleBankOff + sampleBytes, 0);

  // The FF5 pack descriptor.
  putLe32(pack.image, 0, 2);
  putLe32(pack.image, 4, 0x0C);
  putLe32(pack.image, 8, static_cast<std::uint32_t>(kSeqOff));

  buildVabHeader(pack.image, kBav, static_cast<std::uint32_t>(kTables + sampleBytes),
                 static_cast<std::uint16_t>(kPrograms), 2, 2, 127, 64);
  // Program table: slot 0 and slot 2 are valid, slot 1 is empty (sparse).
  putProgram(pack.image, kBav + 0x20 + 0, 1, 127, 64);
  putProgram(pack.image, kBav + 0x20 + 32, 1, 90, 64);
  // Tone table: block 0 belongs to slot 0, block 1 to slot 2.
  putTone(pack.image, kBav + 0x820 + 0 * 512, /*mode*/ 4, tone0Vol, 40, 60, 0, 0, 127, tone0Pbmin,
          tone0Pbmax, 0x80FF, 0x5FC7, 1);
  putTone(pack.image, kBav + 0x820 + 1 * 512, /*mode*/ 0, 90, 64, 67, 127, 0, 127, 0, 0, 0x80DC,
          0x5143, 2);
  // VAG size table: entry 1 and 2, in 8-byte units.
  putLe16(pack.image, kBav + 0x820 + 512 * kPrograms + 2,
          static_cast<std::uint16_t>(firstBody.size() / 8));
  putLe16(pack.image, kBav + 0x820 + 512 * kPrograms + 4,
          static_cast<std::uint16_t>(secondBody.size() / 8));
  // The shared ff5.psflib sample bank.
  std::copy(firstBody.begin(), firstBody.end(),
            pack.image.begin() + static_cast<std::ptrdiff_t>(kSampleBankOff));
  std::copy(secondBody.begin(), secondBody.end(),
            pack.image.begin() + static_cast<std::ptrdiff_t>(kSampleBankOff + firstBody.size()));

  // The SEQ.
  const std::size_t seq = kSeqOff;
  putMagic(pack.image, seq, "pQES");
  putBe32(pack.image, seq + 4, 1);          // version 1
  putBe16(pack.image, seq + 8, 480);        // resolution: 480 ticks/quarter
  putBe24(pack.image, seq + 0x0A, 424929);  // microseconds per quarter -> 141 BPM
  pack.image[seq + 0x0D] = 1;               // rhythm numerator
  pack.image[seq + 0x0E] = 4;               // rhythm denominator
  std::copy(seqEvents.begin(), seqEvents.end(),
            pack.image.begin() + static_cast<std::ptrdiff_t>(seq + 0x0F));
  return pack;
}

// The structural default: two notes, the second on the sparse program slot 2, with the loop protocol.
SyntheticPack buildSyntheticFf5Pack() {
  const std::uint8_t events[] = {
      0x00, 0xC0, 0x00,                    // tick 0: program ch0 = 0
      0x00, 0x90, 0x3C, 0x64,              // tick 0: note on ch0 key 60 velocity 100
      0x83, 0x60, 0x90, 0x3C, 0x00,        // tick 480: note off
      0x00, 0xC0, 0x02,                    // tick 480: program ch0 = 2 (the sparse slot)
      0x00, 0xB0, 0x63, 0x14,              // tick 480: CC99 = 20  (loop start)
      0x00, 0x06, 0x7F,                    // tick 480: CC6 = 127 (running status; continuous)
      0x00, 0x90, 0x40, 0x50,              // tick 480: note on ch0 key 64 velocity 80
      0x83, 0x60, 0x90, 0x40, 0x00,        // tick 960: note off
      0x00, 0xB0, 0x63, 0x1E,              // tick 960: CC99 = 30  (loop end)
      0x00, 0xFF, 0x51, 0x07, 0xA1, 0x20,  // tick 960: FF 51 tempo 500,000 us
      0x00, 0xFF, 0x2F,                    // end of sequence
  };
  return buildSyntheticFf5PackEx(std::vector<std::uint8_t>(std::begin(events), std::end(events)));
}

// A VAB+SEQ pair in the FF1 Origins shape: the complete VAB (tables AND sample bodies) whose
// `total_size` lands exactly on the `pQES`. `events` is the byte stream after the SEQ header; the image
// is TRUNCATED right after it, so a malformed stream can be refused without trailing padding hiding it.
SyntheticPack buildSyntheticFf1Pack(const std::vector<std::uint8_t>& events) {
  constexpr std::size_t kVab = 0x10;
  constexpr std::size_t kTables = 0x20 + 0x800 + 512 + 512;  // ps = 1: 0x1020
  constexpr std::size_t kSampleBytes = 32;
  constexpr std::size_t kTotal = kTables + kSampleBytes;     // 0x1040
  const std::size_t seq = kVab + kTotal;
  const std::size_t imageSize = seq + 0x0F + events.size();
  SyntheticPack pack;
  pack.vma = 0x80010000;
  pack.image.assign(imageSize, 0);

  buildVabHeader(pack.image, kVab, static_cast<std::uint32_t>(kTotal), 1, 1, 1, 100, 64);
  // The valid program is slot 5: the tone block is packed in valid-program order, not by slot number.
  putProgram(pack.image, kVab + 0x20 + 5 * 16, 1, 100, 64);
  putTone(pack.image, kVab + 0x820 + 0, /*mode*/ 4, 127, 40, 62, 0, 0, 127, 2, 12, 0x80FF, 0x5FC7,
          1);
  putLe16(pack.image, kVab + 0x820 + 512 + 2, 4);  // VAG 1: 32 bytes
  putVagBody(pack.image, kVab + 0x820 + 512 + 512, /*loop*/ true);

  putMagic(pack.image, seq, "pQES");
  putBe32(pack.image, seq + 4, 1);
  putBe16(pack.image, seq + 8, 480);
  putBe24(pack.image, seq + 0x0A, 500000);  // 120 BPM
  pack.image[seq + 0x0D] = 1;
  pack.image[seq + 0x0E] = 4;
  std::copy(events.begin(), events.end(),
            pack.image.begin() + static_cast<std::ptrdiff_t>(seq + 0x0F));
  return pack;
}

// ---------------------------------------------------------------------------------------------------
// Report parsing: the importer states its counts as `key=value` tokens in the diagnostics, which is the
// only place PsxImportStats does not carry a field for (source program/CC/bend counts and the bend
// classification). The test sums them over the corpus, so a silently dropped class cannot hide.
// ---------------------------------------------------------------------------------------------------
int statValue(const std::vector<std::string>& lines, const std::string& key) {
  const std::string token = key + "=";
  for (const std::string& line : lines) {
    for (std::size_t at = line.find(token); at != std::string::npos; at = line.find(token, at + 1)) {
      const bool boundary = at == 0 || line[at - 1] == ' ' || line[at - 1] == '(';
      if (!boundary) continue;
      std::size_t pos = at + token.size();
      int value = 0;
      bool digits = false;
      while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
        value = value * 10 + (line[pos] - '0');
        ++pos;
        digits = true;
      }
      if (digits) return value;
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------------------------------
// Fixture loading
// ---------------------------------------------------------------------------------------------------

struct Loaded {
  bool ok = false;
  std::string detail;
  PsxImport import;
  std::vector<std::uint8_t> image;
  std::uint32_t imageVma = 0;
};

Loaded loadSong(const fs::path& file) {
  Loaded out;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    out.detail = std::string("chain: ") + akseq::base::codeName(chain.error.code);
    return out;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = "flatten: " + program.error.detail;
    return out;
  }
  out.image = std::move(program.value.image);
  out.imageVma = program.value.loadVma;
  auto imported = importSonySeq(out.image, out.imageVma);
  if (!imported.ok()) {
    out.detail = std::string("import: ") + akseq::base::codeName(imported.error.code) + " " +
                 imported.error.detail;
    return out;
  }
  out.import = std::move(imported.value);
  out.ok = true;
  return out;
}

struct CorpusTotals {
  int documents = 0;
  int notes = 0;
  int events = 0;
  int programs = 0;
  int controls = 0;
  int bends = 0;
  int tempos = 0;
  int loops = 0;
  int bendInaudible = 0;
  int bendVibrato = 0;
  int bendSlide = 0;
  int bendDropped = 0;
  int sampleBytes = 0;
  int overlaps = 0;
  int retriggers = 0;
  int unmatchedOffs = 0;
  int hangingNotes = 0;
  int toneMisses = 0;
  int invalidPrograms = 0;
  int droppedEvents = 0;
  int a4Steps = 0;
  int d8Steps = 0;
  int b4Arms = 0;
  int squareRuns = 0;
  int toneRecords = 0;  // articulations = source tone records, per song
  int lanes = 0;        // model lanes after overlap splitting (before any consolidation)
  int sourceChannels = 0;
  int tracks = 0;       // model tracks actually emitted
  int maxTracksOneSong = 0;
  int maxLanesOneSong = 0;
  int consolidatedDocs = 0;
};

void accumulate(CorpusTotals& totals, const PsxImport& song) {
  ++totals.documents;
  totals.events += statValue(song.stats.diagnostics, "events");
  totals.notes += statValue(song.stats.diagnostics, "notes");
  totals.programs += statValue(song.stats.diagnostics, "programs");
  totals.controls += statValue(song.stats.diagnostics, "controls");
  totals.bends += statValue(song.stats.diagnostics, "bends");
  totals.tempos += statValue(song.stats.diagnostics, "tempos");
  totals.loops += statValue(song.stats.diagnostics, "loops");
  totals.bendInaudible += statValue(song.stats.diagnostics, "inaudible");
  totals.bendVibrato += statValue(song.stats.diagnostics, "vibrato");
  totals.bendSlide += statValue(song.stats.diagnostics, "slide");
  totals.bendDropped += statValue(song.stats.diagnostics, "dropped");
  totals.sampleBytes += song.stats.sampleBytes;
  totals.overlaps += statValue(song.stats.diagnostics, "overlaps");
  totals.retriggers += statValue(song.stats.diagnostics, "retriggers");
  totals.unmatchedOffs += statValue(song.stats.diagnostics, "unmatched_offs");
  totals.hangingNotes += statValue(song.stats.diagnostics, "hanging");
  totals.toneMisses += statValue(song.stats.diagnostics, "tone_misses");
  totals.invalidPrograms += statValue(song.stats.diagnostics, "invalid_programs");
  totals.droppedEvents += song.stats.droppedEvents;
  totals.toneRecords += song.stats.programs;
  totals.a4Steps += statValue(song.stats.diagnostics, "a4");
  totals.d8Steps += statValue(song.stats.diagnostics, "d8");
  totals.b4Arms += statValue(song.stats.diagnostics, "b4");
  totals.squareRuns += statValue(song.stats.diagnostics, "square_runs");
  totals.lanes += song.stats.mergedLanes;
  totals.sourceChannels += song.stats.sourceTracks;
  totals.tracks += static_cast<int>(song.sequence.tracks.size());
  totals.maxTracksOneSong = std::max(totals.maxTracksOneSong,
                                     static_cast<int>(song.sequence.tracks.size()));
  totals.maxLanesOneSong = std::max(totals.maxLanesOneSong, song.stats.mergedLanes);
  if (song.stats.mergedLanes > static_cast<int>(song.sequence.tracks.size())) ++totals.consolidatedDocs;
}

// The audible half of the check: the imported bank and sequence rendered through the real Player. A
// conversion that is structurally perfect but silent (wrong sample addresses, a bank the Player cannot
// upload, durations the scheduler drops) fails here.
double renderRms(const PsxImport& song, double seconds) {
  constexpr int kSampleRate = 44100;
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
  options.loop = false;
  options.playbackSeconds = seconds;
  akseq::play::Player player(song.sequence, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t count = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, count);
    done += count;
  }
  double sum = 0.0;
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const double sample = static_cast<double>(stereo[frame * 2]);
    sum += sample * sample;
  }
  return frames > 0 ? std::sqrt(sum / static_cast<double>(frames)) : 0.0;
}

// ---------------------------------------------------------------------------------------------------
// THE FF9 EXPORT CHAIN
//
// The user's conversion target is the FF9 VERSION_3_2 driver, so a converted song has to survive its
// own export path: model -> `driver::OutputDriver "ff9"` (mapEffects + encodeV3Song) -> a text image ->
// `codec::akao::importFf9`. This is the same chain the Lead's end-to-end gate runs. Two properties are
// compared, and neither is allowed to be weakened:
//   * the reimported song carries at least as many notes as the model on every track (the reimport
//     unrolls loops, so it may carry more; it may never carry fewer), and
//   * the FIRST `model-note-count` notes of each reimported track have the SAME KEYS in the SAME ORDER
//     as the model's track. Absolute key = note-byte pitch class + 12 * octave state, so this also
//     checks the encoder's octave/transposition handling.
struct ChainRun {
  bool ok = false;
  std::string detail;
  int modelTracks = 0;
  int reimportTracks = 0;
  int modelNotes = 0;
  int reimportNotes = 0;
  int loopEndTick = -1;  // the model's 0xCA tick, or -1 when the song does not loop
  std::vector<std::vector<int>> modelKeys;
  std::vector<std::vector<int>> reimportKeys;
  // (key, tick) for the model's notes: the "first pass" comparison keeps only the notes of the model's
  // single written pass (through the loop end); the reimport unrolls the loop and adds passes after it.
  std::vector<std::vector<std::pair<int, int>>> modelKeyTicks;
};

std::vector<std::vector<int>> collectTrackKeys(const akseq::codec::akao::Sequence& sequence) {
  std::vector<std::vector<int>> keys;
  keys.reserve(sequence.tracks.size());
  for (const auto& track : sequence.tracks) {
    std::vector<int> trackKeys;
    for (const Event& event : track.events) {
      if (event.category == Category::Note) trackKeys.push_back(event.key);
    }
    keys.push_back(std::move(trackKeys));
  }
  return keys;
}

ChainRun runFf9Chain(const fs::path& file) {
  ChainRun out;
  Loaded song = loadSong(file);
  if (!song.ok) {
    out.detail = "import: " + song.detail;
    return out;
  }
  const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff9");
  if (writer == nullptr) {
    out.detail = "no ff9 output driver is registered";
    return out;
  }
  const std::vector<std::uint8_t> base(0xF0000, 0);
  akseq::driver::OutputRequest request;
  request.sequence = &song.import.sequence;
  request.bank = &song.import.bank;
  request.driverBase = base;
  request.sourceDriverId = song.import.game;
  auto encoded = writer->encode(request);
  if (!encoded.ok()) {
    out.detail = std::string("encode: ") + akseq::base::codeName(encoded.error.code) + " " +
                 encoded.error.detail;
    return out;
  }
  std::vector<std::uint8_t> image = base;
  image.insert(image.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
  auto back = akseq::codec::akao::importFf9(image, 0x80010000);
  if (!back.ok()) {
    out.detail = std::string("reimport: ") + akseq::base::codeName(back.error.code) + " " +
                 back.error.detail;
    return out;
  }
  out.modelKeys = collectTrackKeys(song.import.sequence);
  out.reimportKeys = collectTrackKeys(back.value.sequence);
  out.modelTracks = static_cast<int>(out.modelKeys.size());
  out.reimportTracks = static_cast<int>(out.reimportKeys.size());
  for (const auto& trackKeys : out.modelKeys) out.modelNotes += static_cast<int>(trackKeys.size());
  for (const auto& trackKeys : out.reimportKeys) out.reimportNotes += static_cast<int>(trackKeys.size());
  // The model's single written pass: the loop end is the 0xCA timeline point on every track.
  int loopEnd = -1;
  for (const auto& track : song.import.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == 0xCA) loopEnd = std::max(loopEnd, event.tick);
    }
  }
  out.loopEndTick = loopEnd;
  out.modelKeyTicks.reserve(song.import.sequence.tracks.size());
  for (const auto& track : song.import.sequence.tracks) {
    std::vector<std::pair<int, int>> trackKeys;
    for (const Event& event : track.events) {
      if (event.category == Category::Note) trackKeys.emplace_back(event.key, event.tick);
    }
    out.modelKeyTicks.push_back(std::move(trackKeys));
  }
  out.ok = true;
  return out;
}

// A tiny SMF-style writer for the synthetic SEQ bodies: delta VLQ (max 4 bytes) then the event bytes.
class SeqStream {
 public:
  void wait(int ticks) { pending_ += ticks; }
  void program(int channel, int value) {
    flush();
    bytes_.push_back(static_cast<std::uint8_t>(0xC0 | (channel & 0x0F)));
    bytes_.push_back(static_cast<std::uint8_t>(value & 0x7F));
  }
  void noteOn(int channel, int key, int velocity) {
    flush();
    bytes_.push_back(static_cast<std::uint8_t>(0x90 | (channel & 0x0F)));
    bytes_.push_back(static_cast<std::uint8_t>(key & 0x7F));
    bytes_.push_back(static_cast<std::uint8_t>(velocity & 0x7F));
  }
  void noteOff(int channel, int key) {
    flush();
    bytes_.push_back(static_cast<std::uint8_t>(0x90 | (channel & 0x0F)));
    bytes_.push_back(static_cast<std::uint8_t>(key & 0x7F));
    bytes_.push_back(0);
  }
  void control(int channel, int controller, int value) {
    flush();
    bytes_.push_back(static_cast<std::uint8_t>(0xB0 | (channel & 0x0F)));
    bytes_.push_back(static_cast<std::uint8_t>(controller & 0x7F));
    bytes_.push_back(static_cast<std::uint8_t>(value & 0x7F));
  }
  void bend(int channel, int value14) {
    flush();
    bytes_.push_back(static_cast<std::uint8_t>(0xE0 | (channel & 0x0F)));
    bytes_.push_back(static_cast<std::uint8_t>(value14 & 0x7F));
    bytes_.push_back(static_cast<std::uint8_t>((value14 >> 7) & 0x7F));
  }
  void end() {
    flush();
    bytes_.push_back(0xFF);
    bytes_.push_back(0x2F);
  }
  [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }

 private:
  void flush() {
    int value = pending_;
    pending_ = 0;
    std::uint8_t groups[4] = {0, 0, 0, 0};
    int count = 0;
    groups[count++] = static_cast<std::uint8_t>(value & 0x7F);
    value >>= 7;
    while (value > 0 && count < 4) {
      groups[count++] = static_cast<std::uint8_t>((value & 0x7F) | 0x80);
      value >>= 7;
    }
    while (count > 0) bytes_.push_back(groups[--count]);
  }
  std::vector<std::uint8_t> bytes_;
  int pending_ = 0;
};

// A looped two-block VAG body holding ONE cycle of a 1575 Hz sine (28 samples = 44100/1575), encoded by
// the project's own SPU encoder: the body the render checks below play through the real Player.
std::vector<std::uint8_t> makeSineVagBody() {
  constexpr int kCycles = 8;  // a whole-sample loop of 8 cycles: 224 samples / 8 PSX blocks
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(28 * kCycles), 0);
  for (int i = 0; i < 28 * kCycles; ++i) {
    const double value = std::sin(6.283185307179586 * static_cast<double>(i % 28) / 28.0) * 12000.0;
    pcm[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(std::lround(value));
  }
  const akseq::play::AdpcmStream encoded = akseq::play::encodeSpuAdpcm(pcm, 0);
  return encoded.blocks;
}

// The model's pitch events, in order: A4 (whole-semitone instant step), D8 (fractional residual),
// B4/B5/B6 (vibrato arming/depth/off).
std::vector<const Event*> collectPitchEvents(const PsxImport& song) {
  std::vector<const Event*> events;
  for (const auto& track : song.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == 0xA4 || event.opcode == 0xD8 || event.opcode == 0xB4 ||
          event.opcode == 0xB5 || event.opcode == 0xB6) {
        events.push_back(&event);
      }
    }
  }
  return events;
}

int statToken(const PsxImport& song, const std::string& key) {
  return statValue(song.stats.diagnostics, key);
}

// Render the imported model through the real Player and return the LEFT channel.
std::vector<std::int16_t> renderLeft(const PsxImport& song, double seconds) {
  constexpr int kSampleRate = 44100;
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
  options.loop = false;
  options.playbackSeconds = seconds;
  akseq::play::Player player(song.sequence, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t count = std::min<std::size_t>(512, frames - done);
    player.render(stereo.data() + done * 2, count);
    done += count;
  }
  std::vector<std::int16_t> left(frames, 0);
  for (std::size_t i = 0; i < frames; ++i) left[i] = stereo[i * 2];
  return left;
}

// The model-side invariants every converted song must satisfy.
bool checkSongModel(const PsxImport& song, std::string& failure) {
  if (song.sequence.ppqn != 48) {
    failure = "ppqn is not 48";
    return false;
  }
  if (song.sequence.tracks.empty()) {
    failure = "no model tracks";
    return false;
  }
  if (song.bank.articulations.empty() || song.bank.samples.empty()) {
    failure = "empty bank";
    return false;
  }
  if (static_cast<int>(song.bank.articulations.size()) != song.stats.programs) {
    failure = "articulation count differs from stats.programs";
    return false;
  }
  std::size_t notes = 0;
  const bool loopingSong = song.stats.loops > 0;
  for (const auto& track : song.sequence.tracks) {
    if (!track.reachedEnd) {
      failure = "a track did not reach its End event";
      return false;
    }
    bool hasEnd = false;
    int loopStartsSeen = 0;
    int loopEndsSeen = 0;
    const Event* previousNote = nullptr;
    for (const Event& event : track.events) {
      if (event.category == Category::Note) {
        ++notes;
        if (event.duration <= 0) {
          failure = "a note has a non-positive duration";
          return false;
        }
        if (event.key < 0 || event.key > 127) {
          failure = "a note key is outside 0..127";
          return false;
        }
        if ((event.opcode & 0x7F) > 0x83) {
          failure = "a note opcode is not a legal VERSION_1_0 note byte";
          return false;
        }
        // THE OVERLAP-LANE CONTRACT: after the lane split a model track is monophonic, so a note may not
        // start before the previous note on the same track has ended. Touching is legal: the driver keys
        // the next note on at the previous note's release frame.
        if (previousNote != nullptr &&
            event.tick < previousNote->tick + previousNote->duration) {
          failure = "two notes overlap on one model track (the lane split failed)";
          return false;
        }
        previousNote = &event;
      } else if (event.category == Category::End) {
        hasEnd = true;
      } else if (event.opcode == 0xA1) {
        if (event.operand < 0 ||
            static_cast<std::size_t>(event.operand) >= song.bank.articulations.size()) {
          failure = "an emitted program names no bank articulation";
          return false;
        }
      } else if (event.opcode == 0xC8) {
        ++loopStartsSeen;
      } else if (event.opcode == 0xCA) {
        ++loopEndsSeen;
      }
    }
    if (!hasEnd) {
      failure = "a track has no 0xA0 End";
      return false;
    }
    // Loop markers are TIMELINE points, not per-channel events: every lane gets the C8/CA pair.
    if (loopingSong && (loopStartsSeen != 1 || loopEndsSeen != 1)) {
      failure = "a track does not carry exactly one C8/CA loop pair";
      return false;
    }
    if (!loopingSong && (loopStartsSeen != 0 || loopEndsSeen != 0)) {
      failure = "a track carries loop markers in a song with no loop";
      return false;
    }
  }
  if (notes != static_cast<std::size_t>(song.stats.notes)) {
    failure = "the note tally differs from the model's notes";
    return false;
  }
  if (notes != song.sequence.noteCount) {
    failure = "the model's noteCount differs from its notes";
    return false;
  }
  for (const auto& articulation : song.bank.articulations) {
    if (articulation.spuStart < song.bank.spuDest ||
        articulation.spuStart >= song.bank.spuDest + song.bank.sampleSize) {
      failure = "an articulation's sample start is outside the bank's section";
      return false;
    }
    if (articulation.spuStart % 16 != 0 || articulation.spuLoop % 16 != 0) {
      failure = "an articulation address is not 16-byte aligned";
      return false;
    }
  }
  return true;
}

}  // namespace

int main() {
  using namespace akseq::codec::psx;
  std::printf("ps1seq_import: Sony PSY-Q SEQ+VAB (FF5 PSX, FF1 Origins) -> FF7 model + synthesized bank\n");

  // --- [1] detection and refusal -----------------------------------------------------------------
  {
    std::printf("[1] detection and refusal\n");
    check(!looksLikeSonySeqImage({}, 0), "an empty buffer is not a Sony SEQ+VAB pack");
    const std::vector<std::uint8_t> tiny(64, 0);
    check(!looksLikeSonySeqImage(tiny, 0x80010000), "a 64-byte buffer is not a pack");
    check(sonySeqGameId(tiny, 0x80010000).empty(), "a 64-byte buffer names no game");
    const auto emptyImport = importSonySeq({}, 0);
    check(!emptyImport.ok() && emptyImport.error.code == akseq::base::Code::TooSmall,
          "importSonySeq refuses an empty image with TooSmall");
    const std::vector<std::uint8_t> foreign(0x2000, 0);
    check(!looksLikeSonySeqImage(foreign, 0x80010000), "a zero-filled image is not a pack");
    const auto refused = importSonySeq(foreign, 0x80010000);
    check(!refused.ok(), "importSonySeq refuses an image with no pBAV/pQES pack");
    check(refused.error.code == akseq::base::Code::NoSequence, "the refusal is NoSequence");
  }

  // --- [2] a synthetic FF5 pack, field by field --------------------------------------------------
  {
    std::printf("[2] a synthetic FF5 PSX pack: descriptor, VAB v7 tables, SEQ v1, bank\n");
    const SyntheticPack pack = buildSyntheticFf5Pack();
    check(looksLikeSonySeqImage(pack.image, pack.vma), "the synthetic pack is detected");
    check(sonySeqGameId(pack.image, pack.vma) == "ff5psx", "detection names the FF5 packaging");
    const auto imported = importSonySeq(pack.image, pack.vma);
    check(imported.ok(), "the synthetic FF5 pack imports" +
                             (imported.ok() ? std::string() : ": " + imported.error.detail));
    if (imported.ok()) {
      const PsxImport& song = imported.value;
      check(song.game == "ff5psx", "the decode reports the ff5psx driver id");
      check(song.family == "sony-seq", "the decode reports the sony-seq family");
      check(song.hasBank, "the decode built a bank");
      check(song.stats.sourceTracks == 1, "one channel carries the synthetic song's events");
      check(song.stats.keptTracks == 1, "the channel becomes one model track");
      check(song.stats.sourceEvents == 11, "eleven source events are walked");
      check(song.stats.notes == 2, "both note-ons are emitted");
      check(song.sequence.tracks.size() == 1, "the model has one track");
      check(song.sequence.trackBits == 1, "the header track mask names one track");
      check(song.stats.programs == 2, "one articulation per tone record (two records)");
      check(song.stats.samples == 2, "both VAG bodies are copied");
      check(song.stats.sampleBytes == 64, "the bank carries the two 32-byte bodies");
      check(song.bank.samples.size() == 64, "the bank's sample section is 64 bytes");
      check(song.stats.tempoEvents == 2, "the header tempo and the FF 51 become two 0xE8 events");
      check(song.stats.loops == 1, "the CC99 loop pair is converted");
      // THE SYNTHETIC PACK HAS NO PSF HOST CONFIG, so the AKAO default reverb template (Hall, 4) applies
      // rather than the model being left dry (the user: "they all need to use the Akao default reverb
      // templates", 2026-10-20).
      check(song.sequence.reverbType == 4,
            "a pack with no host reverb config takes the AKAO default template (Hall, 4)");
      // The two notes: key 60 with program 0's tone, key 64 with the SPARSE slot 2's tone (block 1).
      std::vector<const Event*> notes;
      std::vector<const Event*> programs;
      std::vector<const Event*> tempos;
      std::vector<const Event*> loops;
      for (const auto& track : song.sequence.tracks) {
        for (const Event& event : track.events) {
          if (event.category == Category::Note) notes.push_back(&event);
          if (event.opcode == 0xA1) programs.push_back(&event);
          if (event.opcode == 0xE8) tempos.push_back(&event);
          if (event.opcode == 0xC8 || event.opcode == 0xCA) loops.push_back(&event);
        }
      }
      check(notes.size() == 2, "the model carries two note events");
      if (notes.size() == 2) {
        check(notes[0]->key == 60 && notes[0]->duration == 48,
              "the first note is key 60 for 480 source ticks = 48 model ticks");
        check(notes[1]->key == 64 && notes[1]->duration == 48,
              "the second note is key 64 for 48 model ticks");
        check(notes[0]->tick == 0 && notes[1]->tick == 48, "the note ticks are 0 and 48");
      }
      check(programs.size() == 2, "two baked 0xA1 program changes");
      if (programs.size() == 2) {
        check(programs[0]->operand == 0, "the first note selects tone record 0");
        check(programs[1]->operand == 1,
              "the program-2 note selects tone record 1 (packed valid-program order)");
      }
      check(tempos.size() == 2, "two tempo events");
      if (tempos.size() == 2) {
        const int headerPeriod = tempos[0]->raw[0] | (tempos[0]->raw[1] << 8);
        check(headerPeriod == 30315, "424,929 us -> 141 BPM -> FF7 period 30,315");
        const int changePeriod = tempos[1]->raw[0] | (tempos[1]->raw[1] << 8);
        check(changePeriod == 25800, "500,000 us -> 120 BPM -> FF7 period 25,800");
        check(tempos[1]->tick == 96, "the tempo change lands on its own tick");
      }
      check(loops.size() == 2, "the loop becomes a 0xC8/0xCA pair");
      if (loops.size() == 2) {
        check(loops[0]->opcode == 0xC8 && loops[0]->tick == 48, "the loop starts at model tick 48");
        check(loops[1]->opcode == 0xCA && loops[1]->tick == 96, "the loop ends at model tick 96");
      }
      check(song.sequence.tracks[0].loops, "the model track records its loop");
      // The bank: tone 0 = unity key 60, shifted by 0, with the tone's raw ADSR words and a loop at
      // block 1; tone 1 = unity key 67, shift 127 (up, ~99.2 cents), one-shot.
      const auto& art0 = song.bank.articulations[0];
      const auto& art1 = song.bank.articulations[1];
      check(art0.unityKey == 60 && art1.unityKey == 67, "the tone center becomes the unity key");
      check(art1.fineTuneCents == 99, "shift 127 is +99 cents (128 units = one semitone, upward)");
      check(art0.adsr.attackExponential && art0.adsr.sustainLevel == 0x0F,
            "the tone's raw ADSR1 words reach the bank register");
      check(art0.spuLoop == art0.spuStart + 16,
            "the looped body's loop is the flagged ADPCM block");
      check(art1.spuLoop == art1.spuStart, "the one-shot body's loop equals its start");
      check(song.stats.expressionEvents > 0, "velocity is baked into the expression lane");
      check(song.stats.reverbEvents == 2,
            "both tone reverb flags are baked (C2 for the reverb tone, C3 for the dry one)");
      check(song.stats.panEvents >= 1, "the tone pan is baked as 0xAA");
      // The instrument rows and the program -> source-program projection.
      check(song.instrumentRows.size() == 2, "one instrument row per VAB program");
      check(song.sourceInstruments.hasInstrumentSet, "the source instrument set is exposed");
      check(song.sourceInstruments.instruments.size() == 2, "two source instruments");
      check(song.programRow.size() == song.bank.articulations.size(),
            "programRow is parallel to the bank");
      check(song.programArtIds.size() == song.bank.articulations.size(),
            "programArtIds is parallel to the bank");
      if (song.programRow.size() == 2) {
        check(song.programRow[0] == 0 && song.programRow[1] == 2,
              "the bank programs map back to source program slots 0 and 2");
      }
    }
  }

  // --- [2b] a pack whose shared ff5.psflib bank is missing is refused -----------------------------
  {
    // The same FF5 pack with no ff5.psflib image under it: the overlay alone. The VAB tables are
    // complete but the 215,712-byte bank at 0x80120000 does not exist, so the importer must refuse
    // rather than build a silent bank.
    SyntheticPack truncated = buildSyntheticFf5Pack();
    truncated.image.resize(0x2000);
    std::printf("[2b] an FF5 overlay without its psflib is refused\n");
    const auto imported = importSonySeq(truncated.image, truncated.vma);
    check(!imported.ok(), "an FF5 pack with no shared sample bank is refused");
    check(imported.error.code == akseq::base::Code::NoSequence,
          "the refusal is NoSequence (the .psflib did not resolve)");
  }

  // --- [3] a synthetic FF1 Origins pack and the malformed-event refusals --------------------------
  {
    std::printf("[3] a synthetic FF1 Origins pack and malformed streams\n");
    // One note on program slot 5, then end. The image ends right after FF 2F.
    const std::vector<std::uint8_t> goodEvents = {
        0x00, 0xC0, 0x05,              // program ch0 = slot 5
        0x00, 0x90, 0x3E, 0x7F,        // note on key 62 velocity 127
        0x83, 0x60, 0x90, 0x3E, 0x00,  // note off at 480
        0x00, 0xFF, 0x2F,              // end
    };
    const SyntheticPack pack = buildSyntheticFf1Pack(goodEvents);
    check(looksLikeSonySeqImage(pack.image, pack.vma), "the synthetic FF1 pack is detected");
    check(sonySeqGameId(pack.image, pack.vma) == "ff1psx",
          "detection names the FF1 packaging (total_size lands on pQES)");
    const auto imported = importSonySeq(pack.image, pack.vma);
    check(imported.ok(), "the synthetic FF1 pack imports" +
                             (imported.ok() ? std::string() : ": " + imported.error.detail));
    if (imported.ok()) {
      const PsxImport& song = imported.value;
      check(song.game == "ff1psx", "the decode reports the ff1psx driver id");
      check(song.stats.notes == 1, "the FF1 note-on is emitted");
      check(song.bank.articulations.size() == 1, "one articulation from the one tone record");
      check(song.bank.samples.size() == 32, "the VAB's inline sample body is copied");
      check(song.bank.articulations[0].unityKey == 62, "the tone center is the unity key");
      check(song.bank.articulations[0].fineTuneCents == 0, "shift 0 is no fine tune");
      check(song.stats.samples == 1, "one copied VAG");
      check(song.sequence.reverbType == 4,
            "FF1 Origins has no host reverb config, so the AKAO default template (Hall, 4) is applied");
    }

    // (a) A truncated note: the image ends inside the note's operands.
    {
      const SyntheticPack bad = buildSyntheticFf1Pack({0x00, 0x90, 0x3E});
      const auto result = importSonySeq(bad.image, bad.vma);
      check(!result.ok(), "a truncated note event is refused");
      check(result.error.code == akseq::base::Code::CorruptHeader,
            "the truncated note is CorruptHeader");
      check(result.error.offset != 0, "the refusal names the byte offset");
    }
    // (b) A status byte the format does not define (0xA0 poly aftertouch), after a legal first event.
    {
      const SyntheticPack bad =
          buildSyntheticFf1Pack({0x00, 0xC0, 0x05, 0x00, 0xA0, 0x3C, 0x40});
      const auto result = importSonySeq(bad.image, bad.vma);
      check(!result.ok(), "a status byte that is not an event is refused");
      check(result.error.code == akseq::base::Code::UnknownOpcode,
            "the bad status is UnknownOpcode");
    }
    // (b2) A stream whose FIRST event is not a legal SEQ start is refused by the pack-level detection
    // before the decoder runs: the structural locator must not claim an implausible pQES.
    {
      const SyntheticPack bad = buildSyntheticFf1Pack({0x00, 0x40, 0x00, 0x00});
      const auto result = importSonySeq(bad.image, bad.vma);
      check(!result.ok(), "an implausible event stream start is refused");
      check(result.error.code == akseq::base::Code::NoSequence,
            "the implausible stream start is refused at the pack level (NoSequence)");
    }
    // (c) An unknown meta event.
    {
      const SyntheticPack bad = buildSyntheticFf1Pack({0x00, 0xFF, 0x60});
      const auto result = importSonySeq(bad.image, bad.vma);
      check(!result.ok(), "an unknown meta event is refused");
      check(result.error.code == akseq::base::Code::UnknownOpcode,
            "the unknown meta is UnknownOpcode");
    }
    // (d) A stream that ends without FF 2F.
    {
      const SyntheticPack bad = buildSyntheticFf1Pack({0x00, 0xC0, 0x05});
      const auto result = importSonySeq(bad.image, bad.vma);
      check(!result.ok(), "a stream that ends without FF 2F is refused");
      check(result.error.code == akseq::base::Code::CorruptHeader,
            "the missing end is CorruptHeader");
    }
    // (e) A VAB whose declared total_size does not land on its sequence: not a pack at all.
    {
      SyntheticPack bad = buildSyntheticFf1Pack({0x00, 0xFF, 0x2F});
      putLe32(bad.image, 0x10 + 0x0C, 0x1234);  // break total_size
      const auto result = importSonySeq(bad.image, bad.vma);
      check(!result.ok(), "a VAB whose declared size misses the sequence is refused");
      check(result.error.code == akseq::base::Code::NoSequence,
            "the broken packaging is NoSequence");
    }
  }

  // --- [3b] THE MEASURED MODULATION / PITCH / SLUR LAW -------------------------------------------
  //
  // Every case here is a synthetic FF5 pack whose SEQ sends what a MIDI file would send, imported the
  // same way a fixture is. The expected model events are the measured law (scratch/pxresearch/impl_
  // sonyseq/measure_mod.py + measure/trace/): the driver has NO LFO and NO slur, its only pitch
  // modulation is the bend wheel, the wheel is applied INSTANTLY, it is per-PROGRAM, and RPN 0 sets the
  // sensitivity. The model carries the wheel with instant A4 whole-semitone steps + D8 fractional
  // residual, or a B4/B5/B6 vibrato approximation for periodic runs - and drops nothing.
  {
    std::printf("[3b] measured modulation law: inert controllers, RPN 0, instant bend steps\n");
    // (a) Controllers and NRPN attributes the retail driver ignores stay INERT, and are counted.
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      stream.wait(60);
      for (const int controller : {1, 5, 64, 65, 76, 91, 121}) {
        stream.control(0, controller, 127);
      }
      stream.control(0, 99, 1);   // NRPN Data1 = attribute "mode"
      stream.control(0, 98, 16);  // Data2 = all tones
      stream.control(0, 6, 1);    // Data3 = Vibrate (manual: parameters "not currently supported")
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the inert-controller pack imports");
      if (imported.ok()) {
        const PsxImport& song = imported.value;
        check(collectPitchEvents(song).empty(),
              "CC1/5/64/65/76/91/121 and the NRPN vibrate mode produce NO modulation event");
        check(song.stats.droppedEvents == 7,
              "the seven measured-inert controllers are counted as dropped, not silent");
        check(statToken(song, "d8") == 0 && statToken(song, "a4") == 0,
              "no bend was sent, so no A4/D8 event exists");
        bool namedLaw = false;
        for (const std::string& line : song.stats.diagnostics) {
          if (line.rfind("no driver LFO and no slur:", 0) == 0) namedLaw = true;
        }
        check(namedLaw, "the report names the measured no-LFO/no-slur law");
      }
    }
    // (b) RPN 0 = pitch-bend sensitivity: the tone's 2-semitone range becomes the RPN value.
    {
      const auto makePack = [](bool rpn) {
        SeqStream stream;
        stream.program(0, 0);
        stream.wait(10);
        stream.noteOn(0, 60, 100);
        stream.wait(240);
        if (rpn) {
          stream.control(0, 101, 0);  // RPN MSB
          stream.control(0, 100, 0);  // RPN LSB -> RPN 0
          stream.control(0, 6, 12);   // sensitivity = 12 semitones
        }
        stream.bend(0, 16383);  // full up
        stream.wait(240);
        stream.noteOff(0, 60);
        stream.end();
        return stream.bytes();
      };
      const SyntheticPack plainPack = buildSyntheticFf5PackEx(makePack(false));
      const SyntheticPack rpnPack = buildSyntheticFf5PackEx(makePack(true));
      const auto plain = importSonySeq(plainPack.image, plainPack.vma);
      const auto rpn = importSonySeq(rpnPack.image, rpnPack.vma);
      check(plain.ok() && rpn.ok(), "the plain and RPN-0 bend packs import");
      if (plain.ok() && rpn.ok()) {
        const std::vector<const Event*> plainPitch = collectPitchEvents(plain.value);
        const std::vector<const Event*> rpnPitch = collectPitchEvents(rpn.value);
        bool plainStep2 = false;
        for (const Event* event : plainPitch) {
          if (event->opcode == 0xA4 && static_cast<std::int8_t>(event->raw[1]) == 2) plainStep2 = true;
        }
        check(plainStep2, "the tone's own 2-semitone range gives an instant +2 semitone A4 step");
        bool rpnStep12 = false;
        for (const Event* event : rpnPitch) {
          if (event->opcode == 0xA4 && static_cast<std::int8_t>(event->raw[1]) == 12) rpnStep12 = true;
        }
        check(rpnStep12, "RPN 0 = 12 gives an instant +12 semitone A4 step (measured override)");
        check(statToken(rpn.value, "d8") == 0 && statToken(rpn.value, "a4") == 1,
              "a 12-semitone step needs no fractional residual");
        check(static_cast<std::int8_t>(plainPitch.empty() ? 0 : plainPitch.front()->raw[0]) == 1,
              "the A4 step is INSTANT (length 1), matching the measured register step");
        bool namedRpn = false;
        for (const std::string& line : rpn.value.stats.diagnostics) {
          if (line.rfind("RPN 0 pitch-bend sensitivity: 1 event(s)", 0) == 0) namedRpn = true;
        }
        check(namedRpn, "the report names the measured RPN 0 law");
      }
    }
    // (c) A centre bend moves nothing and is classified inaudible.
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      stream.wait(120);
      stream.bend(0, 8192);  // centre
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the centre-bend pack imports");
      if (imported.ok()) {
        check(collectPitchEvents(imported.value).empty(), "a centre bend emits no pitch event");
        check(statToken(imported.value, "inaudible") == 1 && statToken(imported.value, "slide") == 0,
              "the centre bend is classified inaudible");
        check(imported.value.stats.droppedEvents == 0, "nothing is dropped for a centre bend");
      }
    }
    // (d) A sub-semitone one-shot step: A4 +1 whole semitone plus the D8 residual that lands on the
    // Player's 1/16-semitone grid (measured instantaneous staircase; the 6.25-cent residual grid).
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      stream.wait(120);
      stream.bend(0, 8192 + 1024);  // 0.25 of the 2-semitone range = +25 cents
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the sub-semitone bend pack imports");
      if (imported.ok()) {
        const std::vector<const Event*> pitch = collectPitchEvents(imported.value);
        const Event* step = nullptr;
        const Event* tuning = nullptr;
        for (const Event* event : pitch) {
          if (event->opcode == 0xA4) step = event;
          if (event->opcode == 0xD8) tuning = event;
        }
        check(step != nullptr && tuning != nullptr,
              "a sub-semitone gesture is carried by an A4 step PLUS a D8 residual");
        if (step != nullptr && tuning != nullptr) {
          check(step->tick == tuning->tick, "both events land on the source bend tick");
          const int stepSemitones = static_cast<std::int8_t>(step->raw[1]);
          const int residualRaw = static_cast<std::int8_t>(tuning->raw[0]);
          const double appliedCents =
              static_cast<double>(stepSemitones) * 100.0 +
              static_cast<double>(std::lround(static_cast<double>(residualRaw) * 1.5)) / 16.0 * 100.0;
          check(std::abs(appliedCents - 25.0) <= 3.2,
                "A4+D8 reproduce the +25 cent target on the Player's grid");
          check(statToken(imported.value, "d8") == 1, "the D8 residual is counted once");
        }
        check(static_cast<int>(pitch.size()) == 2, "the carried slide is exactly A4 + D8");
        check(imported.value.stats.droppedEvents == 0, "the sub-semitone event is no longer dropped");
      }
    }
    // (e) A periodic square wobble becomes B4 with the SQUARE form (measured wave-form selection).
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      for (int i = 0; i < 8; ++i) {
        stream.wait(120);
        stream.bend(0, i % 2 == 0 ? 7000 : 9400);
      }
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the square-wobble pack imports");
      if (imported.ok()) {
        const Event* arm = nullptr;
        const Event* depth = nullptr;
        const Event* off = nullptr;
        for (const Event* event : collectPitchEvents(imported.value)) {
          if (event->opcode == 0xB4) arm = event;
          if (event->opcode == 0xB5) depth = event;
          if (event->opcode == 0xB6) off = event;
        }
        check(arm != nullptr && depth != nullptr && off != nullptr,
              "a periodic wobble becomes B4/B5/B6 vibrato");
        if (arm != nullptr && depth != nullptr) {
          check(arm->raw[2] == 1, "the wave-form operand is the SQUARE form (LFO_FORM_01)");
          check(depth->raw[0] > 0, "the depth operand is non-zero");
          // The rate operand must reproduce the streamed run's own frequency through the SHAPE's own
          // loop length. The old code used 6.25/hz for every shape, which on this square run gave
          // ~61 Hz instead of ~4 Hz: the user's "the vibrato is missing" on FF5 PSX.
          const double squareHz = akseq::play::lfoRateHzForCode(arm->raw[1], 1);
          check(squareHz >= 3.0 && squareHz <= 8.0,
                "the square rate operand plays the streamed run's ~4-5 Hz, not the shape-blind law's 61 Hz");
        }
        std::printf("  square wobble classified: vibrato=%lld slide=%lld\n",
                    static_cast<long long>(statToken(imported.value, "vibrato")),
                    static_cast<long long>(statToken(imported.value, "slide")));
        check(statToken(imported.value, "vibrato") >= 6 && statToken(imported.value, "slide") <= 2,
              "the wobble body is classified vibrato (the two edge events stay slide)");
        check(statToken(imported.value, "square_runs") == 1,
              "the report says one SQUARE vibrato run was carried");
      }
    }
    // (f) A repeating triangle wobble (regular 300-unit ramps up and down, three cycles at a real
    //     vibrato rate) selects the TRIANGLE form. NOT a single up-and-back: that is a bend, not a
    //     vibrato, and case (h) below is the guard for it (the old classifier called any one reversal a
    //     vibrato, which is how FF5 slurs turned into warbles).
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      int value = 7000;
      int direction = 1;
      for (int i = 0; i < 40; ++i) {
        stream.wait(20);
        stream.bend(0, value);
        value += 300 * direction;
        if (value >= 8200) {
          value = 8200;
          direction = -1;
        } else if (value <= 5800) {
          value = 5800;
          direction = 1;
        }
      }
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the triangle-wobble pack imports");
      if (imported.ok()) {
        const Event* arm = nullptr;
        for (const Event* event : collectPitchEvents(imported.value)) {
          if (event->opcode == 0xB4) arm = event;
        }
        std::printf("  triangle wobble probe: arm=%s shape=%d vibrato=%lld triangle_runs=%lld\n",
                    arm != nullptr ? "yes" : "no", arm != nullptr ? static_cast<int>(arm->raw[2]) : -1,
                    static_cast<long long>(statToken(imported.value, "vibrato")),
                    static_cast<long long>(statToken(imported.value, "triangle_runs")));
        check(arm != nullptr && arm->raw[2] == 9,
              "the wave-form operand is the TRIANGLE form (LFO_FORM_09)");
        if (arm != nullptr) {
          const double triangleHz = akseq::play::lfoRateHzForCode(arm->raw[1], 9);
          check(triangleHz >= 3.0 && triangleHz <= 8.0,
                "the triangle rate operand uses the triangle's 16-entry loop length (3-8 Hz)");
        }
        check(statToken(imported.value, "triangle_runs") == 1,
              "the report says one TRIANGLE vibrato run was carried");
      }
    }
    // (h) A single up-and-back bend is a SLUR GESTURE, not a vibrato: it must be carried as A4/D8
    //     movement (a pitch bend the user can see), with no B4 arm at all. This is the regression guard
    //     for "the vibrato is erroring out during the parts where there's supposed to be slurs".
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      for (const int value : {8192, 9000, 10000, 11000, 8000, 8192}) {
        stream.wait(120);
        stream.bend(0, value);
      }
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes(), 6, 6);
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the single-bend slur pack imports");
      if (imported.ok()) {
        bool hasArm = false;
        int a4 = 0;
        int d8 = 0;
        for (const Event* event : collectPitchEvents(imported.value)) {
          if (event->opcode == 0xB4) hasArm = true;
          if (event->opcode == 0xA4) ++a4;
          if (event->opcode == 0xD8) ++d8;
        }
        check(!hasArm, "a single up-and-back bend arms no vibrato (it is a slur/bend, not a vibrato)");
        check(a4 + d8 > 0, "the single bend is carried as A4/D8 pitch movement");
        check(statToken(imported.value, "vibrato") == 0,
              "the single bend's events are classified slide, not vibrato");
      }
    }
    // (g) A one-shot ramp is carried as instant A4 steps (no glides), and nothing is dropped.
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      for (const int value : {8192 + 2048, 8192 + 4096, 8192 + 6144, 16383}) {
        stream.wait(120);
        stream.bend(0, value);
      }
      stream.wait(240);
      stream.noteOff(0, 60);
      stream.end();
      // The tone is patched to a 6-semitone range so the ramp covers 6 semitones.
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes(), 6, 6);
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the six-semitone-ramp pack imports");
      if (imported.ok()) {
        int semitones = 0;
        int steps = 0;
        bool instant = true;
        for (const Event* event : collectPitchEvents(imported.value)) {
          if (event->opcode != 0xA4) continue;
          ++steps;
          if (event->raw[0] != 1) instant = false;
          semitones += static_cast<std::int8_t>(event->raw[1]);
        }
        check(steps >= 3, "the six-semitone ramp is carried by several A4 steps");
        check(instant, "every A4 step is instant (length 1), matching the measured staircase");
        check(semitones == 6, "the A4 steps add up to the ramp's six whole semitones");
        check(imported.value.stats.droppedEvents == 0, "the ramp's events are all carried");
      }
    }
  }

  // --- [3b2] THE TWO FF5 MODULATION DEFECTS THE USER HEARD -----------------------------------------
  //   (1) "the vibrato is missing": the B4 rate code must reproduce the streamed run's frequency
  //       through the SHAPE's loop length. 103's vibrato is a ~50-cent triangle at ~4.5 Hz (oracle
  //       PITCH alternates 3438/3458 every ~110 ms); the old shape-blind law gave code 1, which plays
  //       15.2 Hz for shape 9 - roughness, not vibrato.
  //   (2) "slurs aren't playing / no pitch bend parsed": 218's ending ramp+hold gestures are slurs with
  //       a streamed dither, not vibratos; their moving centre must be carried as A4/D8 movement while
  //       the fast alternation stays a B4 arm. Before the fix the whole gesture was one B4 (a giant
  //       warble) and the slur was absent.
  {
    std::printf("[3b2] FF5 vibrato rate and slur-under-vibrato carries\n");
    const fs::path ff5Fixture(AKSEQ_FF5PSX_DIR);
    Loaded vib = loadSong(ff5Fixture / "103 Four Valiant Hearts.psf");
    check(vib.ok, "103 imports for the vibrato-rate check");
    if (vib.ok) {
      const Event* arm = nullptr;
      const Event* depth = nullptr;
      for (const Event* event : collectPitchEvents(vib.import)) {
        if (event->opcode == 0xB4 && arm == nullptr) arm = event;
        if (event->opcode == 0xB5 && arm != nullptr && depth == nullptr) depth = event;
      }
      check(arm != nullptr && depth != nullptr, "103 carries a B4 arm and a B5 depth");
      if (arm != nullptr && depth != nullptr) {
        const double hz = akseq::play::lfoRateHzForCode(arm->raw[1], arm->raw[2]);
        check(hz >= 3.0 && hz <= 7.0,
              "103's B4 rate reproduces the source's ~4.5 Hz through the shape's own loop length");
        const int d = depth->raw[0];
        const bool coarse = (d & 0x80) != 0;
        const int depth16 = coarse ? (d & 0x7F) * 32 : ((d & 0x7F) * 15) / 8;
        const double cents = 1200.0 * std::log2(1.0 + static_cast<double>(depth16) / 4096.0);
        check(cents >= 3.0 && cents <= 30.0,
              "103's B5 depth gives the source's +/-10-cent swing, not the whole run's range");
      }
      // The audible half: render 103 through the real Player and read the SPU pitch register of the
      // track that carries the vibrato. The oracle's PITCH alternates 3438/3458 in the same passage,
      // so the register must actually swing by ~20 cents there (not sit flat, as it did when the rate
      // law was shape-blind and the LFO ran at ~61 Hz, or when no B4 arm existed at all).
      std::size_t vibratoTrack = 0;
      bool hasVibratoTrack = false;
      for (std::size_t track = 0; track < vib.import.sequence.tracks.size() && !hasVibratoTrack; ++track) {
        for (const Event& event : vib.import.sequence.tracks[track].events) {
          if (event.opcode == 0xB4 && event.raw[2] == 9) {
            vibratoTrack = track;
            hasVibratoTrack = true;
            break;
          }
        }
      }
      check(hasVibratoTrack, "103 has a triangle B4 arm on a model track");
      if (hasVibratoTrack) {
        constexpr int kSampleRate = 44100;
        akseq::play::PlayerOptions options;
        options.sampleRate = kSampleRate;
        options.bank = std::make_shared<const akseq::play::AkaoBank>(vib.import.bank);
        options.loop = false;
        options.playbackSeconds = 4.1;
        akseq::play::Player player(vib.import.sequence, options);
        std::vector<std::int16_t> stereo(512 * 2, 0);
        // The track also changes notes inside this window, so segment at any jump larger than a
        // vibrato swing and take the widest segment: that is the oscillation on one held note.
        int segmentMinimum = 0;
        int segmentMaximum = 0;
        int previousPitch = 0;
        double bestSwing = 0.0;
        const auto closeSegment = [&segmentMinimum, &segmentMaximum, &bestSwing]() {
          if (segmentMinimum > 0 && segmentMaximum > segmentMinimum) {
            const double swing = 1200.0 * std::log2(static_cast<double>(segmentMaximum) /
                                                     static_cast<double>(segmentMinimum));
            bestSwing = std::max(bestSwing, swing);
          }
          segmentMinimum = 0;
          segmentMaximum = 0;
        };
        std::size_t done = 0;
        const std::size_t frames = static_cast<std::size_t>(4.1 * kSampleRate);
        while (done < frames) {
          const std::size_t count = std::min<std::size_t>(512, frames - done);
          player.render(stereo.data(), count);
          done += count;
          const double seconds = static_cast<double>(done) / kSampleRate;
          if (seconds < 3.0 || seconds > 4.2) continue;
          const int pitch = static_cast<int>(player.voicePitch(vibratoTrack));
          if (pitch <= 0) continue;
          if (previousPitch > 0 && std::abs(pitch - previousPitch) > 100) closeSegment();
          previousPitch = pitch;
          segmentMinimum = segmentMinimum == 0 ? pitch : std::min(segmentMinimum, pitch);
          segmentMaximum = std::max(segmentMaximum, pitch);
        }
        closeSegment();
        std::printf("  103 rendered vibrato swing on one held note: %.1f cents\n", bestSwing);
        check(bestSwing >= 5.0 && bestSwing <= 25.0,
              "103's rendered vibrato swings the pitch register by the source's ~10 cents");
      }
    }
    Loaded silent = loadSong(ff5Fixture / "218 The Silent Beyond.psf");
    check(silent.ok, "218 imports for the slur-under-vibrato check");
    if (silent.ok) {
      int lateA4 = 0;
      int lateD8 = 0;
      for (const Event* event : collectPitchEvents(silent.import)) {
        if (event->tick < 20000) continue;
        if (event->opcode == 0xA4) ++lateA4;
        if (event->opcode == 0xD8) ++lateD8;
      }
      check(lateA4 + lateD8 > 0, "218's ending slur gestures are carried as A4/D8, not only as B4");
    }
    // (3) The flute at 4:55.53 (source tick 205560, model tick 20556). The source sits at CENTRE for
    // the first 0.7 s (bends 8191/8193) and then ramps once, so the model must emit NO pitch movement
    // in the centre window and the right note keys. The old trend carry ran a semitone staircase there
    // and the user heard the flute "freaking out and playing incorrect notes".
    if (silent.ok) {
      std::size_t fluteTrack = silent.import.sequence.tracks.size();
      for (std::size_t track = 0; track < silent.import.sequence.tracks.size(); ++track) {
        for (const Event& event : silent.import.sequence.tracks[track].events) {
          if (event.category == Category::Note && event.key == 79 && event.tick > 20540 &&
              event.tick < 20570) {
            fluteTrack = track;
          }
        }
      }

      check(fluteTrack < silent.import.sequence.tracks.size(), "218 has the flute note key 79 at 4:55.53");
      if (fluteTrack < silent.import.sequence.tracks.size()) {
        std::vector<int> keys;
        bool strayPitch = false;
        for (const Event& event : silent.import.sequence.tracks[fluteTrack].events) {
          if (event.category == Category::Note && event.tick >= 20400 && event.tick <= 20600) {
            keys.push_back(event.key);
          }
          if (event.tick > 20556 && event.tick < 20636) {
            if (event.opcode == 0xA4 || event.opcode == 0xD8) strayPitch = true;
          }
        }
        const std::vector<int> expectedKeys = {76, 77, 76, 77, 79};
        check(keys == expectedKeys, "218's flute plays 76,77,76,77,79 into the long note at 4:55.53");
        check(!strayPitch, "no pitch movement in the flute's centre window before the source's ramp");
        // The source DOES start a delayed LFO when the slur gets high: the wheel alternates
        // 11592/11692 for ~1.7 s. The arm must therefore exist, be delayed past the ramp, and have a
        // real depth/rate (the user: "when it gets high it's supposed to delay slightly and have an
        // LFO for vibrato").
        const Event* fluteArm = nullptr;
        const Event* fluteDepth = nullptr;
        for (const Event& event : silent.import.sequence.tracks[fluteTrack].events) {
          if (event.tick < 20550 || event.tick >= 20840) continue;
          if (event.opcode == 0xB4) fluteArm = &event;
          if (event.opcode == 0xB5) fluteDepth = &event;
        }
        std::printf("  218 flute vibrato arm: %s delay=%d rate=%d shape=%d depth=%d\n",
                    fluteArm != nullptr ? "yes" : "no", fluteArm ? fluteArm->raw[0] : -1,
                    fluteArm ? fluteArm->raw[1] : -1, fluteArm ? fluteArm->raw[2] : -1,
                    fluteDepth ? fluteDepth->raw[0] : -1);
        check(fluteArm != nullptr && fluteDepth != nullptr,
              "the flute's held high note carries the delayed vibrato arm");
        if (fluteArm != nullptr && fluteDepth != nullptr) {
          check(fluteArm->raw[0] >= 40, "the vibrato is DELAYED past the slur ramp (delay >= 40 ticks)");
          check(fluteDepth->raw[0] > 0, "the vibrato depth is non-zero");
          check(fluteArm->raw[1] > 0, "the vibrato rate operand is set");
        }
      }
    }
    // (4) The one pitch gesture in the song that the source sends on channels 6 and 7 must reach the
    // model tracks carrying them: a whole-semitone A4 staircase with a positive net movement, not an
    // empty lane (the user: "you're also missing the pitch bends on track 7 and track 8").
    if (silent.ok) {
      int tracksWithBend = 0;
      int netSemitones = 0;
      for (const auto& track : silent.import.sequence.tracks) {
        int trackSum = 0;
        bool hasStep = false;
        for (const Event& event : track.events) {
          if (event.opcode != 0xA4) continue;
          if (event.tick < 14760 || event.tick > 14820) continue;
          hasStep = true;
          trackSum += static_cast<std::int8_t>(event.raw[1]);
        }
        if (hasStep) {
          ++tracksWithBend;
          netSemitones += trackSum;
        }
      }
      std::printf("  218 track-6/7 bend gesture: %d track(s), net %d semitones\n", tracksWithBend,
                  netSemitones);
      check(tracksWithBend >= 2, "both tracks carrying the source's channel-6/7 gesture have A4 steps");
      check(netSemitones > 0, "the carried gesture moves the pitch (no canceling A4 steps)");
    }
  }

  // --- [3c] THE MEASURED PITCH, RENDERED -----------------------------------------------------------
  //
  // The audible half: the imported model renders through the real Player and the pitch the CHIP plays
  // moves exactly as measured. `Player::voicePitch` publishes the SPU pitch register the renderer wrote
  // (player.h: "pitch effects were only verifiable by estimating pitch from rendered audio, and that was
  // measured to be unreliable"; docs/22 §3.1.1), so this asserts the register, not a zero-crossing
  // estimate. The synthetic pack also carries a looped 1575 Hz sine body built with the project's own SPU
  // encoder, so the render is real audio and its RMS is checked too.
  {
    std::printf("[3c] measured pitch through the real Player: A4 step and B4/B5/B6 vibrato\n");
    struct PitchPoint {
      double seconds = 0.0;
      int pitch = 0;
    };
    const auto pitchTrajectory = [](const PsxImport& song, double seconds) {
      constexpr int kSampleRate = 44100;
      akseq::play::PlayerOptions options;
      options.sampleRate = kSampleRate;
      options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      options.loop = false;
      options.playbackSeconds = seconds;
      akseq::play::Player player(song.sequence, options);
      std::vector<PitchPoint> points;
      const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
      std::vector<std::int16_t> stereo(512 * 2, 0);
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t count = std::min<std::size_t>(512, frames - done);
        player.render(stereo.data(), count);
        done += count;
        points.push_back(PitchPoint{static_cast<double>(done) / kSampleRate,
                                    static_cast<int>(player.voicePitch(0))});
      }
      return points;
    };
    const auto registerCents = [](int from, int to) {
      if (from <= 0 || to <= 0) return 0.0;
      return 1200.0 * std::log2(static_cast<double>(to) / static_cast<double>(from));
    };
    // (a) A +2-semitone bend on a 2-semitone tone: the register must step by +200 cents.
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      stream.wait(480);
      stream.bend(0, 16383);
      stream.wait(960);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes(), 2, 2, 127, makeSineVagBody());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the sine-bank bend pack imports");
      if (imported.ok()) {
        const std::vector<PitchPoint> points = pitchTrajectory(imported.value, 1.4);
        int before = 0;
        int after = 0;
        for (const PitchPoint& point : points) {
          if (point.seconds > 0.15 && point.seconds < 0.35) before = point.pitch;
          if (point.seconds > 0.7 && point.seconds < 1.2) after = point.pitch;
        }
        std::printf("  rendered SPU pitch register: %d before the bend, %d after\n", before, after);
        check(before > 0 && after > before, "the rendered voice exists and its pitch register rises");
        const double cents = registerCents(before, after);
        check(std::abs(cents - 200.0) < 6.0,
              "the rendered pitch rises by the A4 step's 200 cents (2 semitones)");
        const std::vector<std::int16_t> pcm = renderLeft(imported.value, 1.4);
        double sum = 0.0;
        for (const std::int16_t sample : pcm) sum += static_cast<double>(sample) * sample;
        const double rms = pcm.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(pcm.size()));
        check(rms > 10.0, "the sine-bank render produces real audio");
      }
    }
    // (b) The square wobble becomes B4/B5/B6 and the rendered pitch register SWINGS by the depth law.
    {
      SeqStream stream;
      stream.program(0, 0);
      stream.wait(10);
      stream.noteOn(0, 60, 100);
      for (int i = 0; i < 8; ++i) {
        stream.wait(240);
        stream.bend(0, i % 2 == 0 ? 4096 : 12288);
      }
      stream.wait(480);
      stream.noteOff(0, 60);
      stream.end();
      const SyntheticPack pack = buildSyntheticFf5PackEx(stream.bytes(), 2, 2, 127, makeSineVagBody());
      const auto imported = importSonySeq(pack.image, pack.vma);
      check(imported.ok(), "the sine-bank vibrato pack imports");
      if (imported.ok()) {
        const std::vector<PitchPoint> points = pitchTrajectory(imported.value, 1.8);
        int minimum = 0x7FFFFFFF;
        int maximum = 0;
        for (const PitchPoint& point : points) {
          if (point.pitch <= 0) continue;
          minimum = std::min(minimum, point.pitch);
          maximum = std::max(maximum, point.pitch);
        }
        constexpr int kUnityRegister = 4096;  // key 60 on a unity-key-60 sample
        std::printf("  rendered vibrato register swing: %d .. %d (unity %d)\n", minimum, maximum,
                    kUnityRegister);
        check(maximum > minimum, "the rendered vibrato moves the SPU pitch register");
        const double swing = registerCents(minimum, maximum);
        check(swing > 120.0 && swing < 240.0,
              "the rendered swing matches the model's depth law (~160 cents for a 100-cent source)");
        check(maximum > kUnityRegister,
              "the positive half of the vibrato is rendered above the base pitch");
        check(minimum < kUnityRegister,
              "the negative half of the vibrato is rendered below the base pitch");
        const std::vector<std::int16_t> pcm = renderLeft(imported.value, 1.8);
        double sum = 0.0;
        for (const std::int16_t sample : pcm) sum += static_cast<double>(sample) * sample;
        const double rms = pcm.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(pcm.size()));
        check(rms > 10.0, "the vibrato render produces real audio");
      }
    }
  }

  // --- [4] the whole FF5 PSX corpus ---------------------------------------------------------------
  const fs::path ff5Dir(AKSEQ_FF5PSX_DIR);
  const fs::path ff1Dir(AKSEQ_FF1PSX_DIR);
  if (!fs::exists(ff5Dir) || !fs::exists(ff1Dir)) {
    std::printf("  SKIP: %s or %s is not present\n", ff5Dir.string().c_str(),
                ff1Dir.string().c_str());
    return 3;
  }
  {
    std::printf("[4] every FFAPSX/FF5 *.psf imports, and the census matches docs/100 §2.6\n");
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(ff5Dir)) {
      if (!entry.is_regular_file()) continue;
      if (entry.path().extension() != ".psf") continue;
      files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    check(files.size() == 56, "the FF5 fixture set has 56 documents");
    CorpusTotals totals;
    int located = 0;
    bool detectionOk = true;
    std::string detectionFailure;
    std::vector<std::string> failures;
    bool modelOk = true;
    std::string modelFailure;
    for (const fs::path& file : files) {
      Loaded song = loadSong(file);
      if (!song.ok) {
        failures.push_back(file.filename().string() + ": " + song.detail);
        continue;
      }
      if (song.import.game != "ff5psx") {
        failures.push_back(file.filename().string() + ": game is " + song.import.game);
        continue;
      }
      ++located;
      // The structural detection must claim exactly the docs the import locates: the registry asks the
      // predicate before importing, so a disagreement here is a driver-registry bug.
      if (!looksLikeSonySeqImage(song.image, song.imageVma) ||
          sonySeqGameId(song.image, song.imageVma) != "ff5psx") {
        if (detectionOk) detectionFailure = file.filename().string();
        detectionOk = false;
      }
      std::string failure;
      if (!checkSongModel(song.import, failure)) {
        if (modelOk) modelFailure = file.filename().string() + ": " + failure;
        modelOk = false;
      }
      if (song.import.stats.sampleBytes != 215712) {
        failures.push_back(file.filename().string() + ": sample bytes " +
                           std::to_string(song.import.stats.sampleBytes));
      }
      // THE AKAO REVERB TEMPLATE MUST BE PARSED, NOT LEFT DRY. The FF5 rip host's rtype byte is 1
      // (Room, docs/100 §1.2) and maps onto the AKAO template set as Studio Small (1). A model
      // reverbType of 0 would be "none": playback dry while the FF9 export is wet - the user's "they
      // all need to use the Akao default reverb templates" (2026-10-20).
      if (song.import.sequence.reverbType != 1) {
        failures.push_back(file.filename().string() + ": reverb template " +
                           std::to_string(song.import.sequence.reverbType) +
                           " (expected 1 from the host rtype 1)");
      }
      // THE LANE CONTRACT: the source note-ons must ALL reach the model. A lane dropped at the target's
      // track ceiling would show up here, and so would a lane assignment that lost a note.
      if (statValue(song.import.stats.diagnostics, "notes") != song.import.stats.notes ||
          statValue(song.import.stats.diagnostics, "emitted") != song.import.stats.notes) {
        failures.push_back(file.filename().string() + ": note count differs (source " +
                           std::to_string(statValue(song.import.stats.diagnostics, "notes")) +
                           ", emitted " + std::to_string(song.import.stats.notes) + ")");
      }
      if (song.import.stats.keptTracks != static_cast<int>(song.import.sequence.tracks.size()) ||
          song.import.stats.mergedLanes < song.import.stats.keptTracks ||
          song.import.stats.mergedTracks !=
              song.import.stats.mergedLanes - song.import.stats.keptTracks) {
        failures.push_back(file.filename().string() + ": lane count differs from the model tracks");
      }
      if (song.import.stats.droppedTracks > 0) {
        failures.push_back(file.filename().string() + ": a lane was dropped at the track ceiling");
      }
      if (song.import.stats.mergedLanes > 24) {
        for (const std::string& line : song.import.stats.diagnostics) {
          if (line.rfind("overlap lanes:", 0) == 0 || line.rfind("consolidated ", 0) == 0 ||
              line.rfind("dropped ", 0) == 0) {
            std::printf("  %s: %s\n", file.filename().string().c_str(), line.c_str());
          }
        }
      }
      accumulate(totals, song.import);
    }
    for (const std::string& failure : failures) std::printf("  FAILED: %s\n", failure.c_str());
    check(failures.empty(), "every FF5 document opens and imports");
    check(located == 56, "all 56 documents locate the FF5 descriptor/VAB/SEQ pack");
    check(detectionOk, "detection claims every FF5 document" +
                           (detectionOk ? std::string() : ": " + detectionFailure));
    check(modelOk, "every FF5 document satisfies the model invariants" +
                       (modelOk ? std::string() : ": " + modelFailure));
    std::printf("  FF5 census: %d docs, %d events, %d notes, %d programs, %d controls, %d bends, "
                "%d tempos, %d loops, %d sample bytes\n",
                totals.documents, totals.events, totals.notes, totals.programs, totals.controls,
                totals.bends, totals.tempos, totals.loops, totals.sampleBytes);
    std::printf("  FF5 overlap lanes: %d lane(s) over %d channel(s) in %d docs -> %d model track(s) "
                "(widest song %d lane(s) / %d track(s), %d song(s) consolidated)\n",
                totals.lanes, totals.sourceChannels, totals.documents, totals.tracks,
                totals.maxLanesOneSong, totals.maxTracksOneSong, totals.consolidatedDocs);
    check(totals.lanes > totals.sourceChannels,
          "the FF5 corpus has source overlap, and lanes were created for it");
    check(totals.maxTracksOneSong <= 32, "no FF5 song needs more than the target's 32 model tracks");
    check(totals.documents == 56, "the census covers 56 documents");
    check(totals.events == 150951, "150,951 events (docs/100 §2.6)");
    check(totals.notes == 63795, "63,795 notes (docs/100 §2.6)");
    check(totals.programs == 492, "492 program changes (docs/100 §2.6)");
    check(totals.controls == 6528, "6,528 control changes (docs/100 §2.6)");
    check(totals.bends == 16117, "16,117 pitch bends (docs/100 §2.6)");
    check(totals.tempos == 168, "168 FF 51 tempo events (docs/100 §2.6)");
    check(totals.loops == 54, "54 loop marks (docs/100 §2.6)");
    std::printf("  FF5 bend classes: inaudible %d, vibrato %d, slide %d, dropped %d\n",
                totals.bendInaudible, totals.bendVibrato, totals.bendSlide, totals.bendDropped);
    std::printf("  FF5 carried pitch events: A4 steps %d, D8 residual %d, B4 arms %d, square runs %d\n",
                totals.a4Steps, totals.d8Steps, totals.b4Arms, totals.squareRuns);
    std::printf("  FF5 note pairing: overlaps %d, retriggers %d, unmatched offs %d, hanging %d, "
                "tone misses %d, invalid programs %d, dropped events %d\n",
                totals.overlaps, totals.retriggers, totals.unmatchedOffs, totals.hangingNotes,
                totals.toneMisses, totals.invalidPrograms, totals.droppedEvents);
    check(totals.bendInaudible + totals.bendVibrato + totals.bendSlide + totals.bendDropped ==
              totals.bends,
          "every pitch-bend event is classified (nothing dropped silently)");
    // The pairing census, as docs/100 §2.6 measured it: 6,590 note-ons start while a note is already
    // sounding on the channel (10.33% of notes), 278 same-key re-triggers close the previous note, and
    // the note-off stream carries exactly those 278 unmatched offs. Nothing is left sounding at FF 2F.
    check(totals.overlaps == 6590, "6,590 note-ons start while another note is sounding (docs/100 §2.6)");
    check(totals.retriggers == 278, "278 same-key re-triggers (docs/100 §2.6)");
    check(totals.unmatchedOffs == 278, "278 note-offs have no matching note-on (docs/100 §2.6)");
    check(totals.hangingNotes == 0, "no note is left sounding at FF 2F");
    // NOTHING is dropped in the whole FF5 corpus any more: the sub-semitone and one-shot gestures that
    // used to be lost are carried as instant A4 steps plus 0xD8 fractional residual, and periodic runs as
    // B4/B5/B6 vibrato. The class totals still add up to the source bend count exactly.
    check(totals.bendDropped == 0, "no FF5 bend event is dropped: every class is carried");
    check(totals.droppedEvents == 0,
          "no FF5 event is dropped at all (bends carried; no inert controller in this corpus)");
    check(totals.a4Steps > 0 && totals.d8Steps > 0,
          "the carried slide class uses instant A4 steps AND 0xD8 residual events");
    check(totals.b4Arms > 0 && totals.squareRuns > 0,
          "the carried vibrato class arms B4 and the square wave form is selected where the source is square");
    // docs/100 §2.7 measured 330 notes with no matching tone under the DENSE tone table; with the
    // correct packed valid-program order (FF1's rule, which FF5 song 103 also needs) plus the driver's
    // program-0 starting state and a nearest-tone fallback, only 25 remain — 14 of them on programs
    // that define no tones at all (the same 14 docs/100 §2.7 names for songs 103/904).
    check(totals.toneMisses <= 40, "notes with no matching tone are rare (docs/100 §2.7: 330 dense)");
    check(totals.invalidPrograms == 14,
          "14 notes select a VAB program with no tones (docs/100 §2.7)");
    check(totals.toneRecords == 936,
          "936 VAB tone records across the 56 packs -> one bank articulation each (docs/100 §1.4)");

    // Two known songs, field by field (docs/100 §2.9).
    {
      const fs::path known = ff5Dir / "101 Ahead on Our Way.psf";
      Loaded song = loadSong(known);
      check(song.ok, "101 Ahead on Our Way imports" + (song.ok ? std::string() : ": " + song.detail));
      if (song.ok) {
        const PsxImport& importedSong = song.import;
        check(importedSong.stats.notes == 1600, "101 has 1,600 notes");
        check(statValue(importedSong.stats.diagnostics, "events") == 3672,
              "101 has 3,672 source events");
        check(importedSong.sequence.tracks.size() == 12, "101 uses 12 channels -> 12 model tracks");
        check(importedSong.stats.programs == 16, "101's VAB uses 16 tone records -> 16 arts");
        check(importedSong.stats.loops == 1, "101 has one loop mark");
        const Event* loopStart = nullptr;
        const Event* loopEnd = nullptr;
        for (const auto& track : importedSong.sequence.tracks) {
          for (const Event& event : track.events) {
            if (event.opcode == 0xC8 && loopStart == nullptr) loopStart = &event;
            if (event.opcode == 0xCA && loopEnd == nullptr) loopEnd = &event;
          }
          if (loopStart != nullptr && loopEnd != nullptr) break;
        }
        check(loopStart != nullptr && loopStart->tick == 779,
              "101's loop starts at source tick 7,790 -> model tick 779");
        check(loopEnd != nullptr && loopEnd->tick == 8460,
              "101's loop ends at source tick 84,595 -> model tick 8,460");
        check(importedSong.sequence.diagnostics.size() > 5, "101's report is populated");
        check(importedSong.stats.samples == 39, "101's bank carries the shared 39 VAG bodies");
        // The audible half: the song renders through the real Player and is not silent.
        const double level = renderRms(importedSong, 2.0);
        std::printf("  101 rendered 2.0 s: RMS %.1f LSB\n", level);
        check(level > 10.0, "101 renders real audio (RMS above the noise floor)");
      }
      const fs::path noLoop = ff5Dir / "109 Requiem.psf";
      Loaded requiem = loadSong(noLoop);
      check(requiem.ok, "109 Requiem imports");
      if (requiem.ok) {
        check(requiem.import.stats.notes == 75, "109 has 75 notes");
        check(requiem.import.stats.loops == 0, "109 has no loop marks (a linear end)");
        check(statValue(requiem.import.stats.diagnostics, "events") == 166,
              "109 has 166 source events");
        bool anyLoopEvent = false;
        for (const auto& track : requiem.import.sequence.tracks) {
          for (const Event& event : track.events) {
            if (event.opcode == 0xC8 || event.opcode == 0xCA) anyLoopEvent = true;
          }
        }
        check(!anyLoopEvent, "109 emits no loop opcodes");
      }
    }
  }

  // --- [5] the FF1 Origins corpus -----------------------------------------------------------------
  {
    std::printf("[5] every FF12PSF FF1 document imports (the 1xx files plus 901/902)\n");
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(ff1Dir)) {
      if (!entry.is_regular_file()) continue;
      if (entry.path().extension() != ".psf") continue;
      const std::string name = entry.path().filename().string();
      const std::size_t space = name.find(' ');
      const std::string stem = space == std::string::npos ? name : name.substr(0, space);
      if (stem.empty()) continue;
      const bool isFf1 = stem[0] == '1' || stem == "901" || stem == "902";
      if (isFf1) files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    check(files.size() == 36, "the FF1 Origins fixture set has 36 documents");
    CorpusTotals totals;
    int located = 0;
    bool detectionOk = true;
    std::string detectionFailure;
    std::vector<std::string> failures;
    bool modelOk = true;
    std::string modelFailure;
    for (const fs::path& file : files) {
      Loaded song = loadSong(file);
      if (!song.ok) {
        failures.push_back(file.filename().string() + ": " + song.detail);
        continue;
      }
      if (song.import.game != "ff1psx") {
        failures.push_back(file.filename().string() + ": game is " + song.import.game);
        continue;
      }
      ++located;
      if (!looksLikeSonySeqImage(song.image, song.imageVma) ||
          sonySeqGameId(song.image, song.imageVma) != "ff1psx") {
        if (detectionOk) detectionFailure = file.filename().string();
        detectionOk = false;
      }
      std::string failure;
      if (!checkSongModel(song.import, failure)) {
        if (modelOk) modelFailure = file.filename().string() + ": " + failure;
        modelOk = false;
      }
      if (song.import.stats.sampleBytes <= 0) {
        failures.push_back(file.filename().string() + ": no sample bytes");
      }
      // FF1 ORIGINS HAS NO PSF HOST CONFIG, so the AKAO default reverb template (Hall, 4) must be
      // applied rather than leaving the model dry (the user, 2026-10-20).
      if (song.import.sequence.reverbType != 4) {
        failures.push_back(file.filename().string() + ": reverb template " +
                           std::to_string(song.import.sequence.reverbType) +
                           " (expected the AKAO default 4)");
      }
      if (statValue(song.import.stats.diagnostics, "notes") != song.import.stats.notes ||
          statValue(song.import.stats.diagnostics, "emitted") != song.import.stats.notes) {
        failures.push_back(file.filename().string() + ": note count differs (source " +
                           std::to_string(statValue(song.import.stats.diagnostics, "notes")) +
                           ", emitted " + std::to_string(song.import.stats.notes) + ")");
      }
      if (song.import.stats.keptTracks != static_cast<int>(song.import.sequence.tracks.size()) ||
          song.import.stats.mergedLanes < song.import.stats.keptTracks ||
          song.import.stats.mergedTracks !=
              song.import.stats.mergedLanes - song.import.stats.keptTracks) {
        failures.push_back(file.filename().string() + ": lane count differs from the model tracks");
      }
      if (song.import.stats.droppedTracks > 0) {
        failures.push_back(file.filename().string() + ": a lane was dropped at the track ceiling");
      }
      if (song.import.stats.mergedLanes > 24) {
        for (const std::string& line : song.import.stats.diagnostics) {
          if (line.rfind("overlap lanes:", 0) == 0 || line.rfind("consolidated ", 0) == 0 ||
              line.rfind("dropped ", 0) == 0) {
            std::printf("  %s: %s\n", file.filename().string().c_str(), line.c_str());
          }
        }
      }
      accumulate(totals, song.import);
    }
    for (const std::string& failure : failures) std::printf("  FAILED: %s\n", failure.c_str());
    check(failures.empty(), "every FF1 Origins document opens and imports");
    check(located == 36, "all 36 documents locate the RAM-resident VAB+SEQ pair");
    check(detectionOk, "detection claims every FF1 document" +
                           (detectionOk ? std::string() : ": " + detectionFailure));
    check(modelOk, "every FF1 document satisfies the model invariants" +
                       (modelOk ? std::string() : ": " + modelFailure));
    std::printf("  FF1 census: %d docs, %d events, %d notes, %d programs, %d controls, %d bends, "
                "%d tempos, %d loops, %d sample bytes\n",
                totals.documents, totals.events, totals.notes, totals.programs, totals.controls,
                totals.bends, totals.tempos, totals.loops, totals.sampleBytes);
    std::printf("  FF1 overlap lanes: %d lane(s) over %d channel(s) in %d docs -> %d model track(s) "
                "(widest song %d lane(s) / %d track(s), %d song(s) consolidated)\n",
                totals.lanes, totals.sourceChannels, totals.documents, totals.tracks,
                totals.maxLanesOneSong, totals.maxTracksOneSong, totals.consolidatedDocs);
    check(totals.lanes > totals.sourceChannels, "FF1's channel polyphony creates overlap lanes");
    check(totals.maxTracksOneSong <= 32, "no FF1 song needs more than the target's 32 model tracks");
    check(totals.consolidatedDocs > 0,
          "the songs with more lanes than tracks are consolidated by non-overlap packing");
    check(totals.bendDropped == 0, "no FF1 bend event is dropped: every class is carried");
    check(totals.droppedEvents == 0,
          "no FF1 event is dropped (the lone CC98 is the measured-inert NRPN path, consumed not lost)");
    check(totals.a4Steps > 0 && totals.d8Steps > 0 && totals.b4Arms > 0,
          "FF1's carried classes use A4, D8 and B4 events");
    check(totals.documents == 36, "the census covers 36 documents");
    check(totals.events == 113576, "113,576 events (docs/101 §2)");
    check(totals.notes == 46987, "46,987 notes (docs/101 §2)");
    check(totals.programs == 501, "501 program changes (docs/101 §2)");
    check(totals.controls == 16586, "16,586 control changes (docs/101 §2)");
    check(totals.bends == 2245, "2,245 pitch bends (docs/101 §2)");
    check(totals.tempos == 234, "234 FF 51 tempo events (docs/101 §2)");
    check(totals.loops == 28, "28 paired loop marks (docs/101 §2)");
    check(totals.bendInaudible + totals.bendVibrato + totals.bendSlide + totals.bendDropped ==
              totals.bends,
          "every FF1 pitch-bend event is classified");
    std::printf("  FF1 carried pitch events: A4 steps %d, D8 residual %d, B4 arms %d, square runs %d\n",
                totals.a4Steps, totals.d8Steps, totals.b4Arms, totals.squareRuns);
    std::printf("  FF1 note pairing: overlaps %d, retriggers %d, unmatched offs %d, hanging %d, "
                "tone misses %d, invalid programs %d, dropped events %d\n",
                totals.overlaps, totals.retriggers, totals.unmatchedOffs, totals.hangingNotes,
                totals.toneMisses, totals.invalidPrograms, totals.droppedEvents);
    check(totals.hangingNotes == 0, "no FF1 note is left sounding at FF 2F");
    // docs/101 §2 measured exactly 44 notes with no matching VAB tone across the 36 documents: the 6
    // invalid program changes, program 127, and the handful of keys outside every tone range.
    check(totals.toneMisses == 44, "44 FF1 notes have no matching VAB tone (docs/101 §2)");
    check(totals.retriggers == totals.unmatchedOffs,
          "every FF1 same-key re-trigger accounts for exactly one unmatched note-off");
    check(totals.toneRecords == 2021,
          "2,021 VAB tone records across the 36 packs (docs/101 §2)");

    // One known document, field by field (docs/101 §1.4).
    {
      const fs::path known = ff1Dir / "104 The Prelude.psf";
      Loaded song = loadSong(known);
      check(song.ok, "104 The Prelude imports" + (song.ok ? std::string() : ": " + song.detail));
      if (song.ok) {
        check(song.import.stats.notes == 1088, "104 has 1,088 notes");
        check(statValue(song.import.stats.diagnostics, "events") == 2230,
              "104 has 2,230 source events");
        check(song.import.stats.loops == 1, "104 has one paired loop");
        check(song.import.stats.programs == 60,
              "104's VAB uses 60 tone records -> 60 arts");
      }
      const fs::path noTempo = ff1Dir / "133 Boss Battle A.psf";
      Loaded battle = loadSong(noTempo);
      check(battle.ok, "133 Boss Battle A imports");
      if (battle.ok) {
        check(statValue(battle.import.stats.diagnostics, "tempos") == 0,
              "133 has no FF 51 events");
        check(battle.import.stats.tempoEvents == 1,
              "133's converted sequence carries only the header tempo");
      }
      // THE THREE DOCUMENTS WHOSE SONG PACK IS AT 0x80150000 (docs/101 §1.1). 136 Ending Theme is the
      // regression that matters: its event stream begins with a 710-tick delta (`85 46`), so the old
      // "first event byte < 0x80" detection heuristic rejected it. The RAM window was a red herring —
      // the locator scans the whole image by VMA; the stream's first-byte encoding was the real cause.
      for (const char* name :
           {"105 Opening Theme.psf", "136 Ending Theme.psf", "902 Opening Theme (Looped).psf"}) {
        Loaded slotB = loadSong(ff1Dir / name);
        check(slotB.ok, std::string(name) + " imports (the 0x80150000 bank window)");
        check(slotB.ok && sonySeqGameId(slotB.image, slotB.imageVma) == "ff1psx",
              std::string(name) + " is claimed by the detection predicate");
      }
    }
  }

  // --- [6] the FF9 export chain: import -> ff9 driver encode -> importFf9 --------------------------
  //
  // This is the chain the user's default conversion target actually exercises. A model that plays in
  // the Player but loses notes or changes keys on the way through the V3.x vocabulary is not a
  // conversion; the assertions below are deliberately strict (see the ChainRun comment).
  {
    std::printf("[6] FF9 export chain: import -> OutputDriver \"ff9\" encode -> importFf9\n");
    struct ChainCase {
      const char* label;
      fs::path file;
    };
    const std::vector<ChainCase> cases = {
        {"FF5 101 Ahead on Our Way", ff5Dir / "101 Ahead on Our Way.psf"},
        {"FF5 109 Requiem (no loop)", ff5Dir / "109 Requiem.psf"},
        {"FF1 104 The Prelude", ff1Dir / "104 The Prelude.psf"},
        {"FF1 133 Boss Battle A", ff1Dir / "133 Boss Battle A.psf"},
    };
    for (const ChainCase& item : cases) {
      const std::string label(item.label);
      ChainRun chain = runFf9Chain(item.file);
      check(chain.ok, label + " exports through the ff9 driver and reimports" +
                           (chain.ok ? std::string() : ": " + chain.detail));
      if (!chain.ok) continue;
      std::printf("  %s: model %d track(s)/%d note(s) -> reimport %d track(s)/%d note(s)\n",
                  item.label, chain.modelTracks, chain.modelNotes, chain.reimportTracks,
                  chain.reimportNotes);
      check(chain.reimportTracks == chain.modelTracks,
            label + ": the export keeps one track per model track");
      check(chain.reimportNotes >= chain.modelNotes,
            label + ": the export loses no notes (loops may add reimported passes)");
      int compared = 0;
      int mismatches = 0;
      std::string firstMismatch;
      for (int track = 0; track < chain.modelTracks && track < chain.reimportTracks; ++track) {
        // THE FIRST PASS ONLY: the reimport unrolls the C8..CA loop into repeated passes, while the
        // model's single written pass is intro + loop body. Compare the model notes through its loop end
        // with the reimport's prefix of that length.
        std::vector<int> modelKeys;
        const auto& keyTicks = chain.modelKeyTicks[static_cast<std::size_t>(track)];
        for (const auto& keyTick : keyTicks) {
          if (chain.loopEndTick >= 0 && keyTick.second > chain.loopEndTick) continue;
          modelKeys.push_back(keyTick.first);
        }
        const std::vector<int>& backKeys = chain.reimportKeys[static_cast<std::size_t>(track)];
        for (std::size_t i = 0; i < modelKeys.size(); ++i) {
          ++compared;
          const int backKey = i < backKeys.size() ? backKeys[i] : -1;
          if (backKey != modelKeys[i]) {
            if (mismatches == 0) {
              firstMismatch = "track " + std::to_string(track) + " note " + std::to_string(i) +
                              ": model key " + std::to_string(modelKeys[i]) + " vs reimport " +
                              std::to_string(backKey);
              // Context for the diagnosis: the model notes around the first mismatch, then the
              // reimported notes at the same indexes.
              std::printf("  mismatch context (track %d):\n", track);
              for (std::size_t k = (i > 2 ? i - 2 : 0); k <= i + 2 && k < modelKeys.size(); ++k) {
                std::printf("    model note %zu: key %d%s\n", k, modelKeys[k],
                            k == i ? "  <== mismatch" : "");
              }
              for (std::size_t k = (i > 2 ? i - 2 : 0); k <= i + 2 && k < backKeys.size(); ++k) {
                std::printf("    back  note %zu: key %d\n", k, backKeys[k]);
              }
            }
            ++mismatches;
          }
        }
      }
      check(mismatches == 0, label + ": reimported note keys match the model's, in order (" +
                                 std::to_string(compared) + " note(s) compared)" +
                                 (mismatches == 0 ? std::string() : "; first " + firstMismatch +
                                                                            ", " +
                                                                            std::to_string(mismatches) +
                                                                            " mismatch(es)"));
    }
  }

  std::printf("ps1seq_import: %s (%d checks, %d failure%s)\n", g_failures == 0 ? "PASS" : "FAIL",
              g_checks, g_failures, g_failures == 1 ? "" : "s");
  return g_failures == 0 ? 0 : 1;
}
