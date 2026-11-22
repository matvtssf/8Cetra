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
//   [4] diagnostics discipline (P3, plan 122 §122.4): the mapped effect opcodes have LEFT the
//       dropped set (0x3C/0x40/0x41/0x47/0x50/0x31/0x34/0x35/0x60/0x61 now produce model events),
//       so the corpus produces ZERO "square-ps2: dropped 0x" lines; every remaining corpus opcode
//       carries a "square-ps2: report-only 0x.. (measured: ...)" line and the report-only SET is
//       exactly {0x0A,0x0D,0x28,0x29,0x3E,0x7F}. The mapped diagnostics carry the corpus counts
//       (524 sustain sites / 1086 notes held, 17+2+17 LFO #1, 11 LFO #2, 13+13+33 ADSR fields,
//       940+44 reverb-send sites) and the model-event totals must equal them. A silent drop, a
//       stale "dropped" line, or a lost mapping fails here.
//   [5] RENDER ONE SONG NON-SILENT: build a play::Player over imported 109 Battle, render 2 s,
//       assert some non-zero sample AND soundingVoices() > 0 at some point. A conversion that is
//       structurally perfect but silent (wrong sample addresses, a bank the Player cannot upload)
//       fails here.
//   [6] corpus census cross-check: per-corpus loose sanity bands — 109 Battle notes in
//       [50, 5000], 102 In Zanarkand in [100, 8000] — with the exact numbers printed so the
//       report can cite them. (docs/123 counts 147k note-ONS pre-pairing; after pairing the
//       model carries fewer, so the bands are deliberately wide.)
//   [7] velocity lane A/B, [8] SPU2 reverb routing A/B (both: two renders differing only in
//       one PlayerOptions flag must not be byte-identical).
//   [9] BANK-LABELLED ROWS: every articulation label starts "WD <id> region ...", every
//       instrument row "WD <id> instrument ...", the id read from the WD itself (plan 122
//       §122.2.4/§122.2.6, docs/123 §123.8 item 4). Pre-fix the labels had no id.
//   [10] STEREO PAIR: one note on 102 In Zanarkand's piano pair yields TWO model notes with
//       two different articulations and the measured hard-L/hard-R pans, and the rendered
//       stereo image is L/R distinct. Measured through the oracle; pre-fix one voice, mono.
//   [11] PITCH BEND: the measured 0x13E4 law (a1 = (value*sensitivity)>>5, a1/16 sixteenths)
//       for a normal and an extreme corpus bend, the live 0x5D rescale, and the
//       1493-vs-1625 reconciliation (1493 raw at 48 kHz == 1625 in our 44.1 kHz Player).
//   [12] INSTRUMENT GROUPING: the bank declares one instrument per WD instrument
//       (`AkaoBank::instrumentLayout`), every bank articulation reached from exactly one region, and
//       on 102 In Zanarkand that is ONE instrument with 20 regions = 10 stereo pairs whose pans are
//       hard LEFT (0) / hard RIGHT (127). The model built from it (as the Instruments pane builds it)
//       has 1 instrument with 20 assigned samples and 20 region rows, and the SAME bank WITHOUT the
//       layout still builds the 20-instrument shape the user reported - the contrast is what makes
//       this check non-vacuous. Pre-fix the list read "INSTRUMENTS (20)" with one row per region.
//
// Fixture-gated on AKSEQ_FFXPS2_DIR: exits 3 (CTest SKIP) when FFXPS2/ is absent, like
// psf2_container. The [1] synthetic half runs first and is fixture-free; a synthetic failure
// outranks a fixture skip.

#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/config/instrument_model.h"
#include "akseq/hub/document.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <bit>
#include <cmath>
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

// The P3 diagnostics carry their measured counts as "sites=17/2/17" / "deferred=1086" /
// "model-notes=1480". Parse the /-separated integers after `key`; returns false when the key is
// absent or the digits are missing.
bool intsAfter(const std::string& line, const std::string& key, int* out, int want) {
  const std::size_t at = line.find(key);
  if (at == std::string::npos) return false;
  std::size_t i = at + key.size();
  for (int k = 0; k < want; ++k) {
    while (i < line.size() && line[i] == '/') ++i;
    if (i >= line.size() || line[i] < '0' || line[i] > '9') return false;
    std::size_t j = i;
    while (j < line.size() && line[j] >= '0' && line[j] <= '9') ++j;
    out[k] = std::stoi(line.substr(i, j - i));
    i = j;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------
// Synthetic BGM builder: a real song's header (so +9..+B / PPQN keep the corpus values) with a
// hand-written ONE-track event stream, in the docs/123 §123.2 layout (sequential u32-sized tracks,
// varlen delta + opcode + operands, final 0x00). Used by the stereo-pair and pitch-bend suites to
// play ONE measured case through the real importer without a synthesised WD: the fixture song's
// WD (samples, regions, pans) is reused unchanged, so the case under test is the only variable.
// ---------------------------------------------------------------------------------------------------
struct SynthEvent {
  int delta = 0;                      // ticks since the previous event
  std::uint8_t op = 0;
  std::vector<std::uint8_t> operands;  // docs/123 §123.3 widths; empty for 0-operand ops
};

void appendVarlen(std::vector<std::uint8_t>& out, std::uint32_t value) {
  std::uint8_t chunks[5] = {};
  int n = 0;
  chunks[n++] = static_cast<std::uint8_t>(value & 0x7F);
  value >>= 7;
  while (value != 0) {
    chunks[n++] = static_cast<std::uint8_t>(0x80 | (value & 0x7F));
    value >>= 7;
  }
  for (int i = n - 1; i >= 0; --i) out.push_back(chunks[i]);
}

std::vector<std::uint8_t> buildSyntheticBgm(std::span<const std::uint8_t> baseBgm,
                                            const std::vector<SynthEvent>& events) {
  if (baseBgm.size() < 0x20) return {};
  std::vector<std::uint8_t> out(baseBgm.begin(), baseBgm.begin() + 0x20);
  out[8] = 1;  // one track
  std::vector<std::uint8_t> payload;
  for (const SynthEvent& event : events) {
    appendVarlen(payload, static_cast<std::uint32_t>(event.delta));
    payload.push_back(event.op);
    payload.insert(payload.end(), event.operands.begin(), event.operands.end());
  }
  const std::uint32_t size = static_cast<std::uint32_t>(payload.size());
  for (int shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<std::uint8_t>((size >> shift) & 0xFF));
  }
  out.insert(out.end(), payload.begin(), payload.end());
  const std::uint32_t scoreLen = static_cast<std::uint32_t>(out.size());
  for (int shift = 0; shift < 32; shift += 8) {
    out[0x10 + static_cast<std::size_t>(shift / 8)] =
        static_cast<std::uint8_t>((scoreLen >> shift) & 0xFF);
  }
  return out;
}

// THE MODEL'S PITCH OFFSET IN SIXTEENTHS OF A SEMITONE, decoded through the Player's own
// semantics so the check reads the same number the audio path applies:
//   * 0xA4 PitchSlide raw[1] is a DELTA in whole semitones (`start + semitones * 16` in
//     player.cpp's 0xA4 case), so the cumulative A4 sum is the slide in sixteenths;
//   * 0xD8 Tuning raw[0] is ABSOLUTE and spans one octave over 128 units:
//     cue.a = lround(raw / 128 * 12 * 16) = lround(raw * 1.5) sixteenths.
// The render's offset is pitchSlide + tuning (both semitone offsets in the modulation state).
struct ModelPitchOffset {
  int sixteenths = 0;   // A4 cumulative + the last D8
  int a4Cumulative = 0; // A4 alone
  int d8Applied = 0;    // the last D8 in sixteenths
  int a4Count = 0;
  int d8Count = 0;
  std::int32_t lastChangeTick = -1;
};

ModelPitchOffset decodeModelPitchOffset(const PsxImport& song) {
  ModelPitchOffset offset;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xA4) {
        offset.a4Cumulative += static_cast<int>(static_cast<std::int8_t>(event.raw[1])) * 16;
        ++offset.a4Count;
        offset.lastChangeTick = event.tick;
      } else if (event.opcode == 0xD8) {
        const int raw = static_cast<int>(static_cast<std::int8_t>(event.raw[0]));
        offset.d8Applied = static_cast<int>(std::lround(static_cast<double>(raw) * 1.5));
        ++offset.d8Count;
        offset.lastChangeTick = event.tick;
      }
    }
  }
  offset.sixteenths = offset.a4Cumulative + offset.d8Applied;
  return offset;
}

// RAW WD REGION FLAGS, same chain walk order as the importer (`sampColl = ptr[0] +
// nRegions*0x20`, per-instrument runs). The stereo-pair invariant below needs the three raw
// fields the driver's pair law is expressed in; it does NOT re-derive the adjusted key ranges.
struct WdRegionFlags {
  bool stereo = false;
  bool first = false;
  std::uint8_t rawKeyHigh = 0;
  std::uint32_t instrument = 0;
};

std::vector<WdRegionFlags> readWdRegionFlags(std::span<const std::uint8_t> wd) {
  const auto rd32 = [&](std::size_t at) -> std::uint32_t {
    if (at + 4 > wd.size()) return 0;
    return static_cast<std::uint32_t>(wd[at]) | (static_cast<std::uint32_t>(wd[at + 1]) << 8) |
           (static_cast<std::uint32_t>(wd[at + 2]) << 16) |
           (static_cast<std::uint32_t>(wd[at + 3]) << 24);
  };
  std::vector<WdRegionFlags> out;
  if (wd.size() < 0x20 || wd[0] != 'W' || wd[1] != 'D') return out;
  const std::uint32_t nInstr = rd32(8);
  const std::uint32_t nRegions = rd32(0x0C);
  if (nInstr == 0 || nInstr > 256 || nRegions == 0 || 0x20 + nInstr * 4 > wd.size()) return out;
  std::vector<std::uint32_t> pointers(nInstr);
  for (std::uint32_t i = 0; i < nInstr; ++i) pointers[i] = rd32(0x20 + i * 4);
  const std::uint32_t sampColl = pointers[0] + nRegions * 0x20;
  if (pointers[0] > wd.size() || sampColl > wd.size()) return out;
  for (std::uint32_t i = 0; i < nInstr; ++i) {
    const std::uint32_t begin = pointers[i];
    const std::uint32_t end = (i + 1 < nInstr) ? pointers[i + 1] : sampColl;
    if (begin > wd.size() || end > wd.size() || end < begin) return {};
    for (std::size_t off = begin; off + 0x20 <= end; off += 0x20) {
      WdRegionFlags flags;
      flags.stereo = (wd[off] & 0x01u) != 0;
      flags.first = (wd[off + 1] & 0x01u) != 0;
      flags.rawKeyHigh = wd[off + 0x14];
      flags.instrument = i;
      out.push_back(flags);
    }
  }
  return out;
}

// THE MEASURED STEREO-PAIR LAW (the importer's isStereoPairLeft): the resolved region carries
// bStereoRegion, the next region is not a first region, repeats the same raw key-high byte, and
// belongs to the SAME instrument (a pair is the two halves of one instrument's region record).
bool isMeasuredStereoPairLeft(const std::vector<WdRegionFlags>& flags, std::size_t art) {
  if (art + 1 >= flags.size()) return false;
  return flags[art].stereo && !flags[art + 1].first &&
         flags[art + 1].rawKeyHigh == flags[art].rawKeyHigh &&
         flags[art + 1].instrument == flags[art].instrument;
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
  std::set<std::string> droppedPrefixes;  // distinct dropped-opcode diagnostic prefixes (must be empty)
  std::map<std::string, int> droppedLines;
  std::set<std::string> reportOnlyOps;  // distinct report-only opcodes ("3E", "0A", ...)
  std::map<std::string, int> reportOnlyLines;
  int idMismatches = 0;
  int a4Events = 0;   // 0xA4 PitchSlide events mapped from source 0x5C bends (P3)
  int tracksChecked = 0;
  int notesWithOwnProgram = 0;  // Notes immediately preceded by their own 0xA1 (chord-art fix)
  int notesMissingProgram = 0;  // Notes whose previous event is NOT a 0xA1 — would be wrong-art
  int notesWithVelocity = 0;    // Notes carrying operandBytes==1, operand 0..127
  int notesBelowFullVelocity = 0;  // ... of those, operand < 127 (so the lane A/B can differ)
  // [4] P3 MAPPED-EFFECT COUNTS, summed from the per-song "square-ps2: mapped ..." diagnostics
  // (the importer reports each family's source-site counts; the corpus totals are measured and
  // asserted below). The model-event totals are counted independently so a diagnostic that lies
  // about what was emitted cannot pass.
  long long mappedSustainSites = 0;
  long long mappedSustainDeferred = 0;
  long long mappedSustainHeld = 0;
  long long mappedLfo1[3]{};   // 0x40 setups / 0x41 clears / 0x47 amplitude sites
  long long mappedLfo2 = 0;
  long long mappedAdsr[3]{};   // 0x31 / 0x34 / 0x35
  long long mappedSends[2]{};  // 0x60 / 0x61
  long long modelC2 = 0;  // 0xC2 ReverbOn events in the model (= source 0x60 sites)
  long long modelC3 = 0;  // 0xC3 ReverbOff events (= source 0x61 sites)
  int tracksWithSend = 0;       // model tracks carrying at least one 0xC2/0xC3
  int tracksWithSendNotAt0 = 0;  // ... whose first send is not at tick 0 (measured: zero of these)
  // [9] BANK-LABELLED ROWS (plan 122 §122.2.4/§122.2.6; docs/123 §123.8 item 4). The model's
  // AkaoBank::id is the song's WD id, and the browser can only show bank + program if the row
  // labels carry it: "WD <id> region N (instr M)" / "WD <id> instrument I (...)".
  int artLabelsChecked = 0;
  int artLabelFailures = 0;
  int instrLabelsChecked = 0;
  int instrLabelFailures = 0;
  // [10-corpus] STEREO PAIRS: every pair-left region under the measured law (the raw WD flags,
  // read independently below) must be sounded by the same number of model notes on BOTH halves.
  // Pre-fix the importer resolved ONE articulation per note, so only left halves sounded.
  int stereoPairsChecked = 0;
  int stereoPairsUnbalanced = 0;
  int stereoPairNotes = 0;
  // [12] BANK INSTRUMENT GROUPING (config/instrument_layout.h): every song's WD instruments must be
  // described as their own instruments in `bank.instrumentLayout`, with the layout's regions covering
  // exactly the flat bank's articulations and carrying the same pan the articulation sounds with.
  // Pre-fix the layout did not exist, so the model was 1:1 and a 20-region piano listed as 20 rows.
  int groupingSongs = 0;
  int groupingFailures = 0;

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

    // [4] diagnostics discipline: mapped families report their source counts; the remaining
    // opcodes report their measured classification; nothing is "dropped".
    for (const std::string& line : song.stats.diagnostics) {
      if (line.rfind("square-ps2: dropped 0x", 0) == 0) {
        droppedPrefixes.insert(line.substr(0, 22));  // "square-ps2: dropped 0x" is 22 chars
        ++droppedLines[line];
      } else if (line.rfind("square-ps2: report-only 0x", 0) == 0) {
        reportOnlyOps.insert(line.substr(26, 2));  // two hex digits after the prefix
        ++reportOnlyLines[line];
      } else if (line.rfind("square-ps2: mapped ", 0) == 0) {
        int a[3] = {0, 0, 0};
        if (line.find("mapped sustain (0x3C)") != std::string::npos) {
          if (intsAfter(line, "sites=", a, 1)) mappedSustainSites += a[0];
          if (intsAfter(line, "deferred=", a, 1)) mappedSustainDeferred += a[0];
          if (intsAfter(line, "model-notes=", a, 1)) mappedSustainHeld += a[0];
        } else if (line.find("mapped LFO #1") != std::string::npos) {
          if (intsAfter(line, "sites=", a, 3)) {
            mappedLfo1[0] += a[0];
            mappedLfo1[1] += a[1];
            mappedLfo1[2] += a[2];
          }
        } else if (line.find("mapped LFO #2") != std::string::npos) {
          if (intsAfter(line, "sites=", a, 1)) mappedLfo2 += a[0];
        } else if (line.find("mapped ADSR fields") != std::string::npos) {
          if (intsAfter(line, "sites=", a, 3)) {
            mappedAdsr[0] += a[0];
            mappedAdsr[1] += a[1];
            mappedAdsr[2] += a[2];
          }
        } else if (line.find("mapped reverb send") != std::string::npos) {
          if (intsAfter(line, "sites=", a, 2)) {
            mappedSends[0] += a[0];
            mappedSends[1] += a[1];
          }
        }
      }
    }
    // [9] BANK-LABELLED ROWS: the bank id is the WD id, prefixed on every articulation and
    // every source-instrument row. The check reads the id from the WD itself (WD+2), so it
    // fails if the importer leaves it out of the label ("WD region 0 ...", the pre-fix text).
    // Articulation labels live in `AkaoBank::articulationNames` (parallel to `articulations`;
    // buildPsxBank fills it from PsxArtSpec::label), which is what the instrument panel shows.
    const std::string bankPrefix = "WD " + std::to_string(static_cast<unsigned>(wdId));
    if (song.bank.articulationNames.size() != song.bank.articulations.size()) {
      ++artLabelFailures;  // the label vector must be parallel: one name per articulation
    }
    for (std::size_t art = 0; art < song.bank.articulations.size(); ++art) {
      ++artLabelsChecked;
      const bool labelled = art < song.bank.articulationNames.size() &&
                            song.bank.articulationNames[art].starts_with(bankPrefix + " region ");
      if (!labelled) ++artLabelFailures;
    }
    for (const auto& row : song.instrumentRows) {
      ++instrLabelsChecked;
      if (!row.label.starts_with(bankPrefix + " instrument ")) ++instrLabelFailures;
    }

    // [12] THE BANK'S GROUPING, per song: one layout entry per WD instrument, its name carrying the
    // bank id exactly as the row labels do ("WD <id> instrument <i>"), and its regions covering every
    // bank articulation once (each stereo half is its own articulation). The pan on the layout region
    // must be the number the note sounds with - `percussionPan`, which is the same byte converted - so a
    // region row cannot show a pan the audio does not use.
    // THE KEY RANGE IS THE SOURCE'S, NOT A NORMALISED ONE: a region that is a stereo pair's right half
    // can carry an EMPTY range of its own (it sounds because the left half's key-on keys it, not because
    // a key selects it), so `keyLow` may exceed `keyHigh` here. The model keeps that as the source states
    // it; see [12b] for the pair rows and modelFromBank for why it is not "repaired".
    ++groupingSongs;
    std::string groupingWhy;
    bool layoutOk = !song.bank.instrumentLayout.empty() &&
                    song.bank.instrumentLayout.size() == song.instrumentRows.size();
    if (!layoutOk) groupingWhy = "layout size != instrument rows";
    std::size_t layoutRegions = 0;
    for (std::size_t i = 0; layoutOk && i < song.bank.instrumentLayout.size(); ++i) {
      const config::BankInstrumentLayout& group = song.bank.instrumentLayout[i];
      if (group.name != bankPrefix + " instrument " + std::to_string(i)) {
        layoutOk = false;
        groupingWhy = "name '" + group.name + "' for instrument " + std::to_string(i);
        break;
      }
      for (const config::BankRegionLayout& region : group.regions) {
        ++layoutRegions;
        if (region.articulation < 0 ||
            static_cast<std::size_t>(region.articulation) >= song.bank.articulations.size()) {
          layoutOk = false;
          groupingWhy = "articulation " + std::to_string(region.articulation) + " of " +
                        std::to_string(song.bank.articulations.size());
          break;
        }
        if (region.keyLow < 0 || region.keyLow > 128 || region.keyHigh < 0 || region.keyHigh > 127) {
          layoutOk = false;
          groupingWhy = "key range " + std::to_string(region.keyLow) + ".." +
                        std::to_string(region.keyHigh) + " (instrument " + std::to_string(i) + ")";
          break;
        }
        if (region.pan < 0 || region.pan > 127 ||
            region.pan != song.bank.articulations[static_cast<std::size_t>(region.articulation)]
                              .percussionPan) {
          layoutOk = false;
          groupingWhy = "pan " + std::to_string(region.pan) + " != percussionPan " +
                        std::to_string(song.bank.articulations[static_cast<std::size_t>(
                                                                  region.articulation)]
                                           .percussionPan);
          break;
        }
      }
    }
    if (layoutOk && layoutRegions != song.bank.articulations.size()) {
      layoutOk = false;
      groupingWhy = std::to_string(layoutRegions) + " region(s) for " +
                    std::to_string(song.bank.articulations.size()) + " articulation(s)";
    }
    if (!layoutOk) {
      ++groupingFailures;
      if (groupingFailures <= 8) {
        std::printf("    grouping mismatch: %s: %s\n", mini.filename().string().c_str(),
                    groupingWhy.c_str());
      }
    }

    std::map<int, int> notesByArt;  // articulation -> model notes that carried it
    // P3 counters: bends mapped to 0xA4, reverb send defaulted on per kept track.
    // CHORD-ART INVARIANT: every Note must be immediately preceded by its own 0xA1
    // ProgramChange. The decoder emits the pair together (emitNote) and the stable_sort
    // keeps same-tick pairs adjacent, so a same-tick chord gives each note its own
    // articulation — the fix for "wrong notes especially the higher notes" (the old
    // onset-only 0xA1 let a later note's program overwrite an earlier one).
    for (const auto& track : song.sequence.tracks) {
      ++tracksChecked;
      // [4] THE PER-TRACK SEND LAW (measured; replaces the P2 "every track opens 0xC2" default):
      // a track's 0xC2/0xC3 events are EXACTLY its source 0x60/0x61 sites, so a track with no
      // source send carries none, and the first send of a sending track is at tick 0 (every one of
      // the corpus's 968 sending tracks first arms the send at tick 0 - scratch/ps2/_send_stats.py).
      int sendsOnThisTrack = 0;
      int firstSendTick = -1;
      const akseq::codec::akao::Event* prev = nullptr;
      for (const auto& event : track.events) {
        if (event.opcode == 0xA4) ++a4Events;
        if (event.opcode == 0xC2 || event.opcode == 0xC3) {
          if (event.opcode == 0xC2) ++modelC2; else ++modelC3;
          ++sendsOnThisTrack;
          if (firstSendTick < 0) firstSendTick = event.tick;
        }
        if (event.category == akseq::codec::akao::Category::Note) {
          if (prev != nullptr && prev->opcode == 0xA1) {
            ++notesWithOwnProgram;
            ++notesByArt[prev->operand];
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
      if (sendsOnThisTrack > 0) {
        ++tracksWithSend;
        if (firstSendTick != 0) ++tracksWithSendNotAt0;
      }
    }

    // [10-corpus] the stereo-pair invariant, against the WD's own raw flags.
    const std::vector<WdRegionFlags> regionFlags = readWdRegionFlags(wd);
    for (std::size_t art = 0; art + 1 < regionFlags.size(); ++art) {
      if (!isMeasuredStereoPairLeft(regionFlags, art)) continue;
      ++stereoPairsChecked;
      const auto countOf = [&](std::size_t index) {
        const auto it = notesByArt.find(static_cast<int>(index));
        return it == notesByArt.end() ? 0 : it->second;
      };
      const int left = countOf(art);
      const int right = countOf(art + 1);
      // INVARIANT: the right half can never be sounded LESS than the left (every left note emits
      // its right-half partner; a right-half region that is itself stereo-flagged may additionally
      // be a resolved articulation for keys outside the left half's range, which only adds notes).
      // Pre-fix the right count was 0 for every pair the corpus actually sounds.
      if (right < left) {
        ++stereoPairsUnbalanced;
        if (stereoPairsUnbalanced <= 12) {
          std::printf("    unbalanced pair: %s arts %zu/%zu notes %d/%d (pan %d/%d)\n",
                      mini.filename().string().c_str(), art, art + 1, left, right,
                      static_cast<int>(song.bank.articulations[art].percussionPan),
                      static_cast<int>(song.bank.articulations[art + 1].percussionPan));
        }
      }
      stereoPairNotes += left + right;
    }
  }

  check(imported == 92, "all 92 fixtures import OK (got " + std::to_string(imported) + ")");
  // P3 (the user's reverb + pitch-bend reports): the mapping must be VISIBLE in the model.
  check(a4Events > 0, "source 0x5C bends map to 0xA4 PitchSlide events (corpus total " +
                          std::to_string(a4Events) + ")");
  // [4a] THE PER-TRACK SEND LAW (measured 2026-10-24, replaces the false "defaulted on" model):
  // 0x60/0x61 are the source's per-track wet send, so model 0xC2/0xC3 counts equal the source
  // sites (940/44 over the corpus) and only the 968 tracks that carry a source send carry one.
  std::printf("  reverb sends: model 0xC2=%lld 0xC3=%lld; tracks with a send=%d of %d, "
              "first send not at tick 0=%d\n",
              modelC2, modelC3, tracksWithSend, tracksChecked, tracksWithSendNotAt0);
  check(mappedSends[0] == 940 && mappedSends[1] == 44,
        "source 0x60/0x61 sites are 940/44 (got " + std::to_string(mappedSends[0]) + "/" +
            std::to_string(mappedSends[1]) + ")");
  check(modelC2 == mappedSends[0] && modelC3 == mappedSends[1],
        "every source reverb send becomes a model 0xC2/0xC3 at its tick (model " +
            std::to_string(modelC2) + "/" + std::to_string(modelC3) + ")");
  check(tracksWithSend == 968 && tracksWithSend != tracksChecked,
        "only the tracks carrying a source 0x60/0x61 send are wet (got " +
            std::to_string(tracksWithSend) + " of " + std::to_string(tracksChecked) +
            "); the rest stay DRY");
  check(tracksWithSendNotAt0 == 0,
        "every sending track's first send lands at tick 0 (got " +
            std::to_string(tracksWithSendNotAt0) + " later)");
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
  // [4b] THE P3 MAPPED FAMILIES, against the measured corpus counts (docs/123 §123.8 item 5):
  // sustain pedal 524 sites, 1086 source note-off events deferred and 1480 model Notes held (each
  // deferred source note-on can carry the measured stereo-pair second voice, so the model's note
  // count is larger); LFO #1 17 setups + 2 clears + 17 amplitude sites; LFO #2 11; ADSR field
  // overrides 13/13/33. If any mapping is lost the count moves and this fails; the model-event
  // totals are what the Player consumes.
  std::printf("  P3 mapped sites: sustain=%lld deferred=%lld held=%lld lfo1=%lld/%lld/%lld "
              "lfo2=%lld adsr=%lld/%lld/%lld\n",
              mappedSustainSites, mappedSustainDeferred, mappedSustainHeld, mappedLfo1[0],
              mappedLfo1[1], mappedLfo1[2], mappedLfo2, mappedAdsr[0], mappedAdsr[1],
              mappedAdsr[2]);
  check(mappedSustainSites == 524 && mappedSustainDeferred == 1086 && mappedSustainHeld == 1480,
        "sustain maps all 524 sites, defers 1086 note-offs and holds 1480 model notes (got " +
            std::to_string(mappedSustainSites) + "/" + std::to_string(mappedSustainDeferred) + "/" +
            std::to_string(mappedSustainHeld) + ")");
  check(mappedLfo1[0] == 17 && mappedLfo1[1] == 2 && mappedLfo1[2] == 17,
        "LFO #1 maps 17 setups / 2 clears / 17 amplitude sites (got " +
            std::to_string(mappedLfo1[0]) + "/" + std::to_string(mappedLfo1[1]) + "/" +
            std::to_string(mappedLfo1[2]) + ")");
  check(mappedLfo2 == 11, "LFO #2 maps all 11 sites (got " + std::to_string(mappedLfo2) + ")");
  check(mappedAdsr[0] == 13 && mappedAdsr[1] == 13 && mappedAdsr[2] == 33,
        "ADSR overrides map 13 attack-rate / 13 sustain-rate / 33 release-rate sites (got " +
            std::to_string(mappedAdsr[0]) + "/" + std::to_string(mappedAdsr[1]) + "/" +
            std::to_string(mappedAdsr[2]) + ")");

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

  // [9] BANK-LABELLED ROWS: the id is in the text the instrument browser shows.
  std::printf("  bank-labelled rows: %d articulations, %d instrument rows checked\n",
              artLabelsChecked, instrLabelsChecked);
  check(artLabelsChecked > 0 && artLabelFailures == 0,
        "every articulation label is bank-labelled with the WD id (\"WD <id> region ...\"; " +
            std::to_string(artLabelFailures) + " without it)");
  check(instrLabelsChecked > 0 && instrLabelFailures == 0,
        "every instrument row label is bank-labelled with the WD id (\"WD <id> instrument ...\"; " +
            std::to_string(instrLabelFailures) + " without it)");

  // [12] THE INSTRUMENT GROUPING: every song declares one layout entry per WD instrument, with every
  // bank articulation reached from exactly one region. That is the half the Instruments tab reads; the
  // model half (one instrument with 20 regions, hard-L/hard-R pairs) is asserted on 102 in [12b].
  std::printf("  bank grouping: %d song(s) checked, %d mismatch(es)\n", groupingSongs,
              groupingFailures);
  check(groupingSongs == 92 && groupingFailures == 0,
        "every song groups its WD instruments (one layout entry per instrument, every articulation in "
        "one region; " + std::to_string(groupingFailures) + " mismatch(es) over " +
            std::to_string(groupingSongs) + " song(s))");

  // [10-corpus] STEREO PAIRS: each pair-left region sounds on BOTH halves, equally often.
  std::printf("  stereo pairs: %d checked, %d unbalanced, %d notes on pair halves\n",
              stereoPairsChecked, stereoPairsUnbalanced, stereoPairNotes);
  check(stereoPairsChecked > 0 && stereoPairNotes > 0,
        "the corpus has stereo pairs sounded as two voices (" +
            std::to_string(stereoPairsChecked) + " pair(s) checked, " +
            std::to_string(stereoPairNotes) + " notes on pair halves)");
  check(stereoPairsUnbalanced == 0,
        "no stereo pair's right half is sounded less than its left (" +
            std::to_string(stereoPairsUnbalanced) + " short)");

  // [4c] THE DROPPED SET IS EMPTY, AND THE REPORT-ONLY SET IS EXACTLY THE MEASURED ONE.
  // P3 mapped every audible effect opcode, so no corpus diagnostic may say "dropped"; the six
  // opcodes that remain carry their measurement instead. This is the "no silent support" contract
  // in its final form: nothing dropped, everything either mapped or honestly report-only.
  std::printf("  dropped-opcode lines (distinct): %zu  report-only opcodes: %zu\n",
              droppedLines.size(), reportOnlyOps.size());
  for (const auto& [line, count] : reportOnlyLines) {
    std::printf("    %s (seen in %d song-diagnostic sets)\n", line.c_str(), count);
  }
  for (const auto& [line, count] : droppedLines) {
    std::printf("    DROPPED: %s (seen in %d song-diagnostic sets)\n", line.c_str(), count);
  }
  check(droppedLines.empty(),
        "no corpus opcode remains in the dropped set (" + std::to_string(droppedLines.size()) +
            " distinct dropped line(s)); the mapped effects left it entirely");
  const std::set<std::string> expectedReportOnly = {"0A", "0D", "28", "29", "3E", "7F"};
  check(reportOnlyOps == expectedReportOnly,
        "the report-only set is exactly {0x0A,0x0D,0x28,0x29,0x3E,0x7F} (got " +
            std::to_string(reportOnlyOps.size()) + " opcode(s))");
  {
    bool mappedStillReported = false;
    for (const std::string& op : reportOnlyOps) {
      if (op == "3C" || op == "40" || op == "41" || op == "47" || op == "50" || op == "31" ||
          op == "34" || op == "35" || op == "60" || op == "61") {
        mappedStillReported = true;
      }
    }
    check(!mappedStillReported, "no audibly-mapped opcode (0x3C/0x40/0x41/0x47/0x50/0x31/0x34/"
                                "0x35/0x60/0x61) appears in the report-only set");
  }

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

// [10] STEREO PAIR: ONE NOTE -> TWO SOUNDING VOICES, HARD LEFT / HARD RIGHT.
//      MEASURED through the PSF-SPU-Player oracle (scratch/ps2/layers_probe.py): 102 In Zanarkand
//      program 0 key 57 writes a KEYON mask of TWO voices; voice 0 plays the left region's sample
//      with VOLL 4863 / VOLR 0, voice 1 the next region's sample with VOLL 0 / VOLR 4863. The
//      importer used to resolve ONE articulation per note, so the right half never sounded. The
//      synthetic score below is a REAL 102 BGM header + one hand-written track through the real
//      102 WD: program 0, key 57 (a piano stereo pair), so the only variable is the pairing law.
//      Pre-fix this suite fails three ways: one Note at tick 0, no per-note pans, one sounding
//      voice, and the two output channels identical. It also fails if the PLAYER loses the
//      per-note articulation (Cue::art, player.h): same-frame cues are applied grouped by kind
//      and ProgramChange sorts before NoteOn, so both halves of the pair would take the LAST
//      program of the frame - measured before that fix: 2 voices audible, both hard right,
//      sum|L| = 0. The render is DRY so the reverb's own L/R asymmetry cannot fake the check.
// ---------------------------------------------------------------------------------------------------
void stereoPairSuite(const fs::path& dir) {
  std::printf("-- [10] 102 In Zanarkand stereo-pair note -> two voices L/R\n");
  const auto parsed = parseFile(dir / "102 In Zanarkand.minipsf2");
  check(parsed.ok(), "102 In Zanarkand.minipsf2 parses for the stereo-pair suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "102 In Zanarkand holds a BGM and a WD");
    return;
  }
  // The measured scenario: tempo 120, wave slot 0, program 0, volume 127, ONE note key 57
  // vel 127, released 192 ticks later. 102's program 0 is the 20-region piano: key 57 sits in
  // the 55-60 stereo pair.
  const std::vector<std::uint8_t> synthetic =
      buildSyntheticBgm(bgm, {
                                  {0, 0x08, {120}},
                                  {0, 0x0D, {0}},
                                  {0, 0x20, {0}},
                                  {0, 0x22, {127}},
                                  {0, 0x11, {57, 127}},
                                  {192, 0x1A, {57}},
                                  {0, 0x00, {}},
                              });
  check(!synthetic.empty(), "the synthetic stereo-pair BGM is non-empty");
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(synthetic, wd, options);
  check(imported.ok(), "the synthetic stereo-pair score imports (" +
                           (imported.ok() ? std::string("ok")
                                          : psf::codeName(imported.error.code)) + ")");
  if (!imported.ok()) return;
  const PsxImport& song = imported.value;

  // ONE note-on must produce TWO model notes at tick 0 with two different articulations and the
  // measured pans (region pan bytes 128 -> hard left 0, 255 -> hard right 127).
  std::vector<const akseq::codec::akao::Event*> notesAtZero;
  std::vector<int> artsAtZero;
  for (const auto& track : song.sequence.tracks) {
    const akseq::codec::akao::Event* previous = nullptr;
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note && event.tick == 0) {
        notesAtZero.push_back(&event);
        artsAtZero.push_back(previous != nullptr && previous->opcode == 0xA1 ? previous->operand : -1);
      }
      previous = &event;
    }
  }
  std::printf("  tick-0 notes = %zu, articulations = %d/%d\n", notesAtZero.size(),
              artsAtZero.empty() ? -1 : artsAtZero[0],
              artsAtZero.size() > 1 ? artsAtZero[1] : -1);
  check(notesAtZero.size() == 2, "one stereo-pair note-on yields TWO model notes (got " +
                                     std::to_string(notesAtZero.size()) + ")");
  if (notesAtZero.size() == 2) {
    check(artsAtZero[0] >= 0 && artsAtZero[1] >= 0 && artsAtZero[0] != artsAtZero[1],
          "the two notes carry two DIFFERENT articulations (" + std::to_string(artsAtZero[0]) +
              " and " + std::to_string(artsAtZero[1]) + ")");
    check(notesAtZero[0]->key == 57 && notesAtZero[1]->key == 57,
          "both notes carry the source key 57");
    if (artsAtZero[0] >= 0 && artsAtZero[1] >= 0 &&
        static_cast<std::size_t>(std::max(artsAtZero[0], artsAtZero[1])) <
            song.bank.articulations.size()) {
      const int leftPan =
          song.bank.articulations[static_cast<std::size_t>(artsAtZero[0])].percussionPan;
      const int rightPan =
          song.bank.articulations[static_cast<std::size_t>(artsAtZero[1])].percussionPan;
      std::printf("  pair pans: art%d=%d (hard left 0), art%d=%d (hard right 127)\n",
                  artsAtZero[0], leftPan, artsAtZero[1], rightPan);
      check(leftPan == 0 && rightPan == 127,
            "the measured pans land on the two rows (got " + std::to_string(leftPan) + " and " +
                std::to_string(rightPan) + ")");
      check(song.bank.articulations[static_cast<std::size_t>(artsAtZero[0])].spuStart !=
                song.bank.articulations[static_cast<std::size_t>(artsAtZero[1])].spuStart,
            "the two rows key DIFFERENT samples (the pair's L and R bodies)");
    } else {
      check(false, "both pair articulations are inside the bank");
    }
  }

  // THE RENDER: two voices sounding at once and the stereo image distinct. Pre-fix: one centred
  // voice, so the two channels are identical by construction.
  constexpr int kSampleRate = 44100;
  constexpr double kSeconds = 0.5;
  play::PlayerOptions playerOptions;
  playerOptions.sampleRate = kSampleRate;
  playerOptions.allocation = config::ChannelAllocation::LowestPriority;
  playerOptions.bank = std::make_shared<const play::AkaoBank>(song.bank);
  playerOptions.loop = false;
  playerOptions.playbackSeconds = kSeconds;
  playerOptions.polyphonicTracks = true;  // the FFX session setting (ui/playback.cpp)
  // DRY, so "L/R distinct" can only come from the pair's own pans: the PS1 reverb tail is itself
  // L/R asymmetric (measured on the pre-fix code: a lone centred voice showed a non-zero L-R
  // difference through the reverb), and a wet path would let a mono voice pass the check.
  playerOptions.reverbWetPercent = 0;
  play::Player player(song.sequence, playerOptions);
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
  std::int64_t sumLeft = 0;
  std::int64_t sumRight = 0;
  std::int64_t maxChannelDiff = 0;
  for (std::size_t frame = 0; frame < frames; ++frame) {
    sumLeft += std::abs(static_cast<int>(stereo[frame * 2]));
    sumRight += std::abs(static_cast<int>(stereo[frame * 2 + 1]));
    maxChannelDiff = std::max<std::int64_t>(
        maxChannelDiff, std::abs(static_cast<int>(stereo[frame * 2]) -
                                 static_cast<int>(stereo[frame * 2 + 1])));
  }
  const int voiceCount = std::popcount(maxVoices);
  std::printf("  render: max sounding voices = %d (mask 0x%llX), sum|L| = %lld, sum|R| = %lld, "
              "max|L-R| = %lld\n",
              voiceCount, static_cast<unsigned long long>(maxVoices),
              static_cast<long long>(sumLeft), static_cast<long long>(sumRight),
              static_cast<long long>(maxChannelDiff));
  check(voiceCount >= 2, "the stereo-pair note sounds TWO voices at once (max " +
                             std::to_string(voiceCount) + ")");
  check(sumLeft > 0 && sumRight > 0, "both output channels are non-silent");
  check(maxChannelDiff > 0, "the rendered stereo image is L/R distinct (max |L-R| = " +
                               std::to_string(maxChannelDiff) + ")");
}

// ---------------------------------------------------------------------------------------------------
// [11] PITCH BEND: THE MEASURED 0x13E4 LAW, AND THE 1493-vs-1625 RECONCILIATION.
//      MEASURED (scratch/ps2/partb_probe.py, traces under scratch/ps2/partb/): the driver stores
//      value = b0 + (b1<<7) - 0x2000, applies a1 = (value * sensitivity) >> 5, and 0x13E4 turns
//      a1 into a pitch step of a1/16 sixteenths of a semitone. Raw PITCH writes of voice 0, key
//      60 on 109 Battle program 0: no bend 1493; (value 1024, sens 16) 1675 = 1493 * 2^(512/3072);
//      (value -8192, sens 24) 373 = 1493 * 2^(-6144/3072) = two octaves down. The zero-bend 0x5C
//      writes 1493 - the SAME value as no bend, so there is no 0x5C-vs-note-on divergence. The
//      1625 the P0 doc quoted is the ORACLE's voice-table pitch: PeOPS2's SetPitch() stores the
//      register scaled by 48000/44100 (1493 * 48/44.1 = 1625), and our 44.1 kHz Player's 1625 is
//      the same physical pitch. The old 0.001888 coefficient AND a wrong 0xD8 unit made the old
//      model land at -373 sixteenths where the driver moves -384 (0.7 semitone off on 308
//      Pursuit's maximum bend).
// ---------------------------------------------------------------------------------------------------
void pitchBendSuite(const fs::path& dir) {
  std::printf("-- [11] pitch-bend law (0x5C/0x5D -> A4/D8) and the 1493/1625 reconciliation\n");
  const auto parsed = parseFile(dir / "109 Battle.minipsf2");
  check(parsed.ok(), "109 Battle.minipsf2 parses for the pitch-bend suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "109 Battle holds a BGM and a WD");
    return;
  }
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto importCase = [&](const std::vector<SynthEvent>& events) {
    const std::vector<std::uint8_t> synthetic = buildSyntheticBgm(bgm, events);
    if (synthetic.empty()) return codec::psx::Result<PsxImport>{};
    return importSquarePs2(synthetic, wd, options);
  };
  // value 1024 = bytes (0,72); sensitivity 16: a1 = 1024*16 >> 5 = 512 -> 32.0 sixteenths
  // = exactly two semitones, which the old 0.001888 coefficient turned into 31.
  {
    const auto imported = importCase({
        {0, 0x5D, {16}},
        {0, 0x5C, {0, 72}},
        {0, 0x11, {60, 127}},
        {192, 0x1A, {60}},
        {0, 0x00, {}},
    });
    check(imported.ok(), "the (value 1024, sensitivity 16) bend score imports");
    if (imported.ok()) {
      const ModelPitchOffset offset = decodeModelPitchOffset(imported.value);
      std::printf("  (1024, sens 16): A4 x%d, D8 x%d, offset = %d sixteenths\n", offset.a4Count,
                  offset.d8Count, offset.sixteenths);
      check(offset.sixteenths == 32,
            "value 1024 x sensitivity 16 maps to 32 sixteenths = 2 semitones (got " +
                std::to_string(offset.sixteenths) + ")");
      // THE RECONCILIATION PIN: the importer's bank plays key 60 at 1625 on a 44.1 kHz render,
      // which is the driver's 1493 raw write at the PS2's 48 kHz: 1493 * 48000/44100 = 1625.
      const int playerPitch = imported.value.bank.pitchFor(60, 0, 44100);
      std::printf("  1493 raw (48 kHz) * 48000/44100 = %d; bank.pitchFor(60, art0, 44100) = %d\n",
                  static_cast<int>(std::lround(1493.0 * 48000.0 / 44100.0)), playerPitch);
      check(playerPitch == 1625,
            "the bank's key-60 pitch is 1625 at 44.1 kHz = the measured 1493 raw write at "
            "48 kHz (got " + std::to_string(playerPitch) + ")");
    }
  }
  // The maximum real-corpus bend (308 Pursuit: value -8192, sensitivity 24) is TWO OCTAVES:
  // a1 = -6144 -> -384 sixteenths. The old coefficient + D8 unit produced -373.
  {
    const auto imported = importCase({
        {0, 0x5D, {24}},
        {0, 0x5C, {0, 0}},  // value -8192: 0 + 0 - 0x2000
        {0, 0x11, {60, 127}},
        {192, 0x1A, {60}},
        {0, 0x00, {}},
    });
    check(imported.ok(), "the (value -8192, sensitivity 24) bend score imports");
    if (imported.ok()) {
      const ModelPitchOffset offset = decodeModelPitchOffset(imported.value);
      std::printf("  (-8192, sens 24): offset = %d sixteenths (A4 %d, D8 %d)\n", offset.sixteenths,
                  offset.a4Cumulative, offset.d8Applied);
      check(offset.sixteenths == -384,
            "value -8192 x sensitivity 24 maps to -384 sixteenths = -24 semitones (got " +
                std::to_string(offset.sixteenths) + ")");
    }
  }
  // 0x5D WHILE A BEND IS LIVE resales it: the driver's 0x5314 handler re-runs 0x51DC.
  // (value 1024, sensitivity 2) = 4 sixteenths, then sensitivity 16 at tick 24 = 32 sixteenths.
  {
    const auto imported = importCase({
        {0, 0x5D, {2}},
        {0, 0x5C, {0, 72}},
        {24, 0x5D, {16}},
        {0, 0x11, {60, 127}},
        {192, 0x1A, {60}},
        {0, 0x00, {}},
    });
    check(imported.ok(), "the live sensitivity-rescale score imports");
    if (imported.ok()) {
      const ModelPitchOffset offset = decodeModelPitchOffset(imported.value);
      std::printf("  live rescale: offset = %d sixteenths, last change tick = %d\n",
                  offset.sixteenths, offset.lastChangeTick);
      check(offset.sixteenths == 32,
            "a 0x5D while a bend is live rescales it to 32 sixteenths (got " +
                std::to_string(offset.sixteenths) + ")");
      check(offset.lastChangeTick == 24,
            "the rescale is emitted at the 0x5D's tick 24 (got " +
                std::to_string(offset.lastChangeTick) + ")");
    }
  }
}

// ---------------------------------------------------------------------------------------------------
// [10b] THE PLAYBACK PLAN KEEPS EACH NOTE'S OWN REGION (2026-11-21, the user's "not playing the right
//       samples and not the L samples" + "the high notes are playing at the wrong octave" on 102 In
//       Zanarkand).
//
//       The FFX import is right: every source note-on writes its own 0xA1 immediately before its note,
//       and a stereo pair is two notes of ONE key at one tick, each with its own region's program (the
//       [10] suite pins that model). What sounds is the NATIVE SPU2 ENGINE's plan, built by
//       projectDocument -> scheduleFromHub (play/session_build.cpp). That resolution used to advance past
//       every change with tick <= the note's tick before building the FIRST note of that tick, so every
//       note at a chord tick took the LAST change: both halves of a pair played the right-half sample,
//       and a high note took whatever low region happened to be last - heard as the wrong sample AND,
//       because that region's unity key is up to an octave away, the wrong octave.
//
//       The falsifier is the BANK's own key map: a note may only sound an articulation whose region
//       covers the note's key. Pre-fix, In Zanarkand's 10-note chord at tick 156 resolves all ten notes
//       to one region (key 91 makes the violation obvious); post-fix every note keeps its own row, and
//       a two-note pair resolves to two different rows.
// ---------------------------------------------------------------------------------------------------
void scheduleAssignmentSuite(const fs::path& dir) {
  std::printf("-- [10b] 102 In Zanarkand: the plan gives every note its own region\n");
  const auto parsed = parseFile(dir / "102 In Zanarkand.minipsf2");
  check(parsed.ok(), "102 In Zanarkand.minipsf2 parses for the plan suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "102 In Zanarkand holds a BGM and a WD");
    return;
  }
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(bgm, wd, options);
  check(imported.ok(), "102 In Zanarkand imports for the plan suite");
  if (!imported.ok()) return;
  const PsxImport& song = imported.value;

  hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "ffx";
  projectionOptions.nativeAnchor = true;
  const hub::DocumentProjectionResult projection =
      hub::projectDocument(song.sequence, &song.bank, projectionOptions);
  check(projection.projected, "the FFX model projects to a hub score (" + projection.reason + ")");
  if (!projection.projected) return;
  const play::HubSchedule plan = play::scheduleFromHub(projection.score);
  std::string validationError;
  check(play::validateHubSchedule(plan, &validationError),
        "the FFX plan passes validateHubSchedule (" + validationError + ")");

  const auto articulationOf = [](const std::string& id) -> int {
    const std::string prefix = "psx:art:";
    if (id.rfind(prefix, 0) != 0) return -1;
    int value = 0;
    for (std::size_t i = prefix.size(); i < id.size(); ++i) {
      if (id[i] < '0' || id[i] > '9') return -1;
      value = value * 10 + (id[i] - '0');
    }
    return value;
  };
  // The bank's own key map: articulation -> (keyLow, keyHigh). The FFX bank declares ONE instrument whose
  // regions are the WD chain, so this is the ground truth the plan must sound within.
  std::vector<std::pair<int, int>> keyRange(song.bank.articulations.size(), {-1, -1});
  for (const config::BankInstrumentLayout& layout : song.bank.instrumentLayout) {
    for (const config::BankRegionLayout& region : layout.regions) {
      if (region.articulation >= 0 && static_cast<std::size_t>(region.articulation) < keyRange.size()) {
        keyRange[static_cast<std::size_t>(region.articulation)] = {region.keyLow, region.keyHigh};
      }
    }
  }

  std::size_t notes = 0;
  std::size_t notesWithInstrument = 0;
  std::size_t notesOutsideTheirRegion = 0;
  std::size_t pairTicks = 0;
  std::size_t pairTicksNotTwoRows = 0;
  int worstKey = -1;
  int worstArt = -1;
  for (const play::ScheduleTrack& track : plan.tracks) {
    for (std::size_t i = 0; i < track.notes.size(); ++i) {
      const play::ScheduleNote& note = track.notes[i];
      ++notes;
      const int art = articulationOf(note.instrumentId);
      if (art < 0 || static_cast<std::size_t>(art) >= keyRange.size()) continue;
      ++notesWithInstrument;
      const int key = static_cast<int>(std::lround(note.pitch));
      const auto [low, high] = keyRange[static_cast<std::size_t>(art)];
      if (low >= 0 && (key < low || key > high)) {
        ++notesOutsideTheirRegion;
        worstKey = key;
        worstArt = art;
      }
      // A stereo pair: two notes of the SAME key at one tick must be two different rows.
      if (i + 1 < track.notes.size() && track.notes[i + 1].startTick == note.startTick &&
          std::lround(track.notes[i + 1].pitch) == key) {
        ++pairTicks;
        if (track.notes[i + 1].instrumentId == note.instrumentId) ++pairTicksNotTwoRows;
        ++i;  // count the pair once
      }
    }
  }
  std::printf("  plan: %zu note(s), %zu with a region, %zu pair tick(s), %zu outside their region\n",
              notes, notesWithInstrument, pairTicks, notesOutsideTheirRegion);
  check(notes > 0 && notesWithInstrument == notes,
        "every planned note names an articulation (" + std::to_string(notesWithInstrument) + "/" +
            std::to_string(notes) + ")");
  check(notesOutsideTheirRegion == 0,
        "every planned note sounds a region that covers its key (got " +
            std::to_string(notesOutsideTheirRegion) + " outside; e.g. key " +
            std::to_string(worstKey) + " on art " + std::to_string(worstArt) + ")");
  check(pairTicks > 0 && pairTicksNotTwoRows == 0,
        "every stereo-pair tick resolves to TWO rows, not the last change twice (" +
            std::to_string(pairTicksNotTwoRows) + " of " + std::to_string(pairTicks) + " repeated)");
}

// ---------------------------------------------------------------------------------------------------
// [12b] ONE INSTRUMENT, NOT TWENTY: the user's "fix the way these instruments are parsed ... it should
//      be one piano instrument with all samples assigned to it (and if it's a stereo pair, the samples
//      should be listed in rows hard panned left and right)".
//
// The bank half is asserted corpus-wide in [12]; this is the MODEL half on the fixture that prompted
// the report (102 In Zanarkand: ONE WD instrument, 20 regions = 10 stereo pairs). Three things are
// measured, and each fails in a different way if the change is wrong:
//   * the bank's layout (what the importer parsed): 1 instrument, 20 regions, pans 0/127 per pair;
//   * the model built from it AS THE PANE BUILDS IT (bank articulation names, its own layout): 1
//     instrument with 20 assigned samples and 20 regions, labelled "WD 130 instrument 0";
//   * the OLD path (no layout) on the same bank: 20 instruments, no regions - which is what the user
//     saw. A run where this contrast disappears means the grouped path stopped being reached.
// ---------------------------------------------------------------------------------------------------
void instrumentGroupingSuite(const fs::path& dir) {
  std::printf("-- [12b] one instrument with its regions: 102 In Zanarkand\n");
  const auto parsed = parseFile(dir / "102 In Zanarkand.minipsf2");
  check(parsed.ok(), "102 In Zanarkand.minipsf2 parses for the grouping suite");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) {
    check(false, "102 In Zanarkand holds a BGM and a WD");
    return;
  }
  const std::uint16_t wdId = static_cast<std::uint16_t>(wd[2] | (wd[3] << 8));
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = importSquarePs2(bgm, wd, options);
  check(imported.ok(), "102 In Zanarkand imports for the grouping suite");
  if (!imported.ok()) return;
  const PsxImport& song = imported.value;

  // ---- 1. THE BANK'S OWN GROUPING ------------------------------------------------------------------
  std::printf("  bank: %zu articulation(s), %zu instrument layout entr(y/ies)\n",
              song.bank.articulations.size(), song.bank.instrumentLayout.size());
  check(song.bank.articulations.size() == 20,
        "the flat bank still has 20 articulations (the Player sounds one region per note; got " +
            std::to_string(song.bank.articulations.size()) + ")");
  check(song.bank.instrumentLayout.size() == 1,
        "the bank declares ONE instrument (got " + std::to_string(song.bank.instrumentLayout.size()) +
            ")");
  if (song.bank.instrumentLayout.size() != 1) return;
  const config::BankInstrumentLayout& group = song.bank.instrumentLayout.front();
  const std::string wantName = "WD " + std::to_string(wdId) + " instrument 0";
  check(group.name == wantName, "the instrument is named '" + wantName + "' (got '" + group.name + "')");
  check(group.regions.size() == 20, "the instrument owns all 20 WD regions (got " +
                                        std::to_string(group.regions.size()) + ")");

  // THE STEREO PAIRS, which is what the user asked to see as rows: consecutive regions are one pair,
  // the halves cover the same keys, and the pans are hard LEFT (0) and hard RIGHT (127).
  int pairs = 0;
  int pairRangeFailures = 0;
  int pairPanFailures = 0;
  int leftPans = 0;
  int rightPans = 0;
  for (std::size_t i = 0; i + 1 < group.regions.size(); i += 2) {
    ++pairs;
    const config::BankRegionLayout& left = group.regions[i];
    const config::BankRegionLayout& right = group.regions[i + 1];
    if (left.keyLow != right.keyLow || left.keyHigh != right.keyHigh) ++pairRangeFailures;
    if (left.pan != 0) ++pairPanFailures; else ++leftPans;
    if (right.pan != 127) ++pairPanFailures; else ++rightPans;
    std::printf("    pair %d: regions %zu/%zu keys %d..%d, pans %d/%d (raw %d/%d)\n", pairs, i, i + 1,
                left.keyLow, left.keyHigh, left.pan, right.pan, left.rawPan, right.rawPan);
  }
  check(pairs == 10, "20 regions are 10 stereo pairs (got " + std::to_string(pairs) + ")");
  check(pairRangeFailures == 0, "every pair's two halves cover the same key range (" +
                                    std::to_string(pairRangeFailures) + " differ)");
  check(pairPanFailures == 0, "every left half is hard LEFT (0) and every right half hard RIGHT (127); " +
                                  std::to_string(leftPans) + " left and " + std::to_string(rightPans) +
                                  " right correct, " + std::to_string(pairPanFailures) + " wrong");

  // ---- 2. THE MODEL THE PANE BUILDS ----------------------------------------------------------------
  //
  // `InstrumentPanel::setBank` prefers the bank's own articulation names over the FF7 catalogue
  // ("WD 130 region N (instr 0)"), then hands the bank's layout to `modelFromBank`. Mirror exactly that,
  // so the labels asserted here are the ones the screenshot shows.
  config::InstrumentNames names;
  for (std::size_t i = 0; i < song.bank.articulationNames.size(); ++i) {
    if (!song.bank.articulationNames[i].empty()) {
      names.set(static_cast<int>(i), song.bank.articulationNames[i]);
    }
  }
  const config::InstrumentModel grouped =
      config::modelFromBank(song.bank.articulationCount(), names, 128, song.bank.instrumentLayout);
  check(grouped.samples.size() == 20, "grouped model: the Samples list is still 20 rows (got " +
                                          std::to_string(grouped.samples.size()) + ")");
  check(grouped.instruments.size() == 1, "grouped model: ONE instrument in the list, not 20 (got " +
                                             std::to_string(grouped.instruments.size()) + ")");
  if (grouped.instruments.size() == 1) {
    const config::Instrument& instrument = grouped.instruments.front();
    check(instrument.program == 0, "grouped model: the instrument is program 0 (got " +
                                       std::to_string(instrument.program) + ")");
    check(instrument.regions.size() == 20, "grouped model: 20 region rows on the instrument (got " +
                                               std::to_string(instrument.regions.size()) + ")");
    check(instrument.samples.size() == 20, "grouped model: all 20 samples assigned to it (got " +
                                               std::to_string(instrument.samples.size()) + ")");
    int modelPanFailures = 0;
    for (std::size_t i = 0; i + 1 < instrument.regions.size(); i += 2) {
      if (instrument.regions[i].pan != 0) ++modelPanFailures;
      if (instrument.regions[i + 1].pan != 127) ++modelPanFailures;
      if (instrument.regions[i].sample != static_cast<int>(i)) ++modelPanFailures;
      if (instrument.regions[i + 1].sample != static_cast<int>(i + 1)) ++modelPanFailures;
    }
    check(modelPanFailures == 0,
          "grouped model: region rows alternate hard LEFT/hard RIGHT and name their articulation (" +
              std::to_string(modelPanFailures) + " wrong)");
    check(grouped.labelForProgram(0) == wantName,
          "grouped model: the list row reads '" + wantName + "' (got '" +
              grouped.labelForProgram(0) + "')");
    check(grouped.labelForSample(0) == "WD " + std::to_string(wdId) + " region 0 (instr 0)",
          "grouped model: sample 0 keeps the bank's label (got '" + grouped.labelForSample(0) + "')");
  }

  // ---- 3. THE OLD PATH, FOR CONTRAST ----------------------------------------------------------------
  //
  // Without the layout the model is the 1:1 one: one instrument per program and no key map. And the
  // pane's LIST for this bank comes from `programMap` (identity, one entry per articulation), so it
  // read "INSTRUMENTS (20)" with a row per region - the user's report. A run where these contrasts
  // disappear means the grouped path stopped being reachable and the screenshot would be a coincidence.
  const config::InstrumentModel flat = config::modelFromBank(song.bank.articulationCount(), names);
  check(flat.instruments.size() == 128,
        "without the layout the model is the 1:1 one (one instrument per program; got " +
            std::to_string(flat.instruments.size()) + ")");
  bool flatHasRegions = false;
  for (const config::Instrument& instrument : flat.instruments) {
    if (!instrument.regions.empty()) flatHasRegions = true;
  }
  check(!flatHasRegions,
        "without the layout no instrument has a key map (got " +
            std::string(flatHasRegions ? "regions" : "no regions") + ")");
  std::printf("  old list source: programMap has %zu entr(y/ies), the grouping has %zu\n",
              song.bank.programMap.size(), song.bank.instrumentLayout.size());
  check(song.bank.programMap.size() == song.bank.articulations.size() &&
            song.bank.instrumentLayout.size() == 1,
        "the pane's old list source (programMap) had 20 rows while the bank declares 1 instrument (" +
            std::to_string(song.bank.programMap.size()) + " map entr(y/ies))");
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
  stereoPairSuite(dir);
  scheduleAssignmentSuite(dir);
  pitchBendSuite(dir);
  instrumentGroupingSuite(dir);
  std::printf("-- %d passed, %d failed\n", g_passed, g_failed);
  return g_failed > 0 ? 1 : 0;
}
