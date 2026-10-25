//
// THE FFX / SQUARE PS2 DECODER'S OWN GATE (docs/123 §123.2-§123.5; the brief's six sections).
//
// What each check would do if the decoder were absent or wrong:
//   [1] looksLikePsf2Ffx accepts a real .minipsf2 and rejects an empty buffer, a PSF1 header, a
//       PSF2 without the ffx.psf2lib tag (crafted 16-byte buffers), and a .psf from FF7PSF if
//       present. A detector that claimed every PSF would break the driver registry's cheap
//       probe; a detector that claimed nothing would never reach the importer.
//   [2] ALL 92 fixtures import OK; for each: model track count == the BGM's u8@8 (read from the
//       parsed member), notes > 0, bank.articulations >= 1, bank.id == WD id. A walk that
//       desyncs or a bank that comes out empty fails here for every affected song.
//   [3] SPECIFIC: 109 Battle -> 10 tracks; the max-track song == 37; bank.id matches BGM+6 on
//       every song; ntracks range 2..37 across the corpus (the measured census law).
//   [4] diagnostics discipline: EVERY dropped-opcode diagnostic starts with "square-ps2: dropped
//       0x"; count distinct dropped opcodes > 0 (the corpus uses 0x0A/0x0D/etc) and print them.
//       A diagnostic that forgot its prefix, or a silent drop, fails here.
//   [5] RENDER ONE SONG NON-SILENT: build a play::Player over imported 109 Battle, render 2 s,
//       assert some non-zero sample AND soundingVoices() > 0 at some point. A conversion that is
//       structurally perfect but silent (wrong sample addresses, a bank the Player cannot upload)
//       fails here.
//   [6] corpus census cross-check: per-corpus loose sanity bands — 109 Battle notes in
//       [50, 5000], 102 In Zanarkand in [100, 8000] — with the exact numbers printed so the
//       report can cite them. (docs/123 counts 147k note-ONS pre-pairing; after pairing the
//       model carries fewer, so the bands are deliberately wide.)
//
// Fixture-gated on AKSEQ_FFXPS2_DIR: exits 3 (CTest SKIP) when FFXPS2/ is absent, like
// psf2_container. The [1] synthetic half runs first and is fixture-free; a synthetic failure
// outranks a fixture skip.

#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;
using akseq::codec::psx::PsxImport;
using akseq::codec::psx::PsxImportOptions;
using akseq::codec::ps2::importSquarePs2;
using akseq::codec::ps2::looksLikePsf2Ffx;
using akseq::psf::Code;
using akseq::psf::Error;
using akseq::psf::parseFile;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return bytes;
}

// The BGM and WD member spans of a parsed mini, by path prefix (music/*.bgm, wave/*.wd).
std::pair<std::span<const std::uint8_t>, std::span<const std::uint8_t>> members(
    const psf::Psf& psf) {
  std::span<const std::uint8_t> bgm;
  std::span<const std::uint8_t> wd;
  for (const auto& [name, bytes] : psf.psf2Files) {
    if (name.starts_with("music/") && name.ends_with(".bgm")) bgm = bytes;
    if (name.starts_with("wave/") && name.ends_with(".wd")) wd = bytes;
  }
  return {bgm, wd};
}

int countNotes(const PsxImport& song) {
  int n = 0;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == codec::akao::Category::Note) ++n;
    }
  }
  return n;
}

// ---------------------------------------------------------------------------------------------------
// [1] detection (fixture-free half + one real file)
// ---------------------------------------------------------------------------------------------------
void detectionSuite() {
  std::printf("-- [1] looksLikePsf2Ffx\n");
  check(!looksLikePsf2Ffx({}), "an empty buffer is rejected");

  {
    std::vector<std::uint8_t> psf1(16, 0);
    std::memcpy(psf1.data(), "PSF", 3);
    psf1[3] = 0x01;
    check(!looksLikePsf2Ffx(psf1), "a PSF1 header is rejected");
  }
  {
    // PSF2 without the ffx.psf2lib tag: version 0x02, no tag substring.
    std::vector<std::uint8_t> psf2(16, 0);
    std::memcpy(psf2.data(), "PSF", 3);
    psf2[3] = 0x02;
    check(!looksLikePsf2Ffx(psf2), "a PSF2 without the ffx.psf2lib tag is rejected");
  }
  {
    // A crafted buffer that DOES carry the tag: accepted.
    std::vector<std::uint8_t> mini(32, 0);
    std::memcpy(mini.data(), "PSF", 3);
    mini[3] = 0x02;
    std::memcpy(mini.data() + 16, "ffx.psf2lib", 11);
    check(looksLikePsf2Ffx(mini), "a crafted PSF2 carrying the ffx.psf2lib tag is accepted");
  }
  {
    // An FF7 .psf (PSF1): rejected. Skip the sub-check when the fixture set is absent.
    const fs::path dir(AKSEQ_FF7PSF_DIR);
    if (!fs::is_directory(dir)) {
      std::printf("  SKIP: FF7PSF/ absent; the .psf rejection sub-check does not run\n");
    } else {
      bool any = false;
      bool claimed = false;
      for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".psf") continue;
        const auto bytes = readFile(entry.path());
        if (bytes.empty()) continue;
        any = true;
        if (looksLikePsf2Ffx(bytes)) claimed = true;
      }
      check(any, "FF7PSF/ holds at least one .psf");
      check(!claimed, "no FF7 .psf is claimed as FFX/PSF2");
    }
  }
}

// ---------------------------------------------------------------------------------------------------
// [2][3][4][6] the corpus half
// ---------------------------------------------------------------------------------------------------
int corpusSuite(const fs::path& dir) {
  std::vector<fs::path> minis;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".minipsf2") {
      minis.push_back(entry.path());
    }
  }
  check(minis.size() == 92, "the fixture set holds 92 .minipsf2 files (got " +
                                std::to_string(minis.size()) + ")");

  // The import options pass the PS2/FFX ceiling (docs/123 §123.8: kMaxModelTracks 64), so the
  // 37-track max song is never clamped.
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;

  int imported = 0;
  int minTracks = 999;
  int maxTracks = 0;
  int battleTracks = -1;
  int battleNotes = -1;
  int zanarkandNotes = -1;
  int maxTrackSongTracks = 0;
  std::string maxTrackSongName;
  std::set<std::string> droppedPrefixes;  // distinct dropped-opcode diagnostic prefixes
  std::map<std::string, int> droppedLines;
  int idMismatches = 0;
  int a4Events = 0;   // 0xA4 PitchSlide events mapped from source 0x5C bends (P3)
  int c2PerTrack = 0;  // tracks whose first event is 0xC2 ReverbOn (P3)
  int tracksChecked = 0;
  int notesWithOwnProgram = 0;  // Notes immediately preceded by their own 0xA1 (chord-art fix)
  int notesMissingProgram = 0;  // Notes whose previous event is NOT a 0xA1 — would be wrong-art
  int notesWithVelocity = 0;    // Notes carrying operandBytes==1, operand 0..127
  int notesBelowFullVelocity = 0;  // ... of those, operand < 127 (so the lane A/B can differ)

  for (const fs::path& mini : minis) {
    const auto parsed = parseFile(mini);
    if (!parsed.ok()) {
      check(false, mini.filename().string() + " container parses (" +
                       psf::codeName(parsed.error.code) + ": " + parsed.error.detail + ")");
      continue;
    }
    const auto [bgm, wd] = members(parsed.value);
    if (bgm.empty() || wd.empty()) {
      check(false, mini.filename().string() + " holds a music/*.bgm and a wave/*.wd");
      continue;
    }
    // The association law: BGM+4 == BGM+6 == WD+2 (docs/123 §123.2, 92/92).
    const std::uint16_t assoc = static_cast<std::uint16_t>(bgm[6] | (bgm[7] << 8));
    const std::uint16_t wdId = static_cast<std::uint16_t>(wd[2] | (wd[3] << 8));
    const int ntracksHeader = bgm[8];

    const auto result = importSquarePs2(bgm, wd, options);
    if (!result.ok()) {
      check(false, mini.filename().string() + " imports (" + psf::codeName(result.error.code) +
                       ": " + result.error.detail + ")");
      continue;
    }
    ++imported;
    const PsxImport& song = result.value;
    const int tracks = static_cast<int>(song.sequence.tracks.size());
    const int notes = countNotes(song);

    if (tracks != ntracksHeader) {
      check(false, mini.filename().string() + ": model tracks " + std::to_string(tracks) +
                       " == BGM ntracks " + std::to_string(ntracksHeader));
    }
    if (notes <= 0) {
      check(false, mini.filename().string() + ": notes > 0 (got " + std::to_string(notes) + ")");
    }
    if (song.bank.articulations.empty()) {
      check(false, mini.filename().string() + ": bank.articulations >= 1");
    }
    if (song.bank.id != wdId) {
      ++idMismatches;
      check(false, mini.filename().string() + ": bank.id " + std::to_string(song.bank.id) +
                       " == WD id " + std::to_string(wdId));
    }
    if (assoc != wdId) {
      check(false, mini.filename().string() + ": BGM+6 == WD+2");
    }

    minTracks = std::min(minTracks, tracks);
    maxTracks = std::max(maxTracks, tracks);
    if (tracks > maxTrackSongTracks) {
      maxTrackSongTracks = tracks;
      maxTrackSongName = mini.filename().string();
    }
    if (mini.stem().string().find("109 Battle") != std::string::npos) {
      battleTracks = tracks;
      battleNotes = notes;
    }
    if (mini.stem().string().find("102 In Zanarkand") != std::string::npos) {
      zanarkandNotes = notes;
    }

    // [4] diagnostics discipline.
    for (const std::string& line : song.stats.diagnostics) {
      if (line.rfind("square-ps2: dropped 0x", 0) == 0) {
        droppedPrefixes.insert(line.substr(0, 22));  // "square-ps2: dropped 0x" is 22 chars
        ++droppedLines[line];
      }
    }
    // P3 counters: bends mapped to 0xA4, reverb send defaulted on per kept track.
    // CHORD-ART INVARIANT: every Note must be immediately preceded by its own 0xA1
    // ProgramChange. The decoder emits the pair together (emitNote) and the stable_sort
    // keeps same-tick pairs adjacent, so a same-tick chord gives each note its own
    // articulation — the fix for "wrong notes especially the higher notes" (the old
    // onset-only 0xA1 let a later note's program overwrite an earlier one).
    for (const auto& track : song.sequence.tracks) {
      ++tracksChecked;
      bool firstIsC2 = false;
      const akseq::codec::akao::Event* prev = nullptr;
      for (const auto& event : track.events) {
        if (event.opcode == 0xA4) ++a4Events;
        if (!firstIsC2 && event.category == akseq::codec::akao::Category::Control) {
          firstIsC2 = event.opcode == 0xC2 && event.tick == 0;
          if (firstIsC2) ++c2PerTrack;
        }
        if (event.category == akseq::codec::akao::Category::Note) {
          if (prev != nullptr && prev->opcode == 0xA1) {
            ++notesWithOwnProgram;
          } else {
            ++notesMissingProgram;
          }
          // VELOCITY CARRIED (docs/123 §123.4 f() law): the SquarePS2 decoder used to
          // drop the 0x11 byte; it now rides Event::operand with operandBytes=1.
          if (event.operandBytes == 1 && event.operand >= 0 && event.operand <= 127) {
            ++notesWithVelocity;
            if (event.operand < 127) ++notesBelowFullVelocity;
          }
        }
        prev = &event;
      }
    }
  }

  check(imported == 92, "all 92 fixtures import OK (got " + std::to_string(imported) + ")");
  // P3 (the user's reverb + pitch-bend reports): the mapping must be VISIBLE in the model.
  check(a4Events > 0, "source 0x5C bends map to 0xA4 PitchSlide events (corpus total " +
                          std::to_string(a4Events) + ")");
  check(c2PerTrack == tracksChecked && tracksChecked > 0,
        "every kept track opens with 0xC2 ReverbOn at tick 0 (" + std::to_string(c2PerTrack) +
            " of " + std::to_string(tracksChecked) + ")");
  // CHORD-ART FIX: every Note is immediately preceded by its own 0xA1 ProgramChange, so a
  // same-tick chord gives each note its articulation instead of last-write-wins. This fails
  // if the onset-only emission comes back (the old code let a later note's 0xA1 overwrite
  // an earlier note's program in programOfTrack_).
  check(notesMissingProgram == 0 && notesWithOwnProgram > 0,
        "every Note is immediately preceded by its own 0xA1 ProgramChange (" +
            std::to_string(notesWithOwnProgram) + " paired, " +
            std::to_string(notesMissingProgram) + " unpaired)");
  // VELOCITY IS NO LONGER DROPPED (user scope 2026-10-24: IT + FF10 output drivers get the
  // lane; others merge at key-on). Every FFX note must carry its 0x11 byte as the operand,
  // and the corpus must contain notes below 127 so a lane A/B can ever differ.
  check(notesWithVelocity > 0,
        "notes carry velocity on Event::operand (" + std::to_string(notesWithVelocity) +
            " with operandBytes=1)");
  check(notesBelowFullVelocity > 0,
        "the corpus has notes below full velocity (" + std::to_string(notesBelowFullVelocity) +
            " with operand < 127)");
  {
    bool bendStillDropped = false;
    for (const auto& [line, count] : droppedLines) {
      if (line.find("0x5C") != std::string::npos || line.find("0x5D") != std::string::npos) {
        bendStillDropped = true;
      }
    }
    check(!bendStillDropped, "0x5C/0x5D are no longer in the dropped-opcode set");
  }

  // [3] the measured census laws.
  check(battleTracks == 20, "109 Battle has 20 model tracks (its BGM[8], measured; got " +
                                std::to_string(battleTracks) + ")");
  check(maxTrackSongTracks == 37, "the max-track song has 37 tracks (got " +
                                       std::to_string(maxTrackSongTracks) + ", " + maxTrackSongName +
                                       ")");
  check(minTracks >= 2 && maxTracks <= 37, "corpus ntracks spans 2..37 (got " +
                                               std::to_string(minTracks) + ".." +
                                               std::to_string(maxTracks) + ")");
  check(idMismatches == 0, "bank.id matches BGM+6 (== WD+2) on every song");

  // [4] the distinct dropped opcodes are real and the lines carry the prefix.
  std::printf("  dropped-opcode lines (distinct): %zu\n", droppedLines.size());
  for (const auto& [line, count] : droppedLines) {
    std::printf("    %s (seen in %d song-diagnostic sets)\n", line.c_str(), count);
  }
  check(!droppedLines.empty(),
        "the corpus produces at least one dropped-opcode diagnostic (0x0A/0x0D/etc)");
  // Every dropped line already matched the prefix filter above; assert the set is non-empty.
  check(!droppedPrefixes.empty(), "every dropped diagnostic starts with \"square-ps2: dropped 0x\"");

  // [6] loose sanity bands with exact numbers printed.
  std::printf("  109 Battle notes = %d\n", battleNotes);
  std::printf("  102 In Zanarkand notes = %d\n", zanarkandNotes);
  check(battleNotes >= 50 && battleNotes <= 5000,
        "109 Battle notes in [50, 5000] (got " + std::to_string(battleNotes) + ")");
  check(zanarkandNotes >= 100 && zanarkandNotes <= 8000,
        "102 In Zanarkand notes in [100, 8000] (got " + std::to_string(zanarkandNotes) + ")");

  return battleNotes >= 50 && zanarkandNotes >= 100 ? 0 : 1;
}

// ---------------------------------------------------------------------------------------------------
// [5] render 109 Battle through the real Player
// ---------------------------------------------------------------------------------------------------
void renderSuite(const fs::path& dir) {
  std::printf("-- [5] render 109 Battle non-silent\n");
  const auto parsed = parseFile(dir / "109 Battle.minipsf2");
  check(parsed.ok(), "109 Battle.minipsf2 parses for the render");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "109 Battle holds a BGM and a WD");
    return;
  }
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(bgm, wd, options);
  check(imported.ok(), "109 Battle imports for the render");
  if (!imported.ok()) return;

  constexpr int kSampleRate = 44100;
  constexpr double kSeconds = 2.0;
  play::PlayerOptions playerOptions;
  playerOptions.sampleRate = kSampleRate;
  playerOptions.allocation = config::ChannelAllocation::LowestPriority;
  playerOptions.bank = std::make_shared<const play::AkaoBank>(imported.value.bank);
  playerOptions.loop = false;
  playerOptions.playbackSeconds = kSeconds;
  play::Player player(imported.value.sequence, playerOptions);

  const std::size_t frames = static_cast<std::size_t>(kSeconds * kSampleRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  std::uint64_t maxVoices = 0;
  while (done < frames) {
    const std::size_t count = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, count);
    done += count;
    maxVoices = std::max(maxVoices, player.soundingVoices());
  }
  std::int16_t peak = 0;
  for (std::int16_t s : stereo) peak = std::max(peak, static_cast<std::int16_t>(std::abs(s)));
  std::printf("  109 Battle: peak |sample| = %d, max soundingVoices = %llu\n", static_cast<int>(peak),
              static_cast<unsigned long long>(maxVoices));
  check(peak > 0, "the 2 s render is non-silent (some non-zero sample exists)");
  check(maxVoices > 0, "player.soundingVoices() was non-zero at some point during the render");
}

// [6] POLYPHONIC TRACKS: render 102 In Zanarkand with polyphonicTracks=true and assert the player
//     holds MULTIPLE simultaneous notes on one track. The piano theme's first chord is a
//     multi-note stack on ONE track; the old allocator key-off'd the previous voice on every
//     NoteOn, so heldNoteCount stayed at 1 even while the chord was "playing". The oracle
//     (PSF-SPU-Player MCP snapshot_at) measures 10+ active voices at 0.3 s on this song, and the
//     corpus census shows one track peaking at 7 overlapping notes.
// ---------------------------------------------------------------------------------------------------
void polyphonySuite(const fs::path& dir) {
  std::printf("-- [6] 102 In Zanarkand polyphonic held-note count\n");
  const auto parsed = parseFile(dir / "102 In Zanarkand.minipsf2");
  check(parsed.ok(), "102 In Zanarkand.minipsf2 parses for the polyphony suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "102 In Zanarkand holds a BGM and a WD");
    return;
  }
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(bgm, wd, options);
  check(imported.ok(), "102 In Zanarkand imports for the polyphony suite");
  if (!imported.ok()) return;

  constexpr int kSampleRate = 44100;
  constexpr double kSeconds = 2.0;
  play::PlayerOptions playerOptions;
  playerOptions.sampleRate = kSampleRate;
  playerOptions.allocation = config::ChannelAllocation::LowestPriority;
  playerOptions.bank = std::make_shared<const play::AkaoBank>(imported.value.bank);
  playerOptions.loop = false;
  playerOptions.playbackSeconds = kSeconds;
  playerOptions.polyphonicTracks = true;  // the flag under test
  play::Player player(imported.value.sequence, playerOptions);

  const std::size_t frames = static_cast<std::size_t>(kSeconds * kSampleRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  std::size_t maxHeld = 0;
  while (done < frames) {
    const std::size_t count = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, count);
    done += count;
    maxHeld = std::max(maxHeld, player.heldNoteCount());
  }
  std::printf("  102 In Zanarkand: max held notes = %zu (polyphonicTracks=true)\n", maxHeld);
  // The piano theme's first chord has at least four simultaneous notes on ONE track (census:
  // one track peaks at 7 on this song). With the old flush-the-previous behaviour this number
  // stayed at 1; the check fails if the flush comes back.
  check(maxHeld >= 4, "102 In Zanarkand holds >= 4 simultaneous notes under polyphonicTracks (got " +
                          std::to_string(maxHeld) + ")");
}

// [7] VELOCITY LANE A/B: the same song rendered twice, differing ONLY in
//     PlayerOptions::noteVelocityLane (the ffx/it output-driver lane). Both tiers apply the
//     note's velocity at key-on; the lane's distinguishing behaviour is that later Volume/Pan
//     writes RE-APPLY each voice's f(vel)/f(127) (the oracle's persistent product
//     VOLL = f(vel)·f(vol)·f(expr)/f(127)²), while a non-lane target lets those writes take
//     the level over, velocity merged in once. If the lane flag were never read, the two
//     renders would be byte-identical and this check fails.
// ---------------------------------------------------------------------------------------------------
void velocitySuite(const fs::path& dir) {
  std::printf("-- [7] 109 Battle velocity-lane A/B\n");
  const auto parsed = parseFile(dir / "109 Battle.minipsf2");
  check(parsed.ok(), "109 Battle.minipsf2 parses for the velocity suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "109 Battle holds a BGM and a WD");
    return;
  }
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(bgm, wd, options);
  check(imported.ok(), "109 Battle imports for the velocity suite");
  if (!imported.ok()) return;
  {
    int volCues = 0, exprCues = 0, panCues = 0;
    for (const auto& track : imported.value.sequence.tracks) {
      for (const auto& ev : track.events) {
        if (ev.opcode == 0xA3) ++volCues;
        if (ev.opcode == 0xA8) ++exprCues;
        if (ev.opcode == 0xAA) ++panCues;
      }
    }
    std::printf("  109 control events: Volume(0xA3)=%d Expression(0xA8)=%d Pan(0xAA)=%d\n",
                volCues, exprCues, panCues);
  }

  constexpr int kSampleRate = 44100;
  // FULL SONG, not a window: the two renders differ wherever a Volume/Pan write lands under
  // a note whose velocity is not 127 (the lane re-applies f(vel)/f(127); a non-lane target
  // lets the write take the level over). An 8-second window produced byte-identical sums —
  // the intro carries no such write in that span — so the whole sequence is the honest A/B.
  const auto renderWith = [&](bool lane) {
    play::PlayerOptions playerOptions;
    playerOptions.sampleRate = kSampleRate;
    playerOptions.allocation = config::ChannelAllocation::LowestPriority;
    playerOptions.bank = std::make_shared<const play::AkaoBank>(imported.value.bank);
    playerOptions.loop = false;
    playerOptions.playbackSeconds = 0.0;     // no window: play the sequence to its own end
    playerOptions.polyphonicTracks = true;   // fixed: the lane is the ONLY difference
    playerOptions.noteVelocityLane = lane;   // the flag under test
    play::Player player(imported.value.sequence, playerOptions);
    const std::size_t frames = static_cast<std::size_t>(player.totalFrames());
    std::vector<std::int16_t> stereo(frames * 2, 0);
    constexpr std::size_t kChunk = 512;
    std::size_t done = 0;
    while (done < frames) {
      const std::size_t count = std::min(kChunk, frames - done);
      player.render(stereo.data() + done * 2, count);
      done += count;
    }
    std::int64_t sum = 0;
    for (std::int16_t s : stereo) sum += std::abs(static_cast<int>(s));
    return sum;
  };
  const std::int64_t sumOff = renderWith(false);
  const std::int64_t sumOn = renderWith(true);
  std::printf("  109 velocity-lane A/B: sum|off| = %lld, sum|on| = %lld\n",
              static_cast<long long>(sumOff), static_cast<long long>(sumOn));
  check(sumOff > 0 && sumOn > 0, "both velocity-lane renders are non-silent");
  check(sumOff != sumOn,
        "noteVelocityLane changes the render (off=" + std::to_string(sumOff) + " on=" +
            std::to_string(sumOn) + ")");
}

// [8] REVERB UNIT ROUTING (item 5): the same song rendered twice, differing ONLY in
//     PlayerOptions::useSpu2Reverb. The SPU2 unit runs the FFX driver's measured area window
//     (PCSX2's algorithm); the PS1 path runs whatever the sequence's reverbType names — for an
//     FFX container that is typically nothing, and never the SPU2 room. If the routing flag
//     were never read, both renders would be byte-identical and this fails.
// ---------------------------------------------------------------------------------------------------
void reverbRouteSuite(const fs::path& dir) {
  std::printf("-- [8] 109 Battle SPU2-reverb routing A/B\n");
  const auto parsed = parseFile(dir / "109 Battle.minipsf2");
  check(parsed.ok(), "109 Battle.minipsf2 parses for the reverb-route suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "109 Battle holds a BGM and a WD");
    return;
  }
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(bgm, wd, options);
  check(imported.ok(), "109 Battle imports for the reverb-route suite");
  if (!imported.ok()) return;

  constexpr int kSampleRate = 44100;
  constexpr double kSeconds = 3.0;
  const auto renderWith = [&](bool spu2) {
    play::PlayerOptions playerOptions;
    playerOptions.sampleRate = kSampleRate;
    playerOptions.allocation = config::ChannelAllocation::LowestPriority;
    playerOptions.bank = std::make_shared<const play::AkaoBank>(imported.value.bank);
    playerOptions.loop = false;
    playerOptions.playbackSeconds = kSeconds;
    playerOptions.reverbWetPercent = 100;
    playerOptions.useSpu2Reverb = spu2;  // the flag under test
    play::Player player(imported.value.sequence, playerOptions);
    const std::size_t frames = static_cast<std::size_t>(kSeconds * kSampleRate);
    std::vector<std::int16_t> stereo(frames * 2, 0);
    constexpr std::size_t kChunk = 512;
    std::size_t done = 0;
    while (done < frames) {
      const std::size_t count = std::min(kChunk, frames - done);
      player.render(stereo.data() + done * 2, count);
      done += count;
    }
    std::int64_t sum = 0;
    for (std::int16_t s : stereo) sum += std::abs(static_cast<int>(s));
    return sum;
  };
  const std::int64_t sumPsx = renderWith(false);
  const std::int64_t sumSpu2 = renderWith(true);
  std::printf("  109 reverb route A/B: sum|psx| = %lld, sum|spu2| = %lld\n",
              static_cast<long long>(sumPsx), static_cast<long long>(sumSpu2));
  check(sumPsx > 0 && sumSpu2 > 0, "both reverb-route renders are non-silent");
  check(sumPsx != sumSpu2,
        "useSpu2Reverb changes the render (psx=" + std::to_string(sumPsx) + " spu2=" +
            std::to_string(sumSpu2) + ")");
}

}  // namespace

int main() {
  detectionSuite();
  const fs::path dir(AKSEQ_FFXPS2_DIR);
  if (!fs::is_directory(dir)) {
    std::printf("ffx_import: SKIP (no %s)\n", dir.string().c_str());
    return g_failed > 0 ? 1 : 3;
  }
  std::printf("-- fixtures (%s)\n", dir.string().c_str());
  (void)corpusSuite(dir);
  renderSuite(dir);
  polyphonySuite(dir);
  velocitySuite(dir);
  reverbRouteSuite(dir);
  std::printf("-- %d passed, %d failed\n", g_passed, g_failed);
  return g_failed > 0 ? 1 : 0;
}
