// Akao Sequencer — the PARASITE EVE (AKAO VERSION_2) INPUT DRIVER, end to end.
//
// WHAT THIS PINS.
//
//   [1] A synthetic in-memory VERSION_2 image, field by field: the 0x20-byte header and its 0x20 pointer
//       table, the 0xFC sub-opcode map (tempo rescaled into the model's own law, drum on, measure), a
//       direct articulation program change, the drum key rule, and the six-byte kit records the model
//       decodes. No fixture needed, so the format rules are pinned even on a machine without the rips.
//
//   [2] The whole fixture set: every PE_PSF document is claimed by the `pe` driver (and by nothing else),
//       imports, carries one bank row per articulation the sequence can name, and RENDERS — the audible
//       half, not just the structural one.
//
// Fixture-dependent: exits 3 (CTest SKIP) when PE_PSF/ is absent, like the other fixture-backed tests.

#include "akseq/codec/akao/akao_pe_import.h"
#include "akseq/config/driver.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::PeImport;
using akseq::codec::akao::Sequence;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

constexpr int kSampleRate = 44100;

std::vector<std::int16_t> render(const Sequence& seq, const akseq::play::AkaoBank& bank, double seconds,
                                 bool loop = false) {
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.loop = loop;
  options.playbackSeconds = seconds;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t n = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, n);
    done += n;
  }
  std::vector<std::int16_t> left(frames, 0);
  for (std::size_t f = 0; f < frames; ++f) left[f] = stereo[f * 2];
  return left;
}

double rms(const std::vector<std::int16_t>& pcm) {
  if (pcm.empty()) return 0.0;
  double sum = 0.0;
  for (auto sample : pcm) sum += static_cast<double>(sample) * static_cast<double>(sample);
  return std::sqrt(sum / static_cast<double>(pcm.size()));
}

void put16(std::vector<std::uint8_t>& at, std::size_t offset, std::uint16_t value) {
  at[offset] = static_cast<std::uint8_t>(value & 0xFF);
  at[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(std::vector<std::uint8_t>& at, std::size_t offset, std::uint32_t value) {
  at[offset] = static_cast<std::uint8_t>(value & 0xFF);
  at[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  at[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  at[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

// ---- [1] the synthetic image ----------------------------------------------------------------------

// A one-track VERSION_2 sequence at 0x000, a six-byte drum kit at 0x040 and a two-articulation
// collection at 0x1000. The sequence writes: tempo, a direct articulation program change, an octave,
// a note, a drum-on and a drum note.
std::vector<std::uint8_t> syntheticImage() {
  std::vector<std::uint8_t> image(0x11C0, 0);

  // --- the sequence -----------------------------------------------------------------------------
  std::memcpy(image.data(), "AKAO", 4);
  put16(image, 0x04, 0x0007);  // id
  put16(image, 0x06, 0x0022);  // size: length 0x32 minus the first 16 bytes
  put16(image, 0x08, 0x0004);  // reverb type
  image[0x0A] = 0x98;          // the six header bytes VERSION_1_0 calls a timestamp
  image[0x0B] = 0x02;
  put32(image, 0x10, 0x00000001);  // one track
  // 0x14..0x1F stay zero, which is what makes word@0x1C zero — the version guess's first half.
  put16(image, 0x20, 0x0000);  // pointer table: start = 0x20 + 2 + 0 = 0x22

  std::size_t at = 0x22;
  image[at++] = 0xFC;  // 0xFC 0x00 = Tempo
  image[at++] = 0x00;
  image[at++] = 0x44;  // 0x4444
  image[at++] = 0x44;
  image[at++] = 0xA1;  // ProgramChange -> articulation 32
  image[at++] = 0x20;
  image[at++] = 0xA5;  // Octave 7, so the note lands on articulation 32's own unity key
  image[at++] = 0x07;
  image[at++] = 0x02;  // a note: pitch class 0, length index 2 (48 ticks)
  image[at++] = 0xFC;  // 0xFC 0x04 = DrumOn; the kit sits at sequence offset 0x40
  image[at++] = 0x04;
  const std::int32_t relative = 0x40 - static_cast<std::int32_t>(at + 2);
  put16(image, at, static_cast<std::uint16_t>(relative & 0xFFFF));
  at += 2;
  image[at++] = 0x02;  // a drum note: record 0
  image[at++] = 0xA0;  // End
  // The bytes at 0x2C..0x2F are the drum-on's own operand and the drum note, so word@0x2C is non-zero —
  // the version guess's second half.

  // --- the drum kit: twelve six-byte records ----------------------------------------------------
  for (int k = 0; k < 12; ++k) {
    const std::size_t record = 0x40 + static_cast<std::size_t>(k) * 6;
    if (k == 0) {
      image[record + 0] = 33;     // articulation
      image[record + 1] = 60;     // relative unity key
      put16(image, record + 2, 9070);
      image[record + 4] = 64;     // pan
      image[record + 5] = 1;      // VERSION_2's reverb flag
    }
  }

  // --- the collection ----------------------------------------------------------------------------
  const std::size_t coll = 0x1000;
  std::memcpy(image.data() + coll, "AKAO", 4);
  put16(image, coll + 0x06, 0);        // a collection's size field is zero
  put32(image, coll + 0x10, 0x8000);   // SPU destination
  put32(image, coll + 0x14, 0x100);    // sample section size
  put32(image, coll + 0x18, 32);        // starting articulation id
  put32(image, coll + 0x1C, 34);        // ending articulation id (exclusive): two arts
  const std::size_t arts = coll + 0x40;
  for (int i = 0; i < 2; ++i) {
    const std::size_t art = arts + static_cast<std::size_t>(i) * 0x40;
    put32(image, art + 0x00, 0x8000 + static_cast<std::uint32_t>(i) * 0x100);  // sample start
    put32(image, art + 0x04, 0x8010 + static_cast<std::uint32_t>(i) * 0x100);  // loop start
    const std::uint8_t fields[8] = {0, 15, 15, 127, 8, i == 0 ? 5u : 1u, 3, i == 0 ? 7u : 3u};
    std::memcpy(image.data() + art + 8, fields, 8);
    put32(image, art + 0x10, i == 0 ? 0x800u : 0x1000u);  // base pitch for C
  }
  // The sample section has to be real ADPCM or the render would be silence and the audible half of
  // this test would prove nothing: shift 0 / filter 0 blocks whose nibbles alternate +7 / -8.
  const std::size_t section = arts + 2 * 0x40;
  for (std::size_t block = 0; block < 0x100; block += 16) {
    image[section + block] = 0x00;
    for (std::size_t i = 1; i < 16; ++i) image[section + block + i] = 0x78;
  }
  return image;
}

void testSynthetic() {
  std::printf("[1] synthetic VERSION_2 image\n");
  check(akseq::config::preferredOutputTargetForSource("pe") == "ff9",
        "Parasite Eve preferred output target defaults to ff9");
  const akseq::driver::OutputDriver* peTarget = akseq::driver::outputTargetForSource("pe");
  check(peTarget != nullptr && peTarget->id() == "ff9",
        "registry outputTargetForSource(\"pe\") resolves to ff9");
  const std::vector<std::uint8_t> image = syntheticImage();
  check(akseq::codec::akao::looksLikePeImage(image), "the synthetic image is claimed by looksLikePeImage");

  auto imported = akseq::codec::akao::importPe(image, 0x80100000);
  if (!imported.ok()) {
    check(false, std::string("importPe succeeds: ") + akseq::base::codeName(imported.error.code) + " " +
                     imported.error.detail);
    return;
  }
  const PeImport& pe = imported.value;
  const Sequence& seq = pe.sequence;
  const akseq::play::AkaoBank& bank = pe.bank;

  check(seq.tracks.size() == 1, "one track, from the track mask");
  check(seq.trackBits == 1, "the track mask is carried");
  check(seq.length == 0x32, "the declared length is 0x10 + size");
  check(seq.drumKitRecordBytes == 6, "the model carries VERSION_2's six-byte kit stride");
  check(pe.stats.notes == 2, "two notes (one melodic, one drum)");
  check(bank.articulations.size() == 34, "one bank row per articulation id up to the collection's end");
  check(bank.spuDest == 0x8000, "the bank's SPU destination is the collection's own");
  check(bank.samples.size() == 0x100, "the sample section is carried whole");

  // Articulation 32: base pitch 0x800 is half unity, so the unity key is 84 and the fine tune 0.
  check(bank.articulations[32].spuStart == 0x8000, "art 32 starts where the record says");
  check(bank.articulations[32].spuLoop == 0x8010, "art 32 loops where the record says");
  check(bank.articulations[32].unityKey == 84, "art 32's unity key folds the base pitch for C");
  check(bank.articulations[32].fineTuneCents == 0, "art 32's residual cents are zero");
  check(bank.articulations[33].unityKey == 72, "art 33's base pitch is unity");
  check(bank.programMap[32] == 32 && bank.programMap[33] == 33, "the program map is identity");

  // The envelope is the project's own composition of the eight fields, and the row keeps both. The
  // decoded register is the one the REAL driver wrote for these fields (art 32 of `120 Under the
  // Progress`, measured through the PSF-SPU oracle): ADSR1 0x80FF, ADSR2 0x5FE8.
  const std::uint8_t expectedFields[8] = {0, 15, 15, 127, 8, 5, 3, 7};
  bool fieldsOk = true;
  for (std::size_t k = 0; k < 8; ++k) {
    if (bank.articulations[32].adsrFields[k] != expectedFields[k]) fieldsOk = false;
  }
  check(fieldsOk, "art 32 carries the record's eight envelope fields");
  const auto& adsr = bank.articulations[32].adsr;
  check(adsr.attackExponential && adsr.attackShift == 0 && adsr.attackStep == 0,
        "art 32's attack is exponential with rate 0 (ADSR1 0x80FF)");
  check(adsr.decayShift == 15 && adsr.sustainLevel == 15,
        "art 32's decay rate and sustain level are 15 (ADSR1 0x80FF)");
  check(!adsr.sustainExponential && adsr.sustainDecreasing && adsr.sustainShift == 31 &&
            adsr.sustainStep == 3,
        "art 32's sustain is decreasing at rate 127 (ADSR2 0x5FE8)");
  check(adsr.releaseExponential && adsr.releaseShift == 8,
        "art 32's release is exponential at rate 8 (ADSR2 0x5FE8)");

  // The events, in order: tempo (rescaled), program change, note, drum on, drum note, end.
  const std::vector<Event>& events = seq.tracks[0].events;
  bool sawTempo = false, sawProgram = false, sawNote = false, sawDrumOn = false, sawDrumNote = false;
  for (const Event& e : events) {
    if (e.opcode == 0xE8 && e.operandBytes == 2) {
      const auto word = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      const auto expected = static_cast<std::uint16_t>(std::lround(0x4444 * (214.998204 / 218.453333)));
      check(word == expected, "the 0xFC 0x00 tempo is rescaled into the model's own law");
      sawTempo = true;
    } else if (e.opcode == 0xA1) {
      check(e.operand == 32, "the direct program change names articulation 32");
      sawProgram = true;
    } else if (e.category == Category::Note && !sawDrumOn) {
      check(e.key == 84, "the melodic note keeps its own octave (7 * 12)");
      check(e.deltaTime == 48 && e.duration == 46, "the note carries the written span and the two-tick cut");
      sawNote = true;
    } else if (e.opcode == 0xEC) {
      sawDrumOn = true;
    } else if (e.category == Category::Note && sawDrumOn) {
      check(e.key == 24, "a drum note ignores the octave register (24 + relative)");
      sawDrumNote = true;
    }
  }
  check(sawTempo, "a tempo event is emitted");
  check(sawProgram, "a program change is emitted");
  check(sawNote, "the melodic note is emitted");
  check(sawDrumOn, "the drum-on becomes the model's 0xEC");
  check(sawDrumNote, "the drum note is emitted");

  // The model's own kit decode must reach the six-byte record the image holds.
  check(seq.drumKits.size() == 1, "the model decodes the kit the sequence names");
  if (!seq.drumKits.empty()) {
    const auto& record = seq.drumKits[0].records[0];
    check(record.articulation == 33, "kit record 0 names articulation 33");
    check(record.relUnityKey == 60, "kit record 0 carries its own relative unity key");
    check(record.attenuation == 9070, "kit record 0 carries its attenuation");
    check(record.reverb, "kit record 0 carries VERSION_2's reverb flag");
    check(record.used, "kit record 0 is used");
    check(!seq.drumKits[0].records[1].used, "an all-zero record is an unused key");
  }

  const auto pcm = render(seq, bank, 1.0);
  check(rms(pcm) > 10.0, "the synthetic song renders real audio");
}

void testSyntheticControlFlowAndSilence() {
  std::printf("[1b] synthetic counted loops, tempo fade, and unresolved-art silence\n");
  // Build a 1-track VERSION_2 sequence with:
  //   FC 00 (tempo 0x8000), FC 01 (fade over 48 ticks to 0x4000),
  //   A1 20, A5 04, C8, [note C4(24), A6], C9 02, A5 04, C8, note C4(48), C9 02, FC 06 back to second C8
  // Total intro: 48 ticks; loop body: 96 ticks -> L_start = 48, L_end = 144.
  std::vector<std::uint8_t> image(0x11C0, 0);
  std::memcpy(image.data(), "AKAO", 4);
  put16(image, 0x04, 0x0008);
  put16(image, 0x06, 0x0030);
  put16(image, 0x08, 0x0001);
  put32(image, 0x10, 0x00000001);
  put16(image, 0x20, 0x0000);

  std::size_t at = 0x22;
  image[at++] = 0xFC; image[at++] = 0x00; put16(image, at, 0x8000); at += 2;
  image[at++] = 0xFC; image[at++] = 0x01; image[at++] = 48; put16(image, at, 0x4000); at += 2;
  image[at++] = 0xA1; image[at++] = 32;
  image[at++] = 0xA5; image[at++] = 0x04;
  image[at++] = 0xC8;
  image[at++] = 0x03;  // C, 24 ticks
  image[at++] = 0xA6;  // octave up inside counted loop
  image[at++] = 0xC9; image[at++] = 0x02;
  const std::size_t bodyAt = at;
  image[at++] = 0xA5; image[at++] = 0x04;
  image[at++] = 0xC8;
  image[at++] = 0x02;  // C, 48 ticks
  image[at++] = 0xC9; image[at++] = 0x02;
  image[at++] = 0xFC; image[at++] = 0x06;
  const std::int32_t relBack = static_cast<std::int32_t>(bodyAt) - static_cast<std::int32_t>(at + 2);
  put16(image, at, static_cast<std::uint16_t>(relBack & 0xFFFF));
  at += 2;

  const std::size_t coll = 0x1000;
  std::memcpy(image.data() + coll, "AKAO", 4);
  put16(image, coll + 0x06, 0);
  put32(image, coll + 0x10, 0x8000);
  put32(image, coll + 0x14, 0x100);
  put32(image, coll + 0x18, 32);
  put32(image, coll + 0x1C, 34);
  for (int i = 0; i < 2; ++i) {
    const std::size_t art = coll + 0x40 + static_cast<std::size_t>(i) * 0x40;
    put32(image, art + 0x00, 0x8000 + static_cast<std::uint32_t>(i) * 0x100);
    put32(image, art + 0x04, 0x8010 + static_cast<std::uint32_t>(i) * 0x100);
    const std::uint8_t fields[8] = {0, 15, 15, 127, 8, 5, 3, 7};
    std::memcpy(image.data() + art + 8, fields, 8);
    put32(image, art + 0x10, 0x1000u);
  }
  const std::size_t section = coll + 0x40 + 2 * 0x40;
  for (std::size_t block = 0; block < 0x100; block += 16) {
    image[section + block] = 0x00;
    for (std::size_t i = 1; i < 16; ++i) image[section + block + i] = 0x78;
  }

  auto imported = akseq::codec::akao::importPe(image, 0x80100000);
  check(imported.ok(), "synthetic control-flow image imports");
  if (imported.ok()) {
    const Sequence& seq = imported.value.sequence;
    const auto& events = seq.tracks[0].events;
    int noteKeys[4]{};
    int notesSeen = 0;
    int c9Count = 0;
    int tempoCount = 0;
    bool monotonic = true;
    std::int32_t prevTick = -1;
    for (const Event& e : events) {
      if (e.tick < prevTick) monotonic = false;
      prevTick = e.tick;
      if (e.opcode == 0xC9) ++c9Count;
      if (e.opcode == 0xE8) ++tempoCount;
      if (e.category == Category::Note && notesSeen < 4) noteKeys[notesSeen++] = e.key;
    }
    check(monotonic, "emitted events are strictly monotonic in tick");
    check(c9Count == 0, "counted 0xC8..0xC9 loops are executed rather than left in the stream");
    check(tempoCount > 2, "0xFC 0x01 TempoFade expands into stepped 0xE8 events");
    check(notesSeen == 4 && noteKeys[0] == 48 && noteKeys[1] == 60 && noteKeys[2] == 48 &&
              noteKeys[3] == 48,
          "octave change inside 0xC8..0xC9 plays 48, 60 and resets to 48 in the body");

    akseq::play::PlayerOptions opts;
    opts.sampleRate = kSampleRate;
    opts.bank = std::make_shared<const akseq::play::AkaoBank>(imported.value.bank);
    opts.loop = true;
    akseq::play::Player player(seq, opts);
    check(player.hasLoop(), "synthetic looping PE track exposes a single Player loop");
    check(player.loopStartTick() == 48 && player.loopEndTick() == 144,
          "Player loop range is exact 48..144");
  }

  // Unresolved art (art 10 < 32) and art==0 drum record must render exact silence, NEVER preview sine wave.
  std::vector<std::uint8_t> silentImg = syntheticImage();
  // Patch syntheticImage's 0xA1 32 -> 0xA1 10 and drum record 0 art 33 -> art 0, atten 0.
  for (std::size_t i = 0x22; i < 0x32; ++i) {
    if (silentImg[i] == 0xA1 && silentImg[i + 1] == 32) {
      silentImg[i + 1] = 10;
      break;
    }
  }
  silentImg[0x40 + 0] = 0;
  put16(silentImg, 0x40 + 2, 0);
  auto silentImported = akseq::codec::akao::importPe(silentImg, 0x80100000);
  check(silentImported.ok(), "unresolved-art/unused-drum image imports");
  if (silentImported.ok()) {
    const auto pcm = render(silentImported.value.sequence, silentImported.value.bank, 1.0);
    check(rms(pcm) == 0.0, "unresolved art and art-0 drum record render exact silence (no sine wave)");
  }
}

// ---- [2] the fixture set --------------------------------------------------------------------------

struct Loaded {
  bool ok = false;
  std::string detail;
  std::vector<std::uint8_t> image;
  std::uint32_t loadVma = 0;
  double tagSeconds = 0.0;  // the container's `length` tag, the unroll window
  PeImport import;
};

Loaded loadSong(const fs::path& file) {
  Loaded out;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    out.detail = std::string("chain: ") + akseq::base::codeName(chain.error.code);
    return out;
  }
  if (!chain.value.empty()) {
    if (auto tag = chain.value.front().tags.find("length")) {
      if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) out.tagSeconds = *parsed;
    }
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = std::string("flatten: ") + akseq::base::codeName(program.error.code) + " " +
                 program.error.detail;
    return out;
  }
  out.image = std::move(program.value.image);
  out.loadVma = program.value.loadVma;
  akseq::codec::akao::PeImportOptions options;
  options.maxSeconds = out.tagSeconds;
  auto imported = akseq::codec::akao::importPe(out.image, out.loadVma, options);
  if (!imported.ok()) {
    out.detail = std::string("import: ") + akseq::base::codeName(imported.error.code) + " " +
                 imported.error.detail;
    return out;
  }
  out.import = std::move(imported.value);
  out.ok = true;
  return out;
}

int testFixtures(const fs::path& dir) {
  std::printf("[2] PE_PSF fixture set\n");
  std::vector<fs::path> songs;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".psf") songs.push_back(entry.path());
  }
  std::sort(songs.begin(), songs.end());
  check(!songs.empty(), "the fixture directory holds .psf documents");
  if (songs.empty()) return 0;

  int imported = 0;
  int rendered = 0;
  for (const fs::path& song : songs) {
    const std::string name = song.filename().string();
    Loaded loaded = loadSong(song);
    if (!loaded.ok) {
      check(false, name + ": " + loaded.detail);
      continue;
    }
    ++imported;
    const Sequence& seq = loaded.import.sequence;
    const akseq::play::AkaoBank& bank = loaded.import.bank;

    // The registry must name this driver, and the FF7 decoder must not have claimed it first.
    akseq::driver::InputBytes bytes;
    bytes.image = loaded.image;
    bytes.loadVma = loaded.loadVma;
    bytes.kind = akseq::driver::InputKind::PsfImage;
    const akseq::driver::InputDriver* driver = akseq::driver::detectInputDriver(bytes);
    check(driver != nullptr && driver->id() == "pe", name + ": the pe driver claims the image");

    check(!seq.tracks.empty(), name + ": at least one track");
    check(seq.noteCount > 0, name + ": at least one note");
    check(!bank.empty(), name + ": the bank carries samples and articulations");
    check(bank.programMap.size() >= bank.articulations.size(),
          name + ": the program map covers every row");

    // Every program the sequence writes must resolve to a row that exists.
    bool programsOk = true;
    for (const auto& track : seq.tracks) {
      for (const Event& e : track.events) {
        if (e.opcode != 0xA1 && e.opcode != 0xF2) continue;
        const auto program = static_cast<std::size_t>(e.operand);
        if (program >= bank.articulations.size() || bank.programMap[program] != e.operand) {
          programsOk = false;
        }
      }
    }
    check(programsOk, name + ": every program change names a row the bank has");

    // A song whose sequence names a kit must carry it in the model, six bytes per record.
    bool sawDrumOn = false;
    for (const auto& track : seq.tracks) {
      for (const Event& e : track.events) {
        if (e.opcode == 0xEC) sawDrumOn = true;
      }
    }
    if (sawDrumOn) {
      check(!seq.drumKits.empty(), name + ": the model decodes the kit the sequence names");
    }

    const auto pcm = render(seq, bank, 2.0);
    const double level = rms(pcm);
    check(level > 10.0, name + ": the song renders real audio (RMS " + std::to_string(level) + ")");
    if (level > 10.0) ++rendered;

    // Counted loops must be fully executed (no leftover 0xC9) and ticks monotonic.
    bool hasC9 = false;
    bool monotonic = true;
    for (const auto& track : seq.tracks) {
      std::int32_t prevTick = -1;
      for (const Event& e : track.events) {
        if (e.opcode == 0xC9) hasC9 = true;
        if (e.tick < prevTick) monotonic = false;
        prevTick = e.tick;
      }
    }
    check(!hasC9, name + ": no leftover unexpanded 0xC9 in emitted events");
    check(monotonic, name + ": track events are monotonic in tick");

    // A song whose tracks loop must expose a loop (commensurate) or reach its length tag (drifting).
    std::printf("  %-42s tracks %2zu looping %2d  unrolled %.1f s  tag %.1f s\n", name.c_str(),
                seq.tracks.size(), loaded.import.stats.loopingTracks,
                loaded.import.stats.sequenceSeconds, loaded.tagSeconds);
    check(loaded.import.stats.sequenceSeconds > 0.0, name + ": the import covers some of the song");
    if (loaded.import.stats.loopingTracks > 0 && loaded.tagSeconds > 0.0) {
      bool anyCa = false;
      for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
          if (e.opcode == 0xCA) anyCa = true;
        }
      }
      if (!anyCa) {
        check(loaded.import.stats.sequenceSeconds + 1.0 >= loaded.tagSeconds,
              name + ": a drifting looping song is unrolled to the container's length tag");
      }
    }

    if (name == "102 Waiting for Something Happens.psf" ||
        name == "104 Se Il Mio Amore Sta Vincino.psf") {
      akseq::play::PlayerOptions opts;
      opts.sampleRate = kSampleRate;
      opts.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
      akseq::play::Player player(seq, opts);
      check(!player.hasLoop(), name + ": linear song has no loop");
    } else if (name == "119 Theme of Aya.psf" || name == "107 Theme of Mitochondria.psf" ||
               name == "204 Kyrie.psf" || name == "205 Across the View.psf") {
      akseq::play::PlayerOptions opts;
      opts.sampleRate = kSampleRate;
      opts.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
      opts.loop = true;
      akseq::play::Player player(seq, opts);
      check(player.hasLoop(), name + ": commensurate looping song exposes a single Player loop");
      if (name == "119 Theme of Aya.psf") {
        check(player.loopStartTick() == 4608 && player.loopEndTick() == 6144,
              "119 Theme of Aya loops 4608..6144");
        check(!seq.drumKits.empty() && !seq.drumKits[0].records[0].used &&
                  !seq.drumKits[0].records[4].used && !seq.drumKits[0].records[7].used &&
                  !seq.drumKits[0].records[9].used,
              "119 Theme of Aya marks art=0 atten=0 drum records as unused");
      } else if (name == "107 Theme of Mitochondria.psf") {
        check(player.loopStartTick() == 1536 && player.loopEndTick() == 6144,
              "107 Theme of Mitochondria loops 1536..6144");
      } else if (name == "204 Kyrie.psf") {
        check(player.loopStartTick() == 2496 && player.loopEndTick() == 4032,
              "204 Kyrie loops 2496..4032");
      } else if (name == "205 Across the View.psf" && seq.tracks.size() >= 20) {
        // Tracks 16..19 only use unresolved art 10; playing them alone must produce exact silence.
        Sequence unresolvedOnly = seq;
        unresolvedOnly.tracks = {seq.tracks[16], seq.tracks[17], seq.tracks[18], seq.tracks[19]};
        const auto silentPcm = render(unresolvedOnly, bank, 2.0);
        check(rms(silentPcm) == 0.0,
              "205 Across the View unresolved tracks 16..19 render exact silence (no sine wave)");
      }
    } else if (name == "209 UB.psf") {
      check(loaded.import.stats.sequenceSeconds > 135.0,
            "209 UB decodes all 4 conditional phases (> 135 s; 142.8 s vs cutting off in Phase 1/2)");
      bool hasP2 = false, hasP3 = false, hasP4 = false;
      for (const auto& m : seq.markers) {
        if (m.name == "0xFC 0x07 Phase 2") hasP2 = true;
        if (m.name == "0xFC 0x07 Phase 3") hasP3 = true;
        if (m.name == "0xFC 0x07 Phase 4") hasP4 = true;
      }
      check(hasP2 && hasP3 && hasP4,
            "209 UB records 0xFC 0x07 Phase 2, Phase 3, and Phase 4 transition markers");
      bool sawBossNotesAfterBreakout = false;
      bool sawLatePhaseNotes = false;
      for (const auto& track : seq.tracks) {
        bool onBossArt = false;
        for (const Event& e : track.events) {
          if (e.opcode == 0xA1) {
            onBossArt = (e.operand == 46 || e.operand == 47 || e.operand == 48);
          } else if (e.category == Category::Note) {
            if (onBossArt && e.tick >= 2304) sawBossNotesAfterBreakout = true;
            if (e.tick >= 15000) sawLatePhaseNotes = true;
          }
        }
      }
      check(sawBossNotesAfterBreakout,
            "209 UB emits notes using boss arts 46..48 after tick 2304");
      check(sawLatePhaseNotes,
            "209 UB emits late Phase 3/4 notes past tick 15000");
    } else if (name == "216 Someone Calls Memorias.psf") {
      check(loaded.import.stats.sequenceSeconds < 120.0,
            "216 Someone Calls Memorias ignores zero-padding cond=1 targets");
    }

    // THE ORACLE HALF, for the one song whose driver trace was measured. `120 Under the Progress` was
    // traced for 20 s through the PSF-SPU core: these are the sample start addresses the DRIVER keyed
    // voices at and the ADSR register pairs it keyed them with. Every one must be a row this import
    // built, which is what makes "it plays" a measurement rather than a non-silent buffer.
    if (name == "120 Under the Progress.psf") {
      const std::uint32_t measuredStarts[] = {0x8000, 0x8A80, 0xE110, 0x216A0,
                                              0x2A9D0, 0x2CD60, 0x2ED30, 0x45E30};
      for (std::uint32_t start : measuredStarts) {
        bool found = false;
        for (const auto& row : bank.articulations) {
          if (row.spuStart == start) found = true;
        }
        check(found, "the driver keyed a voice at SPU 0x" + std::to_string(start) +
                         " and the bank has that row");
      }
      const std::uint16_t measuredAdsr[][2] = {
          {0x80FF, 0x5FE8}, {0x80FF, 0x5FC8}, {0x00FF, 0xDFC8}, {0x80FF, 0x4F08}, {0x80FF, 0x5FCC}};
      for (const auto& measured : measuredAdsr) {
        bool found = false;
        for (const auto& row : bank.articulations) {
          const std::uint16_t adsr1 = static_cast<std::uint16_t>(
              (row.adsr.attackExponential ? 0x8000u : 0u) |
              (static_cast<std::uint16_t>(row.adsr.attackShift) << 10) |
              (static_cast<std::uint16_t>(row.adsr.attackStep) << 8) |
              (static_cast<std::uint16_t>(row.adsr.decayShift) << 4) |
              static_cast<std::uint16_t>(row.adsr.sustainLevel));
          const std::uint16_t adsr2 = static_cast<std::uint16_t>(
              (row.adsr.sustainExponential ? 0x8000u : 0u) |
              (row.adsr.sustainDecreasing ? 0x4000u : 0u) |
              (static_cast<std::uint16_t>(row.adsr.sustainShift) << 8) |
              (static_cast<std::uint16_t>(row.adsr.sustainStep) << 6) |
              (row.adsr.releaseExponential ? 0x0020u : 0u) |
              static_cast<std::uint16_t>(row.adsr.releaseShift));
          if (adsr1 == measured[0] && adsr2 == measured[1]) found = true;
        }
        check(found, "the driver keyed a voice with ADSR " + std::to_string(measured[0]) + "/" +
                         std::to_string(measured[1]) + " and the bank has that row");
      }
    }
  }
  std::printf("  imported %d of %zu song(s); %d rendered audio\n", imported, songs.size(), rendered);
  check(imported == static_cast<int>(songs.size()), "every fixture document imports");

  // THE END-TO-END HALF, on the song the unroll was written for. `204 Kyrie` is the user's own report
  // ("plays a repeat pattern and then an opera line to silence"): its tracks all loop, so the unrolled
  // model must still be sounding at the END of the container's window, not only in its first pass. The
  // driver's own trace agrees - it keys 418 notes over 150 s and is still playing at the end.
  for (const fs::path& song : songs) {
    if (song.filename() != "204 Kyrie.psf") continue;
    Loaded loaded = loadSong(song);
    if (!loaded.ok) break;
    const double window = loaded.tagSeconds > 0.0 ? loaded.tagSeconds : 150.0;
    const auto pcm = render(loaded.import.sequence, loaded.import.bank, window, /*loop=*/true);
    const std::size_t frames = pcm.size();
    const std::size_t tail = std::min<std::size_t>(frames, static_cast<std::size_t>(10.0 * kSampleRate));
    std::vector<std::int16_t> last(pcm.begin() + static_cast<std::ptrdiff_t>(frames - tail), pcm.end());
    const double tailLevel = rms(last);
    std::printf("  204 Kyrie: rendered %.0f s, the last 10 s RMS %.1f\n", window, tailLevel);
    check(tailLevel > 10.0, "204 Kyrie is still sounding at the end of its playback window");
  }
  return imported;
}

}  // namespace

int main() {
  testSynthetic();
  testSyntheticControlFlowAndSilence();

  const fs::path dir = AKSEQ_PE_DIR;
  if (!fs::exists(dir)) {
    std::printf("PE_PSF fixture set absent (%s) - SKIP\n", dir.string().c_str());
    return g_failures == 0 ? 3 : 1;
  }
  testFixtures(dir);

  std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
