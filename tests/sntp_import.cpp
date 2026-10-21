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
//   [3] A malformed word (a time escape at the end of a stream) is COUNTED, not silently decoded:
//       `unknownCommands` becomes non-zero while the readable part of the song still imports.
//   [4] The whole FF6 corpus: every FFAPSX/FF6 *.psf opens, is claimed as ff6psx, and the aggregate
//       census matches docs/103 §4/§6: 85 docs, 206,649 events, 78,752 notes, 877 source tracks, 987
//       bank records, 73 songs with loops, 25,552 source rest gaps. The model must carry EVERY source
//       note (no note may be lost to the monophonic target) and no model track may keep an overlapping
//       note - overlapping notes are split onto extra lanes.
//   [5] The Chrono Trigger corpus, when the real ct.psflib is beside the songs (the set does not ship
//       it; a local run can point AKSEQ_CTPSX_DIR at a staged copy): 75 docs, 141,469 events,
//       84,517 notes, 798 tracks, 762 bank records, 59 loop songs, 32,834 source rest gaps.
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
#include "akseq/codec/psx/sntp_import.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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
  bool noOverlaps = true;
  bool notesConsistent = true;
};

void accumulate(const PsxImport& imported, Census& census) {
  const auto& stats = imported.stats;
  ++census.docs;
  census.events += stats.sourceEvents;
  census.notes += stats.notes;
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
  if (stats.loops > 0) ++census.loopSongs;
  census.loopStarts += stats.loops;
  int modelNotes = 0;
  for (const auto& track : imported.sequence.tracks) {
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
  if (modelNotes != stats.notes) census.notesConsistent = false;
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
  check(static_cast<std::size_t>(stats.programs) == imported.bank.articulations.size(),
        label + ": one articulation per added program");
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
                 int bankRecords, int loopSongs, int rests) {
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
  check(census.modelNotes == notes,
        std::string(label) + ": converted model carries every source note (" + std::to_string(census.modelNotes) +
            "/" + std::to_string(notes) + ")");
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
}

// One fixture corpus. Returns false when the directory is not usable (nothing is checked).
bool runCorpus(const char* label, const fs::path& directory, int expectedDocs, int expectedEvents,
               int expectedNotes, int expectedTracks, int expectedBankRecords, int expectedLoopSongs,
               int expectedRests) {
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
              expectedLoopSongs, expectedRests);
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
  const bool ff6Ran = runCorpus("FF6", ff6Dir, 85, 206649, 78752, 877, 987, 73, 25552);
  if (ff6Ran) {
    std::printf("[4b] playable-model render (FF6)\n");
    renderCheck(ff6Dir, "106 Fanfare.psf");
    renderCheck(ff6Dir, "105 Battle Theme.psf");
    renderCheck(ff6Dir, "102 The Mines of Narshe.psf");
  }

  // ---------------------------------------------------------------------------------------------
  // [5] The Chrono Trigger corpus (needs the real ct.psflib beside the songs).
  // ---------------------------------------------------------------------------------------------
  std::printf("[5] Chrono Trigger PSX corpus: %s\n", ctDir.string().c_str());
  const bool ctRan = runCorpus("CT", ctDir, 75, 141469, 84517, 798, 762, 59, 32834);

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
