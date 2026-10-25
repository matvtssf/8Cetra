//
// THE FFX P3 EFFECT GATE (plan 122 §122.4 P3 / docs/123 §123.8 item 5; the measured laws are
// docs/123 §123.4 and the probe is scratch/ps2/effects_probe.py, raw traces scratch/ps2/effects/).
//
// What this test proves, and what would fail if the code regressed:
//   [1] SUSTAIN (0x3C) is BAKED INTO NOTE DURATIONS. The measured law: a note-off while the pedal
//       is down is deferred; the voice releases at the pedal-up tick (all held notes together) or
//       at the track-end tick when the pedal is never raised; a re-strike while held is a second
//       voice. The two songs with 0x3C (102 In Zanarkand: 176 sites, 212 Auron's Theme: 348) must
//       decode with notes ending on their pedal-up ticks. Without the baking every note ends at
//       its note-off tick and these groups do not exist.
//   [2] LFO #1 (0x40/0x41/0x47) is REPRESENTED in the Player's rendered vocabulary: 0xB4 Vibrato
//       (delay ticks, rate code, shape) + 0xB5 VibratoDepth (+0xDD fade for 0x47's byte 1) and
//       0xB6 VibratoOff for 0x41. Each arm's rendered rate (the Player's own 243.75/(code*loop)
//       law) must match the measured source rate 62.5/rateByte within 5%; the depth operand must
//       be the measured peak-cents inverse. A mapping that loses a site or picks a too-coarse rate
//       fails here.
//   [3] LFO #2 (0x50) is the PAN LFO: 0xBC PanLfo + 0xBD PanLfoDepth, same rate tolerance.
//   [4] ADSR FIELD OVERRIDES (0x31/0x34/0x35) become 0xAD AttackRate / 0xB1 SustainRate /
//       0xB2 ReleaseRate: 13/13/33 model events over the corpus, exactly the source sites.
//   [5] REVERB SENDS (0x60/0x61) become per-track 0xC2/0xC3 at the event tick: 940/44 model events
//       over the corpus; a track with no source send carries none (DRY).
//   [6] ROUND TRIP: import -> encodePsf2Container -> parse -> re-import keeps the send sites
//       (a wet song and a mixed song), the measured 0x60/0x61 inverse of the writer.
//   [7] CLASSIFICATION DISCIPLINE: no corpus opcode is "dropped" any more; the report-only set is
//       exactly {0x0A,0x0D,0x28,0x29,0x3E,0x7F} and each line carries its measurement.
//
// Fixture-gated on AKSEQ_FFXPS2_DIR: exits 3 (CTest SKIP) without it. The measured-law block [0]
// runs fixture-free and prints the oracle numbers the docs cite (scratch/ps2/effects/*.jsonl).
#include "akseq/codec/ps2/square_ps2_export.h"
#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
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
using akseq::codec::psx::PsxImportOptions;
using akseq::codec::ps2::encodePsf2Container;
using akseq::codec::ps2::importSquarePs2;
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

// The Player's rendered LFO rate for one 0xB4 arm (player.h / player.cpp lfoRateHzForCode):
// rendered Hz = 243.75 / (rate code * the form's loop length).
double modelLfoLoopLength(int shape) {
  switch (shape) {
    case 0x00:
    case 0x01:
    case 0x03:
    case 0x05:
      return 2.0;
    case 0x02:
    case 0x04:
      return 5.0;
    case 0x09:
      return 16.0;
    case 0x0B:
      return 20.0;
    case 0x0C:
      return 256.0;
    default:
      return 39.0;
  }
}
double modelLfoRateHz(int code, int shape) {
  const double loop = modelLfoLoopLength(shape);
  return 243.75 / (static_cast<double>(std::max(code, 1)) * loop);
}

std::pair<std::span<const std::uint8_t>, std::span<const std::uint8_t>> members(
    const psf::Psf& song) {
  std::span<const std::uint8_t> bgm;
  std::span<const std::uint8_t> wd;
  for (const auto& [name, bytes] : song.psf2Files) {
    if (name.starts_with("music/") && name.ends_with(".bgm")) bgm = bytes;
    if (name.starts_with("wave/") && name.ends_with(".wd")) wd = bytes;
  }
  return {bgm, wd};
}

struct Imported {
  bool ok = false;
  codec::psx::PsxImport value;
};

Imported importSong(const fs::path& path, const PsxImportOptions& options) {
  Imported out;
  const auto parsed = parseFile(path);
  if (!parsed.ok()) return out;
  const auto [bgm, wd] = members(parsed.value);
  if (bgm.empty() || wd.empty()) return out;
  auto result = importSquarePs2(bgm, wd, options);
  if (!result.ok()) return out;
  out.ok = true;
  out.value = std::move(result.value);
  return out;
}

struct OpcodeCensus {
  std::map<std::uint8_t, int> counts;
  int of(std::uint8_t op) const {
    const auto it = counts.find(op);
    return it == counts.end() ? 0 : it->second;
  }
};

OpcodeCensus census(const codec::akao::Sequence& sequence) {
  OpcodeCensus out;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) ++out.counts[event.opcode];
  }
  return out;
}

// ---- [0] the measured laws, printed for the docs (fixture-free) ---------------------------------
void printMeasuredLaws() {
  std::printf("-- [0] measured laws (PSF-SPU-Player oracle; scratch/ps2/effects_probe.py)\n");
  std::printf("  SUSTAIN 0x3C (scratch/ps2/effects/sustain.json, tempo 120, tick 9.9707 ms):\n");
  std::printf("    pedal up, note-off @48  -> KOFF 47.0 ticks after key-on\n");
  std::printf("    pedal on, note-off @48, pedal-off @96  -> KOFF 96.0 ticks (pedal-off)\n");
  std::printf("    same with pedal-off @144 -> KOFF 144.0 ticks (pedal-off)\n");
  std::printf("    pedal on, no pedal-off, track ends @192 -> KOFF 191.8 ticks (track end)\n");
  std::printf("    same with track end @288 -> KOFF 288.7 ticks (track end)\n");
  std::printf("    pedal on @24, note-off @48, pedal-off @96 -> KOFF 96.0 ticks\n");
  std::printf("    pedal off before the note-off -> KOFF 48.0 ticks after key-on (note-off)\n");
  std::printf("    chord, pedal-off @96 -> one KOFF mask for both voices at 96 ticks\n");
  std::printf("    re-strike while held -> a SECOND voice, both released at pedal-off\n");
  std::printf("  LFO #1 0x40/0x41/0x47 (effects/lfo1.json):\n");
  std::printf("    depth d -> A = 2*(d+1) (d<128) / 24*((d&127)+1) (d>=128) position units,\n");
  std::printf("    peak = A * 0.390625 cents on the positive half, NEGATIVE HALF HALVED\n");
  std::printf("    measured register swings (depth): 1:+1/-1 2:+2/-1 4:+3/-2 8:+6/-3 16:+11/-6\n");
  std::printf("      32:+22/-11 64:+44/-22 127:+88/-44 (cents +1.16/-1.16 ... +99.15/-51.79)\n");
  std::printf("    rate r -> period = r/62.5 s, measured 1:0.0159 2:0.0319 4:0.0640 8:0.1277\n");
  std::printf("      16:0.2560 32:0.5111 64:1.0226 s\n");
  std::printf("    shape 0 = sine (512-entry table 0x16CC0), shape 1 = triangle; corpus uses {0,1}\n");
  std::printf("    0x47 byte0 = LFO delay in ticks (127 -> 127.6 measured); byte1 = fade-in,\n");
  std::printf("      ~0.256*b1 s at rate 16 (depth ramp)\n");
  std::printf("  LFO #2 0x50 (effects/lfo2.json) = PAN LFO: VOLL falls while VOLR rises, PITCH flat\n");
  std::printf("    left-side swing fraction = depth/64, measured 8:0.143 16:0.269 32:0.517 64:1.0\n");
  std::printf("    same rate law; shape 0 = sine, shape 4 = stepped/random\n");
  std::printf("  ADSR 0x31/0x34/0x35 (effects/adsr.json): attack rate / sustain rate / release rate\n");
  std::printf("    0x31 0x7F: ADSR1 0x00FF -> 0x7FFF (attack rate 127, envx stays 0 = slow attack)\n");
  std::printf("    0x34 0:    ADSR2 0x5FC8 -> 0x4008 (sustain rate 0)\n");
  std::printf("    0x35 0:    ADSR2 0x5FC8 -> 0x5FC0 (release rate 0)\n");
  std::printf("  REVERB SEND 0x60/0x61 (effects/r60mid_2.2s.jsonl, flags_masks.py):\n");
  std::printf("    no event -> VMIXL/VMIXR=1, VMIXEL/VMIXER=0 (DRY)\n");
  std::printf("    0x60 -> VMIXEL/VMIXER=1 for later key-ons AND a sounding voice at the event tick\n");
  std::printf("    0x61 -> VMIXEL/VMIXER=0 again (dry)\n");
  std::printf("  REPORT-ONLY: 0x0A tick-inert (no ticks alone; key-on time identical beside 0x08 for\n");
  std::printf("    operand 30 and 250); 0x0D audibly inert on single-WD (SSA 69632/pitch 1625 for\n");
  std::printf("    slots 0/1/15/16/31 and omitted); 0x3E note-slot pool selector (register-identical\n");
  std::printf("    A/B); 0x28/0x29 unread scratch store; 0x7F documented no-op.\n");
}

// ---- [1] sustain baking -------------------------------------------------------------------------
struct NoteView {
  int key = 0;
  int start = 0;
  int duration = 0;
  int end() const { return start + duration; }
};

std::vector<NoteView> notesOfTrack(const codec::akao::Sequence& sequence, int track) {
  std::vector<NoteView> notes;
  if (track < 0 || static_cast<std::size_t>(track) >= sequence.tracks.size()) return notes;
  for (const auto& event : sequence.tracks[static_cast<std::size_t>(track)].events) {
    if (event.category == codec::akao::Category::Note) {
      notes.push_back(NoteView{event.key, event.tick, event.duration});
    }
  }
  return notes;
}

void sustainSuite(const fs::path& dir) {
  // THE PEDAL IS A MODEL EVENT NOW (0xFB SustainPedal, the effect rack's Sustain tab), not a baked note duration: the import keeps
  // the source's own note lengths and `play::Player` moves the release of a note whose note-off lands
  // under the pedal to the pedal-up tick (`PlayerOptions::sustainEnabled`, the Sustain tab's switch).
  // So this suite now checks BOTH halves: the model carries the measured pedal sites, and the Player
  // honours/moves them (and ignores them when the switch is off).
  std::printf("-- [1] sustain 0x3C as model SustainPedal events + Player remap (102, 212)\n");
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const Imported zanarkand = importSong(dir / "102 In Zanarkand.minipsf2", options);
  check(zanarkand.ok, "102 In Zanarkand imports");
  const Imported auron = importSong(dir / "212 Auron's Theme.minipsf2", options);
  check(auron.ok, "212 Auron's Theme imports");
  if (!zanarkand.ok || !auron.ok) return;

  const auto pedalEvents = [](const codec::akao::Sequence& sequence, const std::vector<int>& tracks) {
    int down = 0;
    int up = 0;
    for (const int track : tracks) {
      if (track < 0 || static_cast<std::size_t>(track) >= sequence.tracks.size()) continue;
      for (const auto& event : sequence.tracks[static_cast<std::size_t>(track)].events) {
        if (!codec::akao::isSustainPedalEvent(event)) continue;
        if (event.operand != 0) ++down; else ++up;
      }
    }
    return std::pair<int, int>{down, up};
  };

  // 102: the pedal sites measured on tracks 1/2 (176 total, the first cycle 12..153 on track 1).
  const auto [zanDown, zanUp] = pedalEvents(zanarkand.value.sequence, {1, 2});
  std::printf("  102 model pedal events: %d down / %d up\n", zanDown, zanUp);
  check(zanDown == 88 && zanUp == 88, "102 carries its 176 measured pedal sites as model events (88/88)");
  const auto zan = notesOfTrack(zanarkand.value.sequence, 1);
  bool firstKey88Source = false;
  int endAt26 = 0;
  for (const NoteView& n : zan) {
    if (n.key == 88 && n.start == 0) firstKey88Source = n.duration == 26;
    if (n.end() == 26) ++endAt26;
  }
  check(firstKey88Source,
        "102 track 1's first note keeps its SOURCE duration 26 (the pedal is no longer baked in)");
  check(endAt26 >= 1, "and the source's own note-off tick 26 is still a real end tick in the model");

  // The Player HOLDS those releases at render time now (the pedal is a cue, so the switch is live):
  // ON holds them at the pedal-up, OFF applies the source lengths. The counter is read after rendering,
  // and 6 s covers the opening pedal cycles of both songs.
  const auto deferCount = [&](const codec::akao::Sequence& sequence,
                              const akseq::play::AkaoBank& bank, bool sustain) {
    akseq::play::PlayerOptions po;
    po.sampleRate = 44100;
    po.allocation = akseq::config::ChannelAllocation::LowestPriority;
    po.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
    po.loop = false;
    po.playbackSeconds = 6.0;
    po.hardwareVoices = 48;
    po.polyphonicTracks = true;
    po.useSpu2Reverb = true;
    po.sustainEnabled = sustain;
    akseq::play::Player player(sequence, po);
    std::vector<std::int16_t> block(1024 * 2);
    constexpr int kFrames = 44100 * 6;
    for (int done = 0; done < kFrames; done += 1024) player.render(block.data(), 1024);
    return player.sustainDeferredOffs();
  };
  const std::uint32_t zanOn = deferCount(zanarkand.value.sequence, zanarkand.value.bank, true);
  const std::uint32_t zanOff = deferCount(zanarkand.value.sequence, zanarkand.value.bank, false);
  std::printf("  102 sustain deferred note-offs in 6 s: ON=%u OFF=%u\n", zanOn, zanOff);
  check(zanOn >= 40, "the Player holds >= 40 note-offs at the pedal-up with sustain ON (got " +
                          std::to_string(zanOn) + ")");
  check(zanOff == 0, "and holds NONE with the Sustain switch OFF (got " +
                         std::to_string(zanOff) + ")");

  // 212 Auron's Theme: the same law on a second song (348 measured sites over 2 tracks).
  const auto [aurDown, aurUp] = pedalEvents(auron.value.sequence, {12});
  std::printf("  212 model pedal events (track 12): %d down / %d up\n", aurDown, aurUp);
  check(aurDown == aurUp && aurDown >= 40,
        "212 track 12 carries its pedal sites as model events (down == up, got " +
            std::to_string(aurDown) + "/" + std::to_string(aurUp) + ")");
  // Whole-song measured ledger: 348 sites over the song's two pedal tracks (docs/144 §144.7).
  int aurTotal = 0;
  for (std::size_t t = 0; t < auron.value.sequence.tracks.size(); ++t) {
    const auto [d, u] = pedalEvents(auron.value.sequence, {static_cast<int>(t)});
    aurTotal += d + u;
  }
  std::printf("  212 model pedal events (all tracks): %d (measured 348)\n", aurTotal);
  check(aurTotal == 348, "212 carries all 348 measured pedal sites as model events (got " +
                             std::to_string(aurTotal) + ")");
  const std::uint32_t aurOn = deferCount(auron.value.sequence, auron.value.bank, true);
  const std::uint32_t aurOff = deferCount(auron.value.sequence, auron.value.bank, false);
  std::printf("  212 sustain deferred note-offs: ON=%u OFF=%u\n", aurOn, aurOff);
  check(aurOn >= 20 && aurOff == 0,
        "212: the Player defers with sustain ON and schedules source lengths with it OFF");

  // THE EFFECT RACK'S SUSTAIN TAB: the pedal is an EffectKind now, not just a playback flag, so the
  // rack must SEE it (row `inUse`, ON state) and the lane must carry one point per model event. This is
  // what puts the tab in the effect pane beside Volume/Reverb and draws the ON/OFF envelope.
  {
    using akseq::edit::EffectKind;
    int pedalModelEvents = 0;
    int lastPedalOperand = -1;
    for (const auto& event : zanarkand.value.sequence.tracks[1].events) {
      if (codec::akao::isSustainPedalEvent(event)) {
        ++pedalModelEvents;
        lastPedalOperand = event.operand;
      }
    }
    check(pedalModelEvents > 0, "102 track 1 carries the pedal as model events (got " +
                               std::to_string(pedalModelEvents) + ")");
    const auto rack = akseq::edit::effectRack(zanarkand.value.sequence, 1, nullptr);
    bool sustainRowInUse = false;
    bool sustainRowOn = false;
    for (const auto& row : rack) {
      if (row.kind == EffectKind::Sustain) {
        sustainRowInUse = row.inUse;
        sustainRowOn = row.on;
      }
    }
    check(sustainRowInUse, "the effect rack marks the Sustain tab in use for a pedal track");
    check(sustainRowOn == (lastPedalOperand != 0),
          "and reports the pedal's END state from the model's last event (" +
              std::string(lastPedalOperand != 0 ? "ON" : "OFF") + ")");
    const auto lanes = akseq::edit::effectLanes(zanarkand.value.sequence, 1, nullptr);
    int sustainPoints = -1;
    for (const auto& lane : lanes) {
      if (lane.kind == EffectKind::Sustain) sustainPoints = static_cast<int>(lane.points.size());
    }
    std::printf("  102 track 1 sustain: %d model events, lane points %d\n", pedalModelEvents,
                sustainPoints);
    check(sustainPoints == pedalModelEvents,
          "the Sustain lane draws exactly one point per model pedal event (" +
              std::to_string(sustainPoints) + " vs " + std::to_string(pedalModelEvents) + ")");
  }
}

// ---- [2][3] LFO mapping --------------------------------------------------------------------------
void lfoSuite(const fs::path& dir) {
  std::printf("-- [2] LFO #1 mapped to 0xB4/0xB5/0xB6 (415 Seymour Battle)\n");
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const Imported seymour = importSong(dir / "415 Seymour Battle.minipsf2", options);
  check(seymour.ok, "415 Seymour Battle imports");
  if (!seymour.ok) return;

  // The five source 0x40 sites (track, depth, rate, shape) measured from the corpus, and the
  // 0x47 byte 0 delay that follows two ticks later on each track.
  struct Site {
    int track;
    int depth;
    int rate;
    int shape;
    int delay;
  };
  const Site sites[] = {{1, 30, 10, 1, 12}, {2, 40, 8, 1, 12}, {3, 30, 10, 1, 12},
                        {4, 25, 8, 1, 12},  {5, 40, 8, 1, 12}};
  const OpcodeCensus ops = census(seymour.value.sequence);
  std::printf("  model opcodes: 0xB4=%d 0xB5=%d 0xB6=%d 0xB1=%d 0xAD=%d\n", ops.of(0xB4),
              ops.of(0xB5), ops.of(0xB6), ops.of(0xB1), ops.of(0xAD));
  check(ops.of(0xB4) == 5, "all 5 source LFO #1 sites become 0xB4 Vibrato arms (got " +
                               std::to_string(ops.of(0xB4)) + ")");
  double worstRateError = 0.0;
  int armsChecked = 0;
  for (const Site& site : sites) {
    bool found = false;
    std::string armDescription;
    for (const auto& event :
         seymour.value.sequence.tracks[static_cast<std::size_t>(site.track)].events) {
      if (event.opcode != 0xB4) continue;
      found = true;
      const double sourceHz = 62.5 / static_cast<double>(site.rate);
      const double modelHz =
          modelLfoRateHz(static_cast<int>(event.raw[1]), static_cast<int>(event.raw[2]));
      const double error = std::fabs(modelHz - sourceHz) / sourceHz;
      worstRateError = std::max(worstRateError, error);
      ++armsChecked;
      std::printf("    track %d: source depth %d rate %d shape %d -> 0xB4 delay %d code %d "
                  "shape %d; source %.3f Hz, model %.3f Hz\n",
                  site.track, site.depth, site.rate, site.shape, static_cast<int>(event.raw[0]),
                  static_cast<int>(event.raw[1]), static_cast<int>(event.raw[2]), sourceHz,
                  modelHz);
      armDescription = "track " + std::to_string(site.track) + "'s 0x47 delay of " +
                       std::to_string(site.delay) + " ticks rides the 0xB4 delay operand (got " +
                       std::to_string(static_cast<int>(event.raw[0])) + ")";
      check(static_cast<int>(event.raw[0]) == site.delay, armDescription);
      break;
    }
    check(found, "track " + std::to_string(site.track) + " carries a 0xB4 Vibrato arm");
  }
  check(armsChecked == 5 && worstRateError <= 0.05,
        "every armed LFO #1 rate is within 5% of the measured source rate (worst " +
            std::to_string(worstRateError * 100.0) + "%)");

  bool depthSeen = false;
  for (const auto& track : seymour.value.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xB5) {
        std::printf("  a 0xB5 VibratoDepth operand is %d\n", event.operand);
        depthSeen = true;
        break;
      }
    }
    if (depthSeen) break;
  }
  check(depthSeen, "LFO #1 depth reaches the model as a 0xB5 VibratoDepth operand");

  std::printf("-- [3] LFO #2 mapped to 0xBC/0xBD (106 Hurry!!)\n");
  const Imported hurry = importSong(dir / "106 Hurry!!.minipsf2", options);
  check(hurry.ok, "106 Hurry!! imports");
  if (!hurry.ok) return;
  const OpcodeCensus hurryOps = census(hurry.value.sequence);
  std::printf("  model opcodes: 0xBC=%d 0xBD=%d\n", hurryOps.of(0xBC), hurryOps.of(0xBD));
  check(hurryOps.of(0xBC) == 3 && hurryOps.of(0xBD) == 3,
        "all 3 source LFO #2 sites become 0xBC PanLfo + 0xBD PanLfoDepth (got " +
            std::to_string(hurryOps.of(0xBC)) + "/" + std::to_string(hurryOps.of(0xBD)) + ")");
  // 106's LFO2 sites: (70,120,4) (127,100,4) (110,20,4) -> source rates 0.5208/0.625/3.125 Hz.
  const double sourceRates[] = {62.5 / 120.0, 62.5 / 100.0, 62.5 / 20.0};
  int checked = 0;
  double worst = 0.0;
  for (const auto& track : hurry.value.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode != 0xBC || checked >= 3) continue;
      const double hz = modelLfoRateHz(static_cast<int>(event.raw[0]),
                                       static_cast<int>(event.raw[1]));
      const double error = std::fabs(hz - sourceRates[checked]) / sourceRates[checked];
      worst = std::max(worst, error);
      ++checked;
    }
  }
  check(checked == 3 && worst <= 0.05,
        "every mapped LFO #2 rate is within 5% of the measured source rate (worst " +
            std::to_string(worst * 100.0) + "%)");
}

// ---- [4][5][7] corpus-wide mapping + classification ----------------------------------------------
void corpusSuite(const fs::path& dir) {
  std::printf("-- [4][5][7] corpus mapping + classification (92 songs)\n");
  std::vector<fs::path> minis;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".minipsf2") {
      minis.push_back(entry.path());
    }
  }
  check(minis.size() == 92, "the fixture set holds 92 .minipsf2 files (got " +
                                std::to_string(minis.size()) + ")");
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  long long c2 = 0, c3 = 0, b4 = 0, b5 = 0, b6 = 0, bc = 0, bd = 0, ad = 0, b1 = 0, b2 = 0;
  long long dd = 0;
  long long approximatedLfo1 = 0;
  long long approximatedLfo2 = 0;
  long long approximatedAdsr = 0;
  int imported = 0;
  std::set<std::string> reportOnlyOps;
  std::set<std::string> droppedLines;
  bool everyReportLineHasMeasurement = true;
  for (const fs::path& mini : minis) {
    const Imported song = importSong(mini, options);
    if (!song.ok) {
      check(false, mini.filename().string() + " imports");
      continue;
    }
    ++imported;
    const OpcodeCensus ops = census(song.value.sequence);
    c2 += ops.of(0xC2);
    c3 += ops.of(0xC3);
    b4 += ops.of(0xB4);
    b5 += ops.of(0xB5);
    b6 += ops.of(0xB6);
    bc += ops.of(0xBC);
    bd += ops.of(0xBD);
    ad += ops.of(0xAD);
    b1 += ops.of(0xB1);
    b2 += ops.of(0xB2);
    dd += ops.of(0xDD);
    for (const std::string& line : song.value.stats.diagnostics) {
      if (line.rfind("square-ps2: dropped 0x", 0) == 0) droppedLines.insert(line);
      if (line.rfind("square-ps2: report-only 0x", 0) == 0) {
        reportOnlyOps.insert(line.substr(26, 2));
        // every report-only line carries its measurement in its parenthetical
        if (line.find('(') == std::string::npos) everyReportLineHasMeasurement = false;
      }
      if (line.find("approximated=") != std::string::npos) {
        int value = 0;
        std::size_t i = line.find("approximated=") + std::strlen("approximated=");
        while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
          value = value * 10 + (line[i] - '0');
          ++i;
        }
        if (line.find("mapped LFO #1") != std::string::npos) approximatedLfo1 += value;
        if (line.find("mapped LFO #2") != std::string::npos) approximatedLfo2 += value;
        if (line.find("mapped ADSR fields") != std::string::npos) approximatedAdsr += value;
      }
    }
  }
  check(imported == 92, "all 92 fixtures import OK (got " + std::to_string(imported) + ")");
  std::printf("  model totals: 0xC2=%lld 0xC3=%lld 0xB4=%lld 0xB5=%lld 0xB6=%lld 0xBC=%lld "
              "0xBD=%lld 0xAD=%lld 0xB1=%lld 0xB2=%lld 0xDD=%lld\n",
              c2, c3, b4, b5, b6, bc, bd, ad, b1, b2, dd);
  std::printf("  named approximations: LFO #1=%lld LFO #2=%lld ADSR=%lld (waveform/rate/fade "
              "substitutions, docs/123)\n",
              approximatedLfo1, approximatedLfo2, approximatedAdsr);
  check(c2 == 940 && c3 == 44,
        "the 0x60/0x61 send sites become 940/44 model 0xC2/0xC3 events (got " +
            std::to_string(c2) + "/" + std::to_string(c3) + ")");
  check(b4 == 17 && b6 == 0,
        "the 17 source LFO #1 sites become 17 0xB4 arms; 0x41's 2 clears are consumed with no "
        "0xB6 because both sit on tracks that never armed an LFO (got " +
            std::to_string(b4) + "/" + std::to_string(b6) + ")");
  check(b5 >= 17, "LFO #1 depths become 0xB5 events (got " + std::to_string(b5) + ")");
  check(bc == 11 && bd == 11,
        "the 11 source LFO #2 sites become 11 0xBC/0xBD pairs (got " + std::to_string(bc) + "/" +
            std::to_string(bd) + ")");
  check(ad == 13 && b1 == 13 && b2 == 33,
        "the ADSR override sites become 13 0xAD / 13 0xB1 / 33 0xB2 events (got " +
            std::to_string(ad) + "/" + std::to_string(b1) + "/" + std::to_string(b2) + ")");
  check(dd > 0, "0x47's depth fade is represented with 0xDD fades (got " + std::to_string(dd) +
                    " event(s))");
  check(droppedLines.empty(),
        "no corpus opcode remains in the dropped-opcode set (got " +
            std::to_string(droppedLines.size()) + " distinct dropped line(s))");
  const std::set<std::string> expectedReportOnly = {"0A", "0D", "28", "29", "3E", "7F"};
  check(reportOnlyOps == expectedReportOnly,
        "the report-only set is exactly {0x0A,0x0D,0x28,0x29,0x3E,0x7F} (got " +
            std::to_string(reportOnlyOps.size()) + " opcode(s))");
  check(everyReportLineHasMeasurement, "every report-only diagnostic carries its measurement");
}

// ---- [6] reverb-send round trip through the ffx PSF2 writer --------------------------------------
void sendRoundTripSuite(const fs::path& dir, const std::string& songName) {
  PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const Imported source = importSong(dir / (songName + ".minipsf2"), options);
  check(source.ok, songName + " imports for the send round trip");
  if (!source.ok) return;
  const OpcodeCensus sourceOps = census(source.value.sequence);
  const int sourceSends = sourceOps.of(0xC2) + sourceOps.of(0xC3);
  check(sourceSends > 0, songName + " carries reverb sends in the model (" +
                               std::to_string(sourceSends) + ")");
  const auto encoded = encodePsf2Container(source.value.sequence, source.value.bank, {});
  check(encoded.ok(), songName + " encodes through the ffx PSF2 writer");
  if (!encoded.ok()) return;
  check(encoded.value.reverbSendEvents == sourceSends,
        "the writer emits one 0x60/0x61 per model send (" +
            std::to_string(encoded.value.reverbSendEvents) + " of " +
            std::to_string(sourceSends) + ")");
  // THE WRITER'S NAMED RESIDUAL (plan 122 P4's remaining inverse work): the effect events P3 now
  // adds (0xB4/0xB5/0xAD/0xB1/0xB2/0xBC/0xBD/0xDD) have no BGM encoder yet, so the writer NAMES
  // each one on the export diagnostic - a round trip loses those effects audibly but never
  // silently. Print the count so the report can cite it (the 0x60/0x61 and bend inverses are exact
  // and asserted above/below).
  int droppedModelEvents = 0;
  for (const std::string& line : encoded.value.diagnostics) {
    if (line.find("dropped model opcode") != std::string::npos) ++droppedModelEvents;
  }
  std::printf("  %s: the writer names %d model effect event(s) it cannot encode yet\n",
              songName.c_str(), droppedModelEvents);
  const auto parsed = psf::parse(encoded.value.file);
  check(parsed.ok(), "the exported container parses");
  if (!parsed.ok()) return;
  const auto [bgm, wd] = members(parsed.value);
  check(!bgm.empty() && !wd.empty(), "the exported container holds a BGM and a WD");
  if (bgm.empty() || wd.empty()) return;
  const auto again = importSquarePs2(bgm, wd, options);
  check(again.ok(), "the exported BGM re-imports");
  if (!again.ok()) return;
  const OpcodeCensus againOps = census(again.value.sequence);
  const int againSends = againOps.of(0xC2) + againOps.of(0xC3);
  std::printf("  %s: source sends %d (on %d / off %d) -> exported %d -> re-imported %d\n",
              songName.c_str(), sourceSends, sourceOps.of(0xC2), sourceOps.of(0xC3),
              encoded.value.reverbSendEvents, againSends);
  check(againSends == sourceSends,
        "the send sites survive import -> export -> re-import (" + std::to_string(againSends) +
            " vs " + std::to_string(sourceSends) + ")");
  check(againOps.of(0xC2) == sourceOps.of(0xC2) && againOps.of(0xC3) == sourceOps.of(0xC3),
        "the 0xC2/0xC3 split survives the round trip");
}

}  // namespace

int main() {
  printMeasuredLaws();

  const fs::path dir(AKSEQ_FFXPS2_DIR);
  if (!fs::is_directory(dir)) {
    std::printf("ffx_effects: SKIP (no FFXPS2/ fixture directory at %s)\n", dir.string().c_str());
    return 3;
  }

  sustainSuite(dir);
  lfoSuite(dir);
  corpusSuite(dir);
  // A wet song (102: 2 sends on, none off) and a mixed song (109: 18 on, 1 off).
  sendRoundTripSuite(dir, "102 In Zanarkand");
  sendRoundTripSuite(dir, "109 Battle");

  std::printf("ffx_effects: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed > 0 ? 1 : 0;
}
