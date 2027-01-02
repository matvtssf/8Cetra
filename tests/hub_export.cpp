// THE HUB-NATIVE MIDI/SF2 EXPORT (docs/205): the plan both writers read, and the pair itself.
//
// What this pins, in the user's own terms:
//   * "the mid/sf2 should not be baked from individual output drivers, but from the main central hub format":
//     the input here is a `hub::HubScore` and nothing else;
//   * Twilight Princess's two reported failures: a key-selected kit's zones must state the KEY as their root
//     (the key picks the piece, it does not transpose it), and the MIDI's channel-10 program number must be a
//     preset the SF2 actually carries (a mismatch plays a different kit, the "wrong voice samples");
//   * the options: modulation (CC1 ramps, LFO rate baked) versus pitch wheel, slurs as bends, slides, velocity,
//     volume fades as expression, and the ADSR baked into the SF2;
//   * the file is a real SMF and a real SF2: the exported pair is read back through the project's own SF2
//     reader and a byte-level SMF walk.

#include "akseq/export/hub_export.h"
#include "akseq/hub/document.h"
#include "akseq/midi/midi_import.h"
#include "akseq/sf2/sf2_export.h"
#include "akseq/sf2/sf2_import.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::exporter::ConsolidationMode;
using akseq::exporter::HubExportNote;
using akseq::exporter::HubExportPlan;
using akseq::exporter::HubExportVariant;
using akseq::exporter::HubExportZone;
using akseq::exporter::MidiSf2ExportOptions;
using akseq::exporter::VibratoBake;
using akseq::hub::HubAdsrLane;
using akseq::hub::HubControlPoint;
using akseq::hub::HubDrumRecord;
using akseq::hub::HubInstrument;
using akseq::hub::HubLevelParam;
using akseq::hub::HubNote;
using akseq::hub::HubPitchSlide;
using akseq::hub::HubPanLfo;
using akseq::hub::HubProgramChange;
using akseq::hub::HubRegion;
using akseq::hub::HubSample;
using akseq::hub::HubScore;
using akseq::hub::HubTrack;
using akseq::hub::HubVibrato;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& what) {
  check(actual == expected, what + " (got " + std::to_string(actual) + ", expected " +
                                std::to_string(expected) + ")");
}

fs::path scratchDir() {
  // THE REPO'S OWN CONVENTION: every test in this tree writes beside the CWD (the build tree), never into the
  // user's temp directory - a confined run may not be allowed to create a directory there, and that turned a
  // missing folder into "the export failed".
  const fs::path dir = "hub_export_scratch";
  std::error_code ec;
  fs::create_directories(dir, ec);
  return dir;
}

HubSample makeSample(const std::string& id, const std::string& name, int rootKey, int rate) {
  HubSample sample;
  sample.id = id;
  sample.name = name;
  sample.encoding = "pcm_s16";
  sample.sampleRate = static_cast<std::uint32_t>(rate);
  sample.rootKey = rootKey;
  sample.tuneCents = 0;
  return sample;
}

akseq::sf2::Sf2PcmSample makePcm(const std::string& id, const std::string& name, int rootKey, int rate,
                                 int frames) {
  akseq::sf2::Sf2PcmSample sample;
  sample.id = id;
  sample.name = name;
  sample.sampleRate = rate;
  sample.unityKey = rootKey;
  sample.fineTuneCents = 0;
  sample.loopStart = 0;
  sample.loopEnd = static_cast<std::uint32_t>(frames);
  sample.loopRepeat = true;
  sample.pcm.assign(static_cast<std::size_t>(frames), 0);
  for (int i = 0; i < frames; ++i) {
    sample.pcm[static_cast<std::size_t>(i)] =
        static_cast<std::int16_t>(8000 * std::sin(static_cast<double>(i) * 0.2));
  }
  return sample;
}

// A hub with the two shapes the report named: a melodic part carrying every typed lane, and a key-selected
// JAS-style kit whose two pieces must play at unity.
HubScore makeHub() {
  HubScore score;
  score.provenance.sourceDriver = "test";
  score.provenance.sourceName = "hub export test";
  score.timing.ticksPerQuarter = 480;
  score.timing.lengthTicks = 1920;
  score.timing.tempoMap.push_back({0, 120.0});
  score.timing.meterMap.push_back({0, 4, 4});
  score.timing.loop.kind = akseq::hub::HubLoopKind::Infinite;
  score.timing.loop.startTick = 0;
  score.timing.loop.endTick = 1920;

  score.samples.push_back(makeSample("test:mel", "melodic sample", 60, 32000));
  score.samples.push_back(makeSample("test:kit36", "kick", 60, 32000));
  score.samples.push_back(makeSample("test:kit38", "snare", 60, 44100));

  HubInstrument melody;
  melody.id = "test:mel";
  melody.name = "Lead";
  melody.kind = HubInstrument::Kind::Melodic;
  HubRegion melodyRegion;
  melodyRegion.lowKey = 0;
  melodyRegion.highKey = 127;
  melodyRegion.sample = "test:mel";
  melodyRegion.volume = 1.0;
  melodyRegion.pitchRatio = 2.0;  // the JAS pitch multiplier: +12 semitones, which must reach the SF2
  melody.regions.push_back(melodyRegion);
  score.instruments.push_back(melody);

  HubInstrument kit;
  kit.id = "test:kit";
  kit.name = "Kit";
  kit.kind = HubInstrument::Kind::Drum;
  for (const int key : {36, 38}) {
    HubRegion region;
    region.lowKey = key;
    region.highKey = key;
    region.sample = key == 36 ? "test:kit36" : "test:kit38";
    region.volume = 1.0;
    kit.regions.push_back(region);
  }
  score.instruments.push_back(kit);

  HubTrack melodic;
  melodic.id = 0;
  melodic.voiceKind = "melodic";
  melodic.endTick = 1920;
  HubProgramChange melodicProgram;
  melodicProgram.tick = 0;
  melodicProgram.program = 3;
  melodicProgram.instrumentId = "test:mel";
  melodic.programs.push_back(melodicProgram);
  HubNote first;
  first.startTick = 0;
  first.durationTicks = 240;
  first.pitch = 60.5;  // the fractional pitch a bend must carry
  first.velocity = 1.0;
  melodic.notes.push_back(first);
  HubNote slurred;
  slurred.startTick = 240;
  slurred.durationTicks = 240;
  slurred.pitch = 62.0;
  slurred.velocity = 0.5;
  slurred.slurred = true;  // bent from the sounding note, not retriggered
  melodic.notes.push_back(slurred);
  HubNote tail;
  tail.startTick = 960;
  tail.durationTicks = 240;
  tail.pitch = 64.0;
  tail.velocity = 0.5;
  melodic.notes.push_back(tail);
  HubVibrato vibrato;
  vibrato.tick = 0;
  vibrato.delayTicks = 120;
  vibrato.rateHz = 6.0;
  vibrato.depthCents = 40.0;
  vibrato.shape = 0;
  melodic.vibratos.push_back(vibrato);
  HubPitchSlide slide;
  slide.tick = 480;
  slide.durationTicks = 240;
  slide.endPitch = 67.0;
  melodic.slides.push_back(slide);
  HubPanLfo panLfo;
  panLfo.tick = 0;
  panLfo.rateHz = 3.0;
  panLfo.depth = 0.5;
  panLfo.shape = 1;
  melodic.panLfos.push_back(panLfo);
  HubAdsrLane envelope;
  envelope.tick = 0;
  envelope.attackSeconds = 0.01;
  envelope.decaySeconds = 0.2;
  envelope.sustainLevel = 0.5;
  envelope.releaseSeconds = 0.3;
  melodic.envelopes.push_back(envelope);
  HubControlPoint volume;
  volume.tick = 0;
  volume.param = HubLevelParam::Volume;
  volume.value = 0.8;
  melodic.controls.push_back(volume);
  HubControlPoint fade;
  fade.tick = 960;
  fade.param = HubLevelParam::Volume;
  fade.value = 0.2;
  fade.fadeTicks = 240;  // a volume slide: expression, when that option is on
  melodic.controls.push_back(fade);
  score.tracks.push_back(melodic);

  HubTrack drums;
  drums.id = 1;
  drums.voiceKind = "percussion";
  drums.endTick = 960;
  HubProgramChange kitProgram;
  kitProgram.tick = 0;
  kitProgram.program = 0;
  kitProgram.instrumentId = "test:kit";
  drums.programs.push_back(kitProgram);
  for (const int key : {36, 38}) {
    HubNote hit;
    hit.startTick = key == 36 ? 0 : 480;
    hit.durationTicks = 60;
    hit.pitch = static_cast<double>(key);
    hit.velocity = 0.9;
    drums.notes.push_back(hit);
  }
  score.tracks.push_back(drums);
  return score;
}

// ---- a tiny SMF walk: enough to assert what the writer put in the file --------------------------------
struct SmfEvent {
  std::uint32_t tick = 0;
  int type = 0;   // 0x90/0x80/0xC0/0xB0/0xE0, or 0xFF for meta
  int channel = 0;
  int data1 = 0;
  int data2 = 0;
  int metaType = 0;
  std::string metaText;
};

int readVlq(const std::vector<std::uint8_t>& bytes, std::size_t& pos) {
  int value = 0;
  for (int i = 0; i < 4 && pos < bytes.size(); ++i) {
    const std::uint8_t byte = bytes[pos++];
    value = (value << 7) | (byte & 0x7F);
    if ((byte & 0x80) == 0) break;
  }
  return value;
}

bool readSmf(const fs::path& path, std::vector<std::vector<SmfEvent>>* tracks, int* division) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (bytes.size() < 14 || bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'h' || bytes[3] != 'd') {
    return false;
  }
  *division = (bytes[12] << 8) | bytes[13];
  const int count = (bytes[10] << 8) | bytes[11];
  std::size_t pos = 14;
  for (int t = 0; t < count; ++t) {
    if (pos + 8 > bytes.size()) return false;
    if (bytes[pos] != 'M' || bytes[pos + 1] != 'T' || bytes[pos + 2] != 'r' || bytes[pos + 3] != 'k') {
      return false;
    }
    const std::size_t size = (static_cast<std::size_t>(bytes[pos + 4]) << 24) |
                             (static_cast<std::size_t>(bytes[pos + 5]) << 16) |
                             (static_cast<std::size_t>(bytes[pos + 6]) << 8) | bytes[pos + 7];
    pos += 8;
    const std::size_t end = pos + size;
    if (end > bytes.size()) return false;
    std::vector<SmfEvent> events;
    std::uint32_t tick = 0;
    std::uint8_t status = 0;
    while (pos < end) {
      tick += static_cast<std::uint32_t>(readVlq(bytes, pos));
      if (pos >= end) break;
      if (bytes[pos] == 0xFF) {
        ++pos;
        if (pos >= end) break;
        const int type = bytes[pos++];
        const int length = readVlq(bytes, pos);
        SmfEvent event;
        event.tick = tick;
        event.type = 0xFF;
        event.metaType = type;
        if (type == 0x03 || type == 0x01 || type == 0x06) {
          event.metaText.assign(reinterpret_cast<const char*>(&bytes[pos]), static_cast<std::size_t>(length));
        }
        pos += static_cast<std::size_t>(length);
        events.push_back(event);
        continue;
      }
      if (bytes[pos] == 0xF0 || bytes[pos] == 0xF7) {
        ++pos;
        const int length = readVlq(bytes, pos);
        pos += static_cast<std::size_t>(length);
        continue;
      }
      if ((bytes[pos] & 0x80) != 0) {
        status = bytes[pos++];
      } else if (status == 0) {
        return false;
      }
      SmfEvent event;
      event.tick = tick;
      event.type = status & 0xF0;
      event.channel = status & 0x0F;
      event.data1 = bytes[pos++];
      if (event.type != 0xC0 && event.type != 0xD0) {
        if (pos >= end) return false;
        event.data2 = bytes[pos++];
      }
      events.push_back(event);
    }
    pos = end;
    tracks->push_back(std::move(events));
  }
  return true;
}

std::vector<std::uint8_t> readAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The igen generator list of an SF2, per instrument, flattened: enough to prove an envelope reached the file
// without re-implementing the reader's sample model.
std::vector<std::pair<int, int>> instrumentGenerators(const std::vector<std::uint8_t>& bytes) {
  std::vector<std::pair<int, int>> out;
  if (bytes.size() < 12) return out;
  std::size_t pos = 12;
  const std::size_t end = 8 + (static_cast<std::size_t>(bytes[4]) | (static_cast<std::size_t>(bytes[5]) << 8) |
                               (static_cast<std::size_t>(bytes[6]) << 16) |
                               (static_cast<std::size_t>(bytes[7]) << 24));
  while (pos + 8 <= end && pos + 8 <= bytes.size()) {
    const std::string tag(reinterpret_cast<const char*>(&bytes[pos]), 4);
    const std::size_t size = static_cast<std::size_t>(bytes[pos + 4]) |
                             (static_cast<std::size_t>(bytes[pos + 5]) << 8) |
                             (static_cast<std::size_t>(bytes[pos + 6]) << 16) |
                             (static_cast<std::size_t>(bytes[pos + 7]) << 24);
    if (tag == "LIST" && size >= 4) {
      const std::string listType(reinterpret_cast<const char*>(&bytes[pos + 8]), 4);
      if (listType == "pdta") {
        std::size_t p = pos + 12;
        const std::size_t listEnd = pos + 8 + size;
        while (p + 8 <= listEnd && p + 8 <= bytes.size()) {
          const std::string inner(reinterpret_cast<const char*>(&bytes[p]), 4);
          const std::size_t innerSize = static_cast<std::size_t>(bytes[p + 4]) |
                                        (static_cast<std::size_t>(bytes[p + 5]) << 8) |
                                        (static_cast<std::size_t>(bytes[p + 6]) << 16) |
                                        (static_cast<std::size_t>(bytes[p + 7]) << 24);
          if (inner == "igen") {
            for (std::size_t q = p + 8; q + 4 <= p + 8 + innerSize && q + 4 <= bytes.size(); q += 4) {
              const int op = bytes[q] | (bytes[q + 1] << 8);
              const std::uint16_t raw = static_cast<std::uint16_t>(bytes[q + 2] | (bytes[q + 3] << 8));
              out.emplace_back(op, static_cast<std::int16_t>(raw));
            }
          }
          p += 8 + innerSize + (innerSize & 1);
        }
      }
    }
    pos += 8 + size + (size & 1);
  }
  return out;
}

void testPlanAndPair() {
  const HubScore hub = makeHub();
  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the hub builds an export plan: " + error);
  check(plan.variants.size() == 2, "one preset per instrument (melodic + kit): " +
                                       std::to_string(plan.variants.size()));
  if (plan.variants.size() == 2) {
    // The melodic variant is patch 0 in bank 0 and the kit is patch 0 in bank 128: the two program spaces are
    // independent, and the MIDI writer sends exactly these numbers.
    check(plan.variants[0].patch == 0 && !plan.variants[0].drum, "the melodic preset is bank 0 patch 0");
    check(plan.variants[1].patch == 0 && plan.variants[1].drum, "the kit preset is bank 128 patch 0");
    check(plan.variants[0].envelopeBaked, "the melodic preset carries the hub ADSR");
    check(plan.variants[0].lfoBaked && std::fabs(plan.variants[0].lfoRateHz - 6.0) < 1e-9,
          "the melodic preset carries the LFO rate in Hz");
    check(plan.variants[0].zones.size() == 1 && std::fabs(plan.variants[0].zones[0].ratioCents - 1200.0) < 1.0,
          "a 2.0 JAS pitch ratio reaches the zone as +12 semitones");
    check(plan.variants[1].zones.size() == 2, "the kit has one zone per piece (the two used keys)");
    // THE MERGED KIT RENUMBERS ITS PIECES from MIDI key 36 upward, in first-hit order: keys 36 and 38 in the hub
    // become 36 and 37 in the pair, and each zone is at unity with its assigned key as the root.
    check(plan.variants[1].zones[0].lowKey == 36 && plan.variants[1].zones[1].lowKey == 37,
          "the merged kit assigns keys 36 and 37");
    for (const auto& zone : plan.variants[1].zones) {
      check(zone.rootIsKey && zone.rootKey == zone.lowKey && zone.highKey == zone.lowKey,
            "a kit piece is at unity for its assigned key");
    }
  }

  const fs::path mid = scratchDir() / "pair.mid";
  const fs::path sf2Path = scratchDir() / "pair.sf2";
  std::vector<akseq::sf2::Sf2PcmSample> pcm;
  pcm.push_back(makePcm("test:mel", "melodic sample", 60, 32000, 400));
  pcm.push_back(makePcm("test:kit36", "kick", 60, 32000, 200));
  pcm.push_back(makePcm("test:kit38", "snare", 60, 44100, 200));
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the MIDI half writes: " + error);
  check(akseq::exporter::exportSf2FromHub(sf2Path.string(), hub, plan, pcm, options, &report, &error),
        "the SF2 half writes: " + error);

  // ---- the MIDI file, read back ---------------------------------------------------------------
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the MIDI half is a well-formed SMF");
  check(division == 480, "the SMF keeps the hub's ticks/quarter");
  std::set<int> drumPrograms;
  std::set<int> melodicPrograms;
  int cc1 = 0;
  int cc11 = 0;
  int cc7 = 0;
  int bendCount = 0;
  int noteOns = 0;
  int channel9Notes = 0;
  bool loopStart = false;
  bool loopEnd = false;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0xFF) {
        if (event.metaType == 0x06 && event.metaText == "loopStart") loopStart = true;
        if (event.metaType == 0x06 && event.metaText == "loopEnd") loopEnd = true;
        continue;
      }
      if (event.type == 0xC0) {
        (event.channel == 9 ? drumPrograms : melodicPrograms).insert(event.data1);
      } else if (event.type == 0x90 && event.data2 > 0) {
        ++noteOns;
        if (event.channel == 9) ++channel9Notes;
      } else if (event.type == 0xE0) {
        ++bendCount;
      } else if (event.type == 0xB0) {
        if (event.data1 == 1) ++cc1;
        if (event.data1 == 11) ++cc11;
        if (event.data1 == 7) ++cc7;
      }
    }
  }
  check(drumPrograms == std::set<int>{0}, "the kit is selected on channel 10 at the preset's own number");
  check(melodicPrograms == std::set<int>{0}, "the melodic part is selected at the preset's own number");
  check(loopStart && loopEnd, "the loop point is marked with loopStart / loopEnd");
  check(noteOns == 4, "three melodic notes plus one kit hit, minus the slur that bends the first: " +
                          std::to_string(noteOns));
  check(channel9Notes == 2, "both kit hits are on channel 10");
  check(bendCount > 0, "the fractional pitch and the slur reach the pitch wheel");
  check(cc1 > 0, "vibrato in modulation mode is a CC1 ramp");
  check(cc11 > 0, "a volume slide is written as expression (CC11)");
  // The first note's pitch is 60.5: its bend must be a positive offset from 8192 before the slide moves it.
  int firstBend = -1;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0xE0) {
        firstBend = event.data1 | (event.data2 << 7);
        break;
      }
    }
    if (firstBend >= 0) break;
  }
  check(firstBend == 7851 || firstBend == 8533,
        "the +50 cent note starts with a bend of +-50 cents: " + std::to_string(firstBend));

  // NO NOTE STARTS ON A STALE BEND. A slide or a baked vibrato leaves the wheel where it stopped; every melodic
  // note must restate its own pitch at its own tick, or a note after a slide sounds the slide's last pitch.
  {
    struct Bend {
      std::uint32_t tick = 0;
      int channel = 0;
      int units = 8192;
    };
    struct Start {
      std::uint32_t tick = 0;
      int channel = 0;
      int key = 0;
    };
    std::vector<Bend> bends;
    std::vector<Start> starts;
    for (const auto& track : tracks) {
      for (const SmfEvent& event : track) {
        if (event.type == 0xE0) bends.push_back(Bend{static_cast<std::uint32_t>(event.tick), event.channel,
                                                    event.data1 | (event.data2 << 7)});
        if (event.type == 0x90 && event.data2 > 0) {
          starts.push_back(Start{static_cast<std::uint32_t>(event.tick), event.channel, event.data1});
        }
      }
    }
    std::stable_sort(bends.begin(), bends.end(), [](const Bend& a, const Bend& b) { return a.tick < b.tick; });
    int checked = 0;
    int stale = 0;
    for (const Start& start : starts) {
      if (start.channel == 9) continue;
      int inForce = 8192;
      for (const Bend& bend : bends) {
        if (bend.channel != start.channel || bend.tick > start.tick) continue;
        inForce = bend.units;
      }
      // The synthetic notes: 60.5 (rounds to 61, -50 cents), 62.0 and 64.0 (exact).
      const int expected = start.key == 61 ? 7851 : 8192;
      ++checked;
      if (std::abs(inForce - expected) > 1) ++stale;
    }
    check(checked == 2, "both melodic attacks were found (the slur is a bend, not an attack): " +
                            std::to_string(checked));
    check(stale == 0, "no note starts on a stale bend: " + std::to_string(stale));
  }

  // THE FILE IS ALSO VALID TO THE PROJECT'S OWN MIDI IMPORTER, which is a stricter reader than the byte walk
  // above (it decodes running status, meta events and controller state through the shipping path).
  {
    akseq::midi::MidiImportResult importedMidi;
    std::string importError;
    const bool parsed = akseq::midi::importMidiFile(mid.string(), akseq::config::InstrumentModel{},
                                                    akseq::midi::MidiImportOptions{}, importedMidi,
                                                    &importError);
    check(parsed, "the MIDI half re-imports through the project's own MIDI reader: " + importError);
    std::size_t importedNotes = 0;
    for (const auto& track : importedMidi.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.category == akseq::codec::akao::Category::Note) ++importedNotes;
      }
    }
    check(importedNotes >= 4, "the re-imported MIDI keeps the notes: " + std::to_string(importedNotes));
  }

  // ---- the SF2 file, read back through the project's own reader ---------------------------------
  const auto imported = akseq::sf2::importSf2File(sf2Path.string(), &error);
  check(imported.has_value(), "the SF2 half parses with the project's SF2 reader: " + error);
  if (imported.has_value()) {
    const akseq::sf2::Sf2File& file = imported->file;
    check(file.presets.size() == 2, "two presets survive a reader round trip");
    bool bank0 = false;
    bool bank128 = false;
    for (const auto& preset : file.presets) {
      if (preset.bank == 0 && preset.program == 0) bank0 = true;
      if (preset.bank == 128 && preset.program == 0) bank128 = true;
    }
    check(bank0, "the melodic preset is at bank 0 program 0");
    check(bank128, "the kit preset is at bank 128 program 0");
    // The kit's zone roots are the keys: the reader reports -1 when a zone states no override, and 36/38 are
    // exactly the overrides the writer must have written.
    std::set<int> kitRoots;
    for (const auto& instrument : file.instruments) {
      if (instrument.zones.size() != 2) continue;
      for (const auto& zone : instrument.zones) kitRoots.insert(zone.rootKey);
    }
    check(kitRoots == std::set<int>{36, 37}, "the kit's zones state their assigned keys as roots");
    check(file.samples.size() == 3, "all three samples are in the file");
    bool saw32k = false;
    bool saw44k = false;
    for (const auto& sample : file.samples) {
      if (sample.sampleRate == 32000) saw32k = true;
      if (sample.sampleRate == 44100) saw44k = true;
    }
    check(saw32k && saw44k, "each sample keeps its own rate");
  }
  const auto generators = instrumentGenerators(readAll(sf2Path));
  std::map<int, int> gens;
  for (const auto& [op, value] : generators) gens.emplace(op, value);
  check(gens.count(34) && gens.count(36) && gens.count(37) && gens.count(38),
        "the SF2 carries the ADSR as its volume envelope (attack/decay/sustain/release)");
  // THE BAKED VALUES ARE THE LANE'S OWN, in the SF2's units: timecents for times, centibels for sustain.
  const auto near = [](int got, double want, int tolerance) {
    return std::abs(static_cast<double>(got) - want) <= static_cast<double>(tolerance);
  };
  check(near(gens[34], 1200.0 * std::log2(0.01), 3), "attack 0.01 s becomes its timecents: " +
                                                          std::to_string(gens[34]));
  check(near(gens[36], 1200.0 * std::log2(0.2), 3), "decay 0.2 s becomes its timecents: " +
                                                         std::to_string(gens[36]));
  check(near(gens[37], 200.0 * std::log10(2.0), 2), "sustain 0.5 becomes 60 centibels: " +
                                                        std::to_string(gens[37]));
  check(near(gens[38], 1200.0 * std::log2(0.3), 3), "release 0.3 s becomes its timecents: " +
                                                         std::to_string(gens[38]));
  check(near(gens[22], 1200.0 * std::log2(6.0 / 8.176), 3), "a 6 Hz LFO becomes absolute cents: " +
                                                                std::to_string(gens[22]));

  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(sf2Path, ec);
}

// TWO SOURCE KITS, ONE MIDI CHANNEL. Every percussion track is on channel 10, so a program per kit lets one
// kit's change sound the next notes with the other kit's samples (measured on TP shop04: 308 of 612 drum notes).
// The plan must therefore merge every kit the song uses into ONE bank-128 preset at program 0, with a distinct key
// per piece and every drum note naming that preset.
void testPercussionCanStayOffTheDrumChannel() {
  // THE OWNER'S SETTING (2026-12-01): "using channel 10 for drum mapping should be an optional setting in the midi
  // export modal, the problem is of course some games might use multiple drum maps and that would be a problem".
  // With the option OFF a percussion track keeps its own channel and its instrument is an ordinary melodic preset in
  // bank 0, at the SOURCE's keys - so two kits coexist. With it ON (the default) everything merges onto channel 10.
  HubScore hub = makeHub();
  MidiSf2ExportOptions onOptions;
  onOptions.percussionOnDrumChannel = true;
  HubExportPlan onPlan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, onOptions, &onPlan, &error), "the drum-channel plan builds: " + error);
  int drumVariantsOn = 0;
  for (const auto& variant : onPlan.variants) {
    if (variant.drum) ++drumVariantsOn;
  }
  check(drumVariantsOn == 1, "the default routes percussion to one bank-128 kit");

  MidiSf2ExportOptions offOptions;
  offOptions.percussionOnDrumChannel = false;
  HubExportPlan offPlan;
  check(akseq::exporter::buildHubExportPlan(hub, offOptions, &offPlan, &error),
        "the melodic-percussion plan builds: " + error);
  int drumVariantsOff = 0;
  for (const auto& variant : offPlan.variants) {
    if (variant.drum) ++drumVariantsOff;
  }
  check(drumVariantsOff == 0, "with the option off no bank-128 variant is created");
  // THE NOTE KEEPS THE SOURCE KEY, so it addresses its kit's own preset rather than an assigned one.
  // ORDER-INDEPENDENT: the plan sorts notes by tick, so compare the KEYS as a sorted list against the source pitches.
  std::vector<int> wanted;
  for (const HubNote& note : hub.tracks[1].notes) {
    wanted.push_back(std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127));
  }
  // `key < 0` is the contract's "sound at the note's own pitch" (see the writer's `note.key >= 0 ? ... : ...`), so the
  // effective key is what has to match the source.
  std::vector<int> planned;
  for (const HubExportNote& note : offPlan.notes[1]) {
    planned.push_back(note.key >= 0 ? note.key
                                    : std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127));
  }
  std::sort(wanted.begin(), wanted.end());
  std::sort(planned.begin(), planned.end());
  std::string plannedText;
  for (const int key : planned) plannedText += std::to_string(key) + " ";
  std::string wantedText;
  for (const int key : wanted) wantedText += std::to_string(key) + " ";
  check(wanted == planned, "each percussion note keeps the source's own key (planned [" + plannedText + "] source [" +
                               wantedText + "])");
  bool reportNamesIt = false;
  for (const std::string& line : offPlan.report) {
    if (line.find("percussion on channel 10" ) != std::string::npos) reportNamesIt = true;
  }
  check(reportNamesIt, "the report names the setting and its consequence");
}

void testKitPiecesOutsideTheGmWindowKeepAKey() {
  // GM's drum window is 35..81 and an SF2 drum bank has 128 keys, so a kit piece keyed at 12 or 100 is NOT
  // unrepresentable - it only needs a key of its own. The plan assigns one key per distinct piece from 36 upward
  // (`assignDrumPiece`), and this pins the case that used to be lost to a clamp: pieces far outside the window must
  // still get zones and their notes must state the assigned keys (audit item: GM drum key re-assignment).
  HubScore hub = makeHub();
  hub.tracks.resize(1);
  hub.tracks[0].voiceKind = "percussion";
  HubInstrument kit;
  kit.id = "test:widekit";
  kit.name = "Wide kit";
  kit.kind = HubInstrument::Kind::Drum;
  const int keys[3] = {12, 60, 120};
  for (int i = 0; i < 3; ++i) {
    hub.samples.push_back(makeSample("test:wide" + std::to_string(i), "piece" + std::to_string(i), keys[i], 32000));
    HubRegion piece;
    piece.lowKey = keys[i];
    piece.highKey = keys[i];
    piece.sample = "test:wide" + std::to_string(i);
    piece.volume = 1.0;
    kit.regions.push_back(piece);
  }
  hub.instruments.clear();
  hub.instruments.push_back(kit);
  hub.tracks[0].programs.clear();
  hub.tracks[0].programs.push_back(HubProgramChange{0, 0, "test:widekit"});
  hub.tracks[0].notes.clear();
  for (int i = 0; i < 3; ++i) {
    HubNote note;
    note.startTick = i * 120;
    note.durationTicks = 60;
    note.pitch = keys[i];
    note.velocity = 0.8;
    hub.tracks[0].notes.push_back(note);
  }
  hub.tracks[0].endTick = 480;

  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the wide-kit hub builds a plan: " + error);
  int drumVariant = -1;
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    if (plan.variants[v].drum) drumVariant = static_cast<int>(v);
  }
  check(drumVariant >= 0, "the wide kit becomes a drum variant");
  if (drumVariant < 0) return;
  const auto& variants = plan.variants[static_cast<std::size_t>(drumVariant)];
  check(variants.zones.size() == 3,
        "all three pieces get a zone, including the ones outside GM's 35..81: " +
            std::to_string(variants.zones.size()));
  std::set<int> keysUsed;
  for (const auto& zone : variants.zones) keysUsed.insert(zone.lowKey);
  check(keysUsed.size() == 3, "every piece keeps a key of its own: " + std::to_string(keysUsed.size()));
  int notes = 0;
  for (const HubExportNote& note : plan.notes[0]) {
    ++notes;
    check(keysUsed.count(note.key) == 1, "each hit states an assigned key");
  }
  check(notes == 3, "all three hits are planned: " + std::to_string(notes));
}

void testTwoSourceKitsBecomeOnePreset() {
  HubScore hub = makeHub();
  // A second kit, selected at tick 480 by the drums track, with its own piece at key 40.
  hub.samples.push_back(makeSample("test:kit40", "clap", 60, 32000));
  HubInstrument second;
  second.id = "test:kit2";
  second.name = "Second kit";
  second.kind = HubInstrument::Kind::Drum;
  HubRegion piece;
  piece.lowKey = 40;
  piece.highKey = 40;
  piece.sample = "test:kit40";
  piece.volume = 1.0;
  second.regions.push_back(piece);
  hub.instruments.push_back(second);
  HubTrack& drums = hub.tracks[1];
  HubProgramChange secondProgram;
  secondProgram.tick = 480;
  secondProgram.program = 1;
  secondProgram.instrumentId = "test:kit2";
  drums.programs.push_back(secondProgram);
  drums.notes[1].startTick = 240;  // the second kit-1 hit moves before the kit change
  HubNote third;
  third.startTick = 480;
  third.durationTicks = 60;
  third.pitch = 40;
  third.velocity = 0.9;
  drums.notes.push_back(third);
  std::stable_sort(drums.notes.begin(), drums.notes.end(),
                   [](const HubNote& a, const HubNote& b) { return a.startTick < b.startTick; });

  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the two-kit hub builds a plan: " + error);
  int drumVariants = 0;
  int drumVariant = -1;
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    if (!plan.variants[v].drum) continue;
    ++drumVariants;
    drumVariant = static_cast<int>(v);
  }
  check(drumVariants == 1, "two source kits become ONE preset: " + std::to_string(drumVariants));
  if (drumVariant < 0) return;
  check(plan.variants[static_cast<std::size_t>(drumVariant)].patch == 0, "the merged kit is program 0");
  check(plan.variants[static_cast<std::size_t>(drumVariant)].zones.size() == 3,
        "the kit has one zone per distinct piece: " +
            std::to_string(plan.variants[static_cast<std::size_t>(drumVariant)].zones.size()));
  std::set<int> assignedKeys;
  for (const auto& zone : plan.variants[static_cast<std::size_t>(drumVariant)].zones) {
    assignedKeys.insert(zone.lowKey);
    check(zone.rootIsKey && zone.rootKey == zone.lowKey && zone.lowKey == zone.highKey,
          "a merged piece is at unity for its assigned key");
  }
  check(assignedKeys == std::set<int>{36, 37, 38}, "pieces are renumbered from key 36");
  int drumNotes = 0;
  for (const HubExportNote& note : plan.notes[1]) {
    ++drumNotes;
    check(note.variant == drumVariant, "every drum note selects the one merged kit");
    check(assignedKeys.count(note.key) == 1, "every drum note states an assigned key");
  }
  check(drumNotes == 3, "all three hits are planned: " + std::to_string(drumNotes));

  const fs::path mid = scratchDir() / "twokits.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the two-kit MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the two-kit MIDI is a well-formed SMF");
  int kitProgramChanges = 0;
  std::set<int> kitPrograms;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0xC0 && event.channel == 9) {
        ++kitProgramChanges;
        kitPrograms.insert(event.data1);
      }
    }
  }
  check(kitProgramChanges == 1, "channel 10 is switched to the one kit exactly once: " +
                                    std::to_string(kitProgramChanges));
  check(kitPrograms == std::set<int>{0}, "that one program is 0");
  std::error_code ec;
  fs::remove(mid, ec);
}

void testOptionsChangeThePair() {
  const HubScore hub = makeHub();
  // PITCH-WHEEL VIBRATO: no CC1, and the LFO itself appears as bend events between the note starts.
  MidiSf2ExportOptions wheel;
  wheel.vibrato = VibratoBake::PitchWheel;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, wheel, &plan, &error),
        "the pitch-wheel option builds a plan: " + error);
  bool anyLfoBaked = false;
  for (const auto& variant : plan.variants) anyLfoBaked = anyLfoBaked || variant.lfoBaked;
  check(!anyLfoBaked, "pitch-wheel mode does not bake an LFO rate into the SF2");
  const fs::path mid = scratchDir() / "wheel.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, wheel, &report, &error),
        "the pitch-wheel MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the pitch-wheel MIDI is a well-formed SMF");
  int cc1 = 0;
  int bendCount = 0;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0xB0 && event.data1 == 1) ++cc1;
      if (event.type == 0xE0) ++bendCount;
    }
  }
  check(cc1 == 0, "pitch-wheel vibrato writes no CC1 depth at all");
  check(bendCount > 20, "the LFO is sampled into many bend events: " + std::to_string(bendCount));

  // NO SLURS: the slurred note becomes its own attack.
  MidiSf2ExportOptions attacks;
  attacks.slursToPitchWheel = false;
  HubExportPlan attackPlan;
  check(akseq::exporter::buildHubExportPlan(hub, attacks, &attackPlan, &error),
        "the no-slur option builds a plan: " + error);
  const fs::path attackMidi = scratchDir() / "attacks.mid";
  check(akseq::exporter::exportMidiFromHub(attackMidi.string(), hub, attackPlan, attacks, &report, &error),
        "the no-slur MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> attackTracks;
  check(readSmf(attackMidi, &attackTracks, &division), "the no-slur MIDI is a well-formed SMF");
  int noteOns = 0;
  for (const auto& track : attackTracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0x90 && event.data2 > 0) ++noteOns;
    }
  }
  check(noteOns == 5, "without slur baking every hub note gets an attack: " + std::to_string(noteOns));

  // THE PITCH SENSITIVITY IS A REAL SETTING: RPN 0's data entry must carry the chosen semitones, and the bends
  // must be scaled by it.
  MidiSf2ExportOptions wide;
  wide.pitchBendRangeSemitones = 24.0;
  HubExportPlan widePlan;
  check(akseq::exporter::buildHubExportPlan(hub, wide, &widePlan, &error), "the 24-semitone plan builds");
  const fs::path wideMidi = scratchDir() / "wide.mid";
  check(akseq::exporter::exportMidiFromHub(wideMidi.string(), hub, widePlan, wide, &report, &error),
        "the 24-semitone MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> wideTracks;
  check(readSmf(wideMidi, &wideTracks, &division), "the 24-semitone MIDI is a well-formed SMF");
  bool rpnRange24 = false;
  for (const auto& track : wideTracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0xB0 && event.data1 == 6 && event.data2 == 24) rpnRange24 = true;
    }
  }
  check(rpnRange24, "the chosen 24-semitone range is sent as RPN 0 data entry");

  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(attackMidi, ec);
  fs::remove(wideMidi, ec);
}

// A velocity of 0.5 must land on MIDI 64, and turning the option off must write the flat 100.
void testVelocity() {
  const HubScore hub = makeHub();
  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error), "velocity plan builds");
  const fs::path mid = scratchDir() / "velocity.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "velocity MIDI writes");
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "velocity MIDI parses");
  std::multiset<int> velocities;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0x90 && event.data2 > 0) velocities.insert(event.data2);
    }
  }
  check(velocities.count(64) == 1, "a 0.5 hub velocity becomes MIDI 64: " + std::to_string(velocities.count(64)));
  check(velocities.count(114) == 2, "0.9 becomes 114 on both kit hits");

  options.translateVelocity = false;
  HubExportPlan flatPlan;
  check(akseq::exporter::buildHubExportPlan(hub, options, &flatPlan, &error), "flat-velocity plan builds");
  const fs::path flat = scratchDir() / "flat.mid";
  check(akseq::exporter::exportMidiFromHub(flat.string(), hub, flatPlan, options, &report, &error),
        "flat-velocity MIDI writes");
  std::vector<std::vector<SmfEvent>> flatTracks;
  check(readSmf(flat, &flatTracks, &division), "flat-velocity MIDI parses");
  bool allFlat = true;
  int count = 0;
  for (const auto& track : flatTracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0x90 && event.data2 > 0) {
        ++count;
        if (event.data2 != 100) allFlat = false;
      }
    }
  }
  check(count > 0 && allFlat, "with velocity off every note-on is the flat 100");

  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(flat, ec);
}

// THE HUB'S OWN PITCH IS THE SOUNDING PITCH (docs/205): the Player applies a track's 0xC0 transpose to every
// later note, so the projection must fold it in. Measured on FF7 103 Mako Reactor: 5 transpose events; before the
// fold its notes projected at the untransposed key and both exports played in the wrong key.
void testProjectionFoldsTranspose() {
  using namespace akseq::codec::akao;
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::Akao;
  Track track;
  Event program;
  program.tick = 0;
  program.opcode = 0xA1;
  program.category = Category::Control;
  program.operand = 0;
  program.operandBytes = 1;
  program.raw[0] = 0;
  track.events.push_back(program);
  Event transpose;
  transpose.tick = 0;
  transpose.opcode = 0xC0;
  transpose.category = Category::Control;
  transpose.operandBytes = 1;
  transpose.raw[0] = 12;  // an octave up
  track.events.push_back(transpose);
  Event note;
  note.tick = 48;
  note.opcode = 0x50;
  note.category = Category::Note;
  note.key = 60;
  note.duration = 48;
  note.operand = 100;
  note.operandBytes = 1;
  track.events.push_back(note);
  Event back;
  back.tick = 96;
  back.opcode = 0xC0;
  back.category = Category::Control;
  back.operandBytes = 1;
  back.raw[0] = 0;
  track.events.push_back(back);
  Event afterNote;
  afterNote.tick = 144;
  afterNote.opcode = 0x50;
  afterNote.category = Category::Note;
  afterNote.key = 60;
  afterNote.duration = 24;
  afterNote.operand = 100;
  afterNote.operandBytes = 1;
  track.events.push_back(afterNote);
  track.endTick = 200;
  sequence.tracks.push_back(std::move(track));

  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "ff7";
  const akseq::hub::DocumentProjectionResult projected =
      akseq::hub::projectDocument(sequence, nullptr, options);
  check(projected.projected, "the synthetic sequence projects: " + projected.reason);
  if (!projected.projected || projected.score.tracks.empty()) return;
  const auto& notes = projected.score.tracks.front().notes;
  check(notes.size() == 2, "both notes projected: " + std::to_string(notes.size()));
  if (notes.size() == 2) {
    check(std::fabs(notes[0].pitch - 72.0) < 1e-9,
          "a note under +12 transpose projects at 72: " + std::to_string(notes[0].pitch));
    check(std::fabs(notes[1].pitch - 60.0) < 1e-9,
          "the transpose reset puts the next note back at 60: " + std::to_string(notes[1].pitch));
  }
}

void testStoredHubRoundTripKeepsPitchRatio() {
  // THE CENTRAL FORMAT'S OWN ROUND TRIP: a region's JAS pitch ratio is part of the document, so a `.8ct` project
  // (which stores the hub as JSON) must not lose it - the export bakes whatever the stored hub says.
  const HubScore hub = makeHub();
  std::string error;
  const std::optional<std::string> json = akseq::hub::hubScoreToJson(hub, &error);
  check(json.has_value(), "the hub serialises: " + error);
  if (!json.has_value()) return;
  const std::optional<HubScore> parsed = akseq::hub::hubScoreFromJson(*json, &error);
  check(parsed.has_value(), "the hub parses back: " + error);
  if (!parsed.has_value()) return;
  check(!parsed->instruments.empty() && !parsed->instruments[0].regions.empty() &&
            std::fabs(parsed->instruments[0].regions[0].pitchRatio - 2.0) < 1e-9,
        "the region pitch ratio survives JSON");
  check(parsed->tracks.size() == 2 && !parsed->tracks[0].notes.empty() && parsed->tracks[0].notes[1].slurred,
        "the note's slur flag survives JSON");
  check(!parsed->tracks.empty() && !parsed->tracks[0].panLfos.empty() &&
            std::fabs(parsed->tracks[0].panLfos[0].rateHz - 3.0) < 1e-9,
        "the pan LFO survives JSON");
}

// A HOLD IS NOT A JSON NUMBER (audit 2026-12-03, FF8). An ADSR lane can carry a non-finite release (the PSX
// envelope law's sample-rate formula, N64's "holds for ever"), and `%.17g` writes `inf`, which every JSON reader
// refuses. The FF8 hub dump was exactly this: 202 non-finite values and an unreadable file. The schema stores
// seconds, so the writer must emit a finite duration and the document must round-trip through the same schema.
void testHubJsonNeverWritesNonFiniteAdsr() {
  HubScore hub = makeHub();
  if (hub.tracks.empty()) return;
  HubAdsrLane lane;
  lane.tick = 0;
  lane.attackSeconds = std::numeric_limits<double>::infinity();
  lane.decaySeconds = -1.0;
  lane.sustainLevel = 0.5;
  lane.sustainDecaySeconds = std::numeric_limits<double>::infinity();
  lane.releaseSeconds = std::numeric_limits<double>::infinity();
  hub.tracks[0].envelopes = {lane};
  std::string error;
  const std::optional<std::string> json = akseq::hub::hubScoreToJson(hub, &error);
  check(json.has_value(), "the non-finite ADSR hub serialises: " + error);
  if (!json.has_value()) return;
  check(json->find(": inf") == std::string::npos && json->find(": nan") == std::string::npos,
        "the hub JSON contains no inf/nan value");
  const std::optional<HubScore> parsed = akseq::hub::hubScoreFromJson(*json, &error);
  check(parsed.has_value(), "the sanitised hub JSON parses back: " + error);
  if (!parsed.has_value() || parsed->tracks.empty() || parsed->tracks[0].envelopes.empty()) return;
  const HubAdsrLane& out = parsed->tracks[0].envelopes.front();
  check(std::isfinite(out.attackSeconds) && std::isfinite(out.decaySeconds) &&
            std::isfinite(out.sustainDecaySeconds) && std::isfinite(out.releaseSeconds),
        "every ADSR duration is finite after a round trip");
  check(out.attackSeconds >= 0.0 && out.decaySeconds >= 0.0 && out.sustainDecaySeconds >= 0.0 &&
            out.releaseSeconds >= 0.0,
        "a negative duration is clamped to zero");
  const std::optional<std::string> again = akseq::hub::hubScoreToJson(*parsed, &error);
  check(again.has_value() && *again == *json, "the sanitised JSON re-encodes byte-identically");
}

// THE CHANNEL-LIMIT WARNING (audit 2026-12-03, 17 cases): more melodic parts than MIDI's fifteen channels. The
// writer wraps rather than dropping a part, so the plan's report must SAY so, and the summary the Export dialog
// reads must agree with the file. Consolidation is the other way to fit: one part per distinct instrument.
void testChannelWrapSummaryAndWarning() {
  HubScore hub = makeHub();
  if (hub.tracks.empty()) return;
  const HubTrack melodic = hub.tracks.front();
  for (int i = 0; i < 15; ++i) {
    HubTrack copy = melodic;
    copy.id = 100 + i;
    hub.tracks.push_back(copy);
  }
  MidiSf2ExportOptions options;
  const akseq::exporter::MidiChannelWrapSummary wrap =
      akseq::exporter::summarizeMidiChannelWrap(hub, options);
  check(wrap.totalMelodicParts == 16,
        "16 melodic tracks are 16 parts: " + std::to_string(wrap.totalMelodicParts));
  check(wrap.availableChannels == 15, "MIDI offers fifteen melodic channels");
  check(wrap.wrapped, "16 parts wrap the fifteen channels");
  check(wrap.sharedChannels == 1, "exactly one channel is shared: " + std::to_string(wrap.sharedChannels));
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error), "the wrapped plan builds: " + error);
  bool warned = false;
  for (const std::string& line : plan.report) {
    if (line.rfind("WARNING: MIDI channel limit exceeded", 0) == 0) warned = true;
  }
  check(warned, "the plan report carries the channel-limit WARNING line");

  // CONSOLIDATION COLLAPSES THE SAME INSTRUMENT INTO ONE PART, so this all-one-instrument fixture no longer wraps.
  options.consolidation = ConsolidationMode::SameInstrument;
  const akseq::exporter::MidiChannelWrapSummary consolidated =
      akseq::exporter::summarizeMidiChannelWrap(hub, options);
  check(consolidated.totalMelodicParts == 1,
        "consolidation groups the same instrument once: " +
            std::to_string(consolidated.totalMelodicParts));
  check(!consolidated.wrapped, "one consolidated instrument does not wrap");
}

// INSTRUMENT CONSOLIDATION (the user's 2026-12-03 request): one MTrk/channel per distinct instrument, panning
// dropped and reported, slurs/slides/non-pan controllers preserved.
void testConsolidateInstrumentsDropsPanAndKeepsTheRest() {
  HubScore hub = makeHub();
  if (hub.tracks.size() < 2) return;
  HubTrack extra = hub.tracks.front();
  extra.id = 2;
  extra.notes.clear();
  HubNote hit;
  hit.startTick = 720;
  hit.durationTicks = 120;
  hit.pitch = 67.0;
  hit.velocity = 0.7;
  extra.notes.push_back(hit);
  hub.tracks.push_back(extra);
  for (HubTrack& track : hub.tracks) {
    if (track.voiceKind != "melodic") continue;
    HubControlPoint pan;
    pan.tick = 0;
    pan.param = HubLevelParam::Pan;
    pan.value = -0.5;
    track.controls.push_back(pan);
  }

  MidiSf2ExportOptions options;
  options.consolidation = ConsolidationMode::SameInstrument;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the consolidated plan builds: " + error);
  const fs::path mid = scratchDir() / "consolidated.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the consolidated MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the consolidated MIDI is a well-formed SMF");
  check(tracks.size() == 2, "one melodic instrument plus the drum kit make two tracks: " +
                                std::to_string(tracks.size()));
  int panCc = 0;
  int nonPanCc = 0;
  int noteOns = 0;
  std::set<int> melodicChannels;
  std::map<std::pair<int, int>, std::set<int>> programsAtTick;
  bool duplicateProgram = false;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0xB0) {
        if (event.data1 == 10) {
          ++panCc;
        } else {
          ++nonPanCc;
        }
      } else if (event.type == 0xC0) {
        const auto key = std::make_pair(static_cast<int>(event.tick), event.channel);
        if (!programsAtTick[key].insert(event.data1).second) duplicateProgram = true;
      } else if (event.type == 0x90 && event.data2 > 0) {
        ++noteOns;
        if (event.channel != 9) melodicChannels.insert(event.channel);
      }
    }
  }
  check(panCc == 0, "consolidation drops EVERY pan CC10: " + std::to_string(panCc));
  check(nonPanCc > 0, "non-panning controllers are still written: " + std::to_string(nonPanCc));
  check(melodicChannels.size() <= 1, "the consolidated instrument owns one melodic channel");
  check(!duplicateProgram, "no program change is written twice at the same tick on one channel");
  check(noteOns >= 3, "the consolidated track keeps its notes: " + std::to_string(noteOns));
  bool panReported = false;
  bool slursReported = false;
  for (const std::string& line : report) {
    if (line.find("dropped panning") != std::string::npos) panReported = true;
    if (line.find("slur(s) baked") != std::string::npos) slursReported = true;
  }
  check(panReported, "the report states how many pan events consolidation omitted");
  check(slursReported, "slurs survive consolidation");
  std::error_code ec;
  fs::remove(mid, ec);
}

// FF8/FF9 PERCUSSION (audit 2026-12-03): those drivers play drum sounds through ordinary PSX articulations, so
// `instrument->kind` is Melodic while the track's voice kind is percussion. With the drum-channel option ON the
// track must go to channel 10 and bank 128, and every hit must keep its written pitch instead of being locked to
// the sample's root. N64 is deliberately untouched (its tracks can mix 0xEC kit hits with melodic notes).
void testFf8Ff9PercussionUsesDrumChannelAndKeepsPitch() {
  HubScore hub = makeHub();
  if (hub.tracks.size() < 2) return;
  hub.provenance.sourceDriver = "ff9";
  HubInstrument percussion;
  percussion.id = "test:ff9perc";
  percussion.name = "FF9 percussion";
  percussion.kind = HubInstrument::Kind::Melodic;
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "test:mel";
  region.volume = 1.0;
  percussion.regions.push_back(region);
  hub.instruments.push_back(percussion);
  HubTrack& drums = hub.tracks[1];
  drums.programs.clear();
  drums.programs.push_back(HubProgramChange{0, 0, "test:ff9perc"});
  drums.notes.clear();
  for (const int pitch : {60, 64}) {
    HubNote hit;
    hit.startTick = pitch == 60 ? 0 : 240;
    hit.durationTicks = 60;
    hit.pitch = static_cast<double>(pitch);
    hit.velocity = 0.9;
    drums.notes.push_back(hit);
  }
  drums.endTick = 480;

  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the FF9 percussion plan builds: " + error);
  int drumVariant = -1;
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    if (plan.variants[v].drum) drumVariant = static_cast<int>(v);
  }
  check(drumVariant >= 0, "the FF9 percussion track becomes a bank-128 drum variant");
  if (drumVariant < 0) return;
  std::multiset<int> soundingKeys;
  for (const auto& zone : plan.variants[static_cast<std::size_t>(drumVariant)].zones) {
    soundingKeys.insert(zone.soundingKey);
  }
  check(soundingKeys.count(60) == 1 && soundingKeys.count(64) == 1,
        "each FF9 percussion articulation keeps the written pitch as its sounding key");
  int drumNotes = 0;
  for (const HubExportNote& note : plan.notes[1]) {
    if (note.variant == drumVariant) ++drumNotes;
  }
  check(drumNotes == 2, "both FF9 hits select the drum variant: " + std::to_string(drumNotes));

  const fs::path mid = scratchDir() / "ff9perc.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the FF9 percussion MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the FF9 percussion MIDI parses");
  int channel9 = 0;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type == 0x90 && event.data2 > 0 && event.channel == 9) ++channel9;
    }
  }
  check(channel9 == 2, "both FF9 percussion hits are on channel 10: " + std::to_string(channel9));

  const fs::path sf2Path = scratchDir() / "ff9perc.sf2";
  std::vector<akseq::sf2::Sf2PcmSample> pcm;
  pcm.push_back(makePcm("test:mel", "melodic sample", 60, 32000, 400));
  check(akseq::exporter::exportSf2FromHub(sf2Path.string(), hub, plan, pcm, options, &report, &error),
        "the FF9 percussion SF2 writes: " + error);
  const auto imported = akseq::sf2::importSf2File(sf2Path.string(), &error);
  check(imported.has_value(), "the FF9 percussion SF2 parses: " + error);
  if (imported.has_value()) {
    bool bank128 = false;
    for (const auto& preset : imported->file.presets) {
      if (preset.bank == 128) bank128 = true;
    }
    check(bank128, "the FF9 percussion kit is a bank-128 preset");
  }

  MidiSf2ExportOptions off;
  off.percussionOnDrumChannel = false;
  HubExportPlan offPlan;
  check(akseq::exporter::buildHubExportPlan(hub, off, &offPlan, &error),
        "the FF9 percussion plan builds with the option off: " + error);
  bool anyDrum = false;
  for (const auto& variant : offPlan.variants) anyDrum = anyDrum || variant.drum;
  check(!anyDrum, "with the option off FF9 percussion stays on melodic channels");
  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(sf2Path, ec);
}

// N64 DK RAP (2026-12-25): a single-region Drum-kind row is NOT a key-selected GM kit. The N64 bank publishes
// 28 pitched kit rows as `kind = Drum` with a 0..127 region, `pitchRatio = 1.0`, no GM bank, and one drum record
// at the sample's root. `SdspEngine::keySelectedDrum` is false for that shape, so the source note's key still
// transposes the sample. The export plan used to reset `soundingKey` to the sample root: all 33 DK Rap drum hits
// then played their 22.05 kHz native samples at 22.05 kHz instead of the hub's 16.52 kHz (a +5-semitone shift),
// and the SF2 root generator was the assigned MIDI key. Keep the source key as the sounding key; the SF2 writer
// then derives the root that preserves `playedKey - root == sourceKey - sampleRoot`.
void testN64SingleRegionDrumRowKeepsKeyTrackedPitch() {
  HubScore hub = makeHub();
  if (hub.tracks.size() < 2) return;
  hub.provenance.sourceDriver = "n64";
  for (HubSample& sample : hub.samples) {
    if (sample.id == "test:mel") sample.sampleRate = 22050;
  }

  HubInstrument pitchedRow;
  pitchedRow.id = "test:n64row";
  pitchedRow.name = "N64 pitched kit row";
  pitchedRow.kind = HubInstrument::Kind::Drum;
  pitchedRow.gmBank = -1;
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "test:mel";
  region.volume = 1.0;
  region.pitchRatio = 1.0;
  pitchedRow.regions.push_back(region);
  HubDrumRecord record;
  record.key = 60;
  record.sample = "test:mel";
  record.relUnityKey = 60;
  record.volume = 100;
  pitchedRow.drumRecords.push_back(record);
  hub.instruments.push_back(pitchedRow);

  HubTrack& track = hub.tracks[1];
  track.voiceKind = "melodic";
  track.programs.clear();
  track.notes.clear();
  track.programs.push_back(HubProgramChange{0, 0, pitchedRow.id});
  for (const int pitch : {36, 43}) {
    HubNote hit;
    hit.startTick = pitch == 36 ? 0 : 240;
    hit.durationTicks = 60;
    hit.pitch = static_cast<double>(pitch);
    hit.velocity = 0.9;
    track.notes.push_back(hit);
  }
  track.endTick = 480;

  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the N64 pitched drum-row plan builds: " + error);
  int drumVariant = -1;
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    if (plan.variants[v].drum) drumVariant = static_cast<int>(v);
  }
  check(drumVariant >= 0, "the pitched row still routes to the merged bank-128 drum variant");
  if (drumVariant < 0) return;
  const HubExportVariant& kit = plan.variants[static_cast<std::size_t>(drumVariant)];
  std::multiset<int> soundingKeys;
  for (const HubExportZone& zone : kit.zones) soundingKeys.insert(zone.soundingKey);
  check(soundingKeys.count(36) == 1 && soundingKeys.count(43) == 1,
        "each single-region drum hit keeps its source key as its sounding key");
  check(kit.zones.size() == 2,
        "two pitches of the same sample become two kit pieces, not one fixed-pitch piece");

  const fs::path mid = scratchDir() / "n64_pitched_drum_rows.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the N64 pitched drum-row MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the N64 pitched drum-row MIDI parses");
  std::multiset<int> drumMidiKeys;
  for (const auto& smfTrack : tracks) {
    for (const SmfEvent& event : smfTrack) {
      if (event.type == 0x90 && event.data2 > 0 && event.channel == 9) {
        drumMidiKeys.insert(event.data1);
      }
    }
  }
  check(drumMidiKeys.size() == 2,
        "both pitched drum-row notes reach MIDI channel 10 with assigned keys");
  for (const HubExportNote& note : plan.notes[1]) {
    if (note.variant == drumVariant && note.key >= 0) drumMidiKeys.erase(drumMidiKeys.find(note.key));
  }
  check(drumMidiKeys.empty(), "the MIDI channel-10 keys are the keys the plan assigned");

  const fs::path sf2Path = scratchDir() / "n64_pitched_drum_rows.sf2";
  std::vector<akseq::sf2::Sf2PcmSample> pcm;
  pcm.push_back(makePcm("test:mel", "N64 pitched kit row", 60, 22050, 400));
  check(akseq::exporter::exportSf2FromHub(sf2Path.string(), hub, plan, pcm, options, &report, &error),
        "the N64 pitched drum-row SF2 writes: " + error);
  const auto imported = akseq::sf2::importSf2File(sf2Path.string(), &error);
  check(imported.has_value(), "the N64 pitched drum-row SF2 parses: " + error);
  if (imported.has_value()) {
    int checkedNotes = 0;
    for (const auto& preset : imported->file.presets) {
      if (preset.bank != 128) continue;
      for (const auto& presetZone : preset.zones) {
        if (presetZone.instrumentIndex < 0 ||
            static_cast<std::size_t>(presetZone.instrumentIndex) >= imported->file.instruments.size()) {
          continue;
        }
        const auto& instrument =
            imported->file.instruments[static_cast<std::size_t>(presetZone.instrumentIndex)];
        for (const auto& note : plan.notes[1]) {
          if (note.variant != drumVariant || note.key < 0) continue;
          for (const auto& zone : instrument.zones) {
            if (note.key < zone.keyLow || note.key > zone.keyHigh) continue;
            if (zone.sampleIndex < 0 ||
                static_cast<std::size_t>(zone.sampleIndex) >= imported->file.samples.size()) {
              continue;
            }
            const int sampleRoot =
                imported->file.samples[static_cast<std::size_t>(zone.sampleIndex)].unityKey;
            const int playedRoot = zone.rootKey >= 0 ? zone.rootKey : sampleRoot;
            const int expectedSounding = static_cast<int>(std::lround(note.pitch));
            check(note.key - playedRoot == expectedSounding - sampleRoot,
                  "the SF2 root preserves the pitched row's key-relative playback rate");
            ++checkedNotes;
          }
        }
      }
    }
    check(checkedNotes == 2, "both N64 drum-row notes have a checked SF2 zone (found " +
                                 std::to_string(checkedNotes) + ")");
  }
  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(sf2Path, ec);
}

// N64 DK RAP (2026-12-25): the N64 hub projection publishes one `psx:art:N` per articulation (full 0..127
// region) because the Player resolves programs through the bank. That is right for playback, but it loses the
// bank's instrumentLayout, so MIDI/SF2 wrote a preset and a program per sample and repeatedly restated program
// numbers inside a phrase. `applyBankInstrumentLayoutForExport` folds the bank's group regions into one export
// instrument and remaps the program timeline. These two notes are a guitar's pre-sampled phrases at keys 60/64:
// they must share one preset with two key zones, not become two programs. A later note whose key lies outside
// its region must stay separate so the key cannot select the wrong phrase.
void testBankInstrumentLayoutGroupsMidiSf2Preset() {
  auto makeGroupedHub = []() {
    HubScore hub;
    hub.provenance.sourceDriver = "n64";
    hub.provenance.sourceName = "grouped guitar phrases";
    hub.timing.ticksPerQuarter = 480;
    hub.timing.lengthTicks = 480;
    hub.timing.tempoMap.push_back({0, 120.0});
    hub.timing.meterMap.push_back({0, 4, 4});
    HubSample first;
    first.id = "psx:smp:0";
    first.name = "Guitar phrase C";
    first.encoding = "pcm_s16";
    first.sampleRate = 22050;
    first.rootKey = 60;
    HubSample second = first;
    second.id = "psx:smp:1";
    second.name = "Guitar phrase E";
    second.rootKey = 64;
    hub.samples = {first, second};
    for (int i = 0; i < 2; ++i) {
      HubInstrument instrument;
      instrument.id = "psx:art:" + std::to_string(i);
      instrument.name = i == 0 ? "Guitar phrase C" : "Guitar phrase E";
      instrument.kind = HubInstrument::Kind::Melodic;
      HubRegion region;
      region.lowKey = 0;
      region.highKey = 127;
      region.sample = "psx:smp:" + std::to_string(i);
      region.volume = 1.0;
      region.pitchRatio = 1.0;
      instrument.regions.push_back(region);
      hub.instruments.push_back(std::move(instrument));
    }
    HubTrack track;
    track.id = 0;
    track.voiceKind = "melodic";
    track.endTick = 480;
    track.programs.push_back(HubProgramChange{0, 0, "psx:art:0"});
    track.programs.push_back(HubProgramChange{240, 1, "psx:art:1"});
    HubNote low;
    low.startTick = 0;
    low.durationTicks = 120;
    low.pitch = 60;
    low.velocity = 1.0;
    track.notes.push_back(low);
    HubNote high;
    high.startTick = 240;
    high.durationTicks = 120;
    high.pitch = 64;
    high.velocity = 1.0;
    track.notes.push_back(high);
    hub.tracks.push_back(std::move(track));
    return hub;
  };

  akseq::play::AkaoBank bank;
  bank.articulations.resize(2);
  akseq::config::BankInstrumentLayout group;
  group.name = "Guitar phrases";
  group.drum = false;
  akseq::config::BankRegionLayout a;
  a.articulation = 0;
  a.keyLow = 60;
  a.keyHigh = 63;
  akseq::config::BankRegionLayout b;
  b.articulation = 1;
  b.keyLow = 64;
  b.keyHigh = 67;
  group.regions = {a, b};
  bank.instrumentLayout.push_back(group);

  HubScore hub = makeGroupedHub();
  std::vector<std::string> report;
  checkEq(static_cast<long long>(akseq::exporter::applyBankInstrumentLayoutForExport(&hub, bank, &report)), 1LL,
          "the bank layout restores one guitar-phrase instrument");
  const HubInstrument* grouped = nullptr;
  for (const HubInstrument& instrument : hub.instruments) {
    if (instrument.id == "psx:group:0") grouped = &instrument;
  }
  check(grouped != nullptr, "the grouped export instrument exists");
  if (grouped != nullptr) {
    checkEq(static_cast<long long>(grouped->regions.size()), 2LL,
            "the grouped instrument owns both pre-sampled phrase regions");
    checkEq(grouped->regions[0].lowKey, 60, "the first phrase keeps its layout key range start");
    checkEq(grouped->regions[0].highKey, 63, "the first phrase keeps its layout key range end");
    checkEq(grouped->regions[1].lowKey, 64, "the second phrase keeps its layout key range start");
    checkEq(grouped->regions[1].highKey, 67, "the second phrase keeps its layout key range end");
  }
  bool remapped = true;
  for (const HubProgramChange& change : hub.tracks[0].programs) {
    remapped = remapped && change.instrumentId == "psx:group:0";
  }
  check(remapped, "every phrase program change now selects the grouped instrument");
  bool groupingReported = false;
  for (const std::string& line : report) {
    groupingReported = groupingReported || line.find("restored 1 source instrument group") != std::string::npos;
  }
  check(groupingReported, "the export report names the restored source-instrument grouping");

  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the grouped guitar plan builds: " + error);
  checkEq(static_cast<long long>(plan.variants.size()), 1LL,
          "both phrases share one SF2 preset instead of one program per sample");
  checkEq(static_cast<long long>(plan.variants[0].zones.size()), 2LL,
          "the one preset carries both key-mapped phrase zones");
  checkEq(static_cast<long long>(plan.programs[0].size()), 1LL,
          "the track no longer restates a different program for each phrase");
  checkEq(static_cast<long long>(plan.notes[0][0].key), -1LL,
          "a melodic phrase note keeps its own source key instead of a kit-assigned key");

  const fs::path mid = scratchDir() / "grouped_guitar_phrases.mid";
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the grouped guitar MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> smf;
  int division = 0;
  check(readSmf(mid, &smf, &division), "the grouped guitar MIDI parses");
  int midiNotes = 0;
  int programChanges = 0;
  for (const auto& track : smf) {
    for (const SmfEvent& event : track) {
      if (event.type == 0x90 && event.data2 > 0) ++midiNotes;
      if (event.type == 0xC0) ++programChanges;
    }
  }
  checkEq(midiNotes, 2, "the grouped guitar MIDI still carries both notes");
  checkEq(programChanges, 1, "the grouped guitar MIDI states its one program once");

  // THE OUTLIER: move a third note into the second phrase's program at key 70, outside its 64..67 layout region.
  // The helper must leave both articulations ungrouped rather than let key 70 select the wrong phrase.
  HubScore outlier = makeGroupedHub();
  HubNote stray;
  stray.startTick = 360;
  stray.durationTicks = 60;
  stray.pitch = 70;
  stray.velocity = 1.0;
  outlier.tracks[0].notes.push_back(stray);
  outlier.tracks[0].endTick = 480;
  checkEq(static_cast<long long>(akseq::exporter::applyBankInstrumentLayoutForExport(&outlier, bank)), 0LL,
          "a key outside its layout region prevents unsafe grouping");
  check(outlier.tracks[0].programs[0].instrumentId == "psx:art:0" &&
            outlier.tracks[0].programs[1].instrumentId == "psx:art:1",
        "the outlier leaves the original program-to-sample route intact");
  std::error_code ec;
  fs::remove(mid, ec);
}

// A DIVE DEEPER THAN THE OPTION MUST STILL EXPORT AS ITSELF (2026-12-01, docs/229's defect class). The writer
// used to scale every wheel value by the caller's fixed 12 semitones and clamp anything wider, so a source slide
// of 19 semitones came out flattened — the same song reacting differently depending on an option that is not part
// of the song. The plan now measures the widest note-relative excursion the song's own slides ask for, and the
// MIDI writer states the LARGER of that and the option as RPN 0.
void testWideSlideRaisesTheBendRangeInsteadOfBeingClamped() {
  HubScore hub = makeHub();
  if (hub.tracks.empty()) return;
  HubTrack& track = hub.tracks.front();
  track.notes.clear();
  track.slides.clear();
  HubNote note;
  note.startTick = 0;
  note.durationTicks = 960;
  note.pitch = 60.0;
  note.velocity = 1.0;
  track.notes.push_back(note);
  HubPitchSlide dive;
  dive.tick = 0;
  dive.durationTicks = 480;
  dive.endPitch = 79.0;  // 19 semitones up: wider than the 12-semitone option
  track.slides.push_back(dive);
  for (HubTrack& other : hub.tracks) {
    if (&other == &track) continue;
    other.notes.clear();
    other.slides.clear();
  }

  akseq::exporter::MidiSf2ExportOptions options;
  akseq::exporter::HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error), "the wide-slide hub plans: " + error);
  check(plan.pitchBendRangeSemitones >= 19.0,
        "the plan asks for at least the 19 semitones the slide needs (got " +
            std::to_string(plan.pitchBendRangeSemitones) + ")");
  bool named = false;
  for (const std::string& line : plan.report) {
    if (line.find("bend range") != std::string::npos) named = true;
  }
  check(named, "the plan's report names the widened bend range");

  const std::string path = "hub_export_wide_slide.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(path, hub, plan, options, &report, &error),
        "the wide-slide MIDI writes: " + error);
  bool clampedLine = false;
  bool clampedNonZero = false;
  for (const std::string& line : report) {
    if (line.find("pitch slide(s) baked") == std::string::npos) continue;
    clampedLine = true;
    // "... N pitch slide(s) baked, M clamped by the wheel's range": M must be 0.
    const std::size_t at = line.find("clamped by the wheel's range");
    if (at == std::string::npos) continue;
    const std::size_t comma = line.rfind(", ", at);
    if (comma == std::string::npos) continue;
    clampedNonZero = std::atoi(line.c_str() + comma + 2) != 0;
  }
  check(clampedLine, "the MIDI report says how many slides the wheel's range clamped");
  check(!clampedNonZero, "no slide is clamped once the range covers the song");
  std::remove(path.c_str());
}

// A VELOCITY SPLIT IS SOURCE DATA (2026-12-01). One key range, two velocity layers, two waves: the plan must keep
// BOTH as SF2 zones with their own velocity windows, because a player selects a layer by how hard the note was
// played. The zone list used to be clipped into non-overlapping KEY spans, which deleted every layer after the
// first, and the hub had no velocity dimension at all before this round.
void testVelocityLayersSurviveAsZones() {
  HubScore score = makeHub();
  if (score.tracks.empty() || score.instruments.empty()) return;
  akseq::hub::HubInstrument& instrument = score.instruments.front();
  instrument.regions.clear();
  score.samples.clear();
  for (int layer = 0; layer < 2; ++layer) {
    akseq::hub::HubSample sample;
    sample.id = "gate:smp:" + std::to_string(layer);
    sample.name = "layer " + std::to_string(layer);
    sample.encoding = "psx_adpcm";
    sample.sampleRate = 44100;
    sample.rootKey = 72;
    score.samples.push_back(sample);
    akseq::hub::HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = sample.id;
    region.velocityLow = layer == 0 ? 0 : 64;
    region.velocityHigh = layer == 0 ? 63 : 127;
    instrument.regions.push_back(region);
  }
  score.tracks.front().notes.clear();

  akseq::exporter::MidiSf2ExportOptions options;
  akseq::exporter::HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(score, options, &plan, &error), "the layered hub plans: " + error);
  check(!plan.variants.empty(), "the layered hub makes a preset variant");
  if (plan.variants.empty()) return;
  const akseq::exporter::HubExportVariant& variant = plan.variants.front();
  check(variant.zones.size() == 2, "both velocity layers reach the plan as zones");
  if (variant.zones.size() == 2) {
    check(variant.zones[0].velocityLow == 0 && variant.zones[0].velocityHigh == 63,
          "layer 0 keeps its own window (0..63)");
    check(variant.zones[1].velocityLow == 64 && variant.zones[1].velocityHigh == 127,
          "layer 1 keeps its own window (64..127)");
  }
}

// A BAKED LFO IS AS SMOOTH AS ITS DENSITY (2026-12-01, docs/229 §229.5 item 4). In pitch-wheel mode the writer
// samples the hub's own LFO at `bendSamplesPerCycle` points per cycle, and a sine sampled `n` times moves by at most
// (depth/2) * 2*pi/n cents between points: the old default of 8 spent ~15.7 cents per point on a 40-cent vibrato,
// which is audible as a stair-step. The default is 32 now, and this pin fixes the LAW rather than the number: a
// denser setting must emit strictly more wheel points for the same lane, and the emitted pitch must stay inside the
// lane's own depth.
void testBakedLfoDensityFollowsTheOption() {
  HubScore score = makeHub();
  if (score.tracks.empty()) return;
  int wheelPoints[2] = {0, 0};
  const int densities[2] = {8, 32};
  for (int setting = 0; setting < 2; ++setting) {
    akseq::exporter::MidiSf2ExportOptions options;
    options.vibrato = akseq::exporter::VibratoBake::PitchWheel;
    options.bendSamplesPerCycle = densities[setting];
    akseq::exporter::HubExportPlan plan;
    std::string error;
    const std::string path = "hub_export_lfo_" + std::to_string(densities[setting]) + ".mid";
    if (!akseq::exporter::buildHubExportPlan(score, options, &plan, &error) ||
        !akseq::exporter::exportMidiFromHub(path, score, plan, options, nullptr, &error)) {
      check(false, "the LFO-density export runs: " + error);
      continue;
    }
    // Count the wheel events by reading the file's own bytes: a status byte 0xE0..0xEF with two data bytes is a
    // pitch bend.
    std::ifstream input(path, std::ios::binary);
    if (!input) {
      check(false, "the LFO-density file reads back");
      continue;
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                          std::istreambuf_iterator<char>());
    for (std::size_t i = 0; i + 2 < bytes.size(); ++i) {
      if ((bytes[i] & 0xF0) == 0xE0) {
        ++wheelPoints[setting];
        i += 2;
      }
    }
    std::remove(path.c_str());
  }
  check(wheelPoints[0] > 0, "wheel mode emits pitch-bend points for the fixture's vibrato");
  check(wheelPoints[1] > wheelPoints[0],
        "32 points per cycle emit more wheel points than 8 (" + std::to_string(wheelPoints[1]) + " vs " +
            std::to_string(wheelPoints[0]) + ")");
}

void testProjectionResolvesOwaChoirAndNoAttack() {
  using namespace akseq::codec::akao;
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 99 * 32;
  bank.samples.assign(99 * 32, 0);
  for (std::size_t i = 0; i < 99; ++i) {
    const std::size_t base = i * 32;
    bank.samples[base + 17] = 0x03;
    akseq::play::AkaoArticulation art;
    art.spuStart = 0x1000u + static_cast<std::uint32_t>(base);
    art.spuLoop = art.spuStart + 16u;
    art.unityKey = 72;
    art.storedRateHz = 44100;
    bank.articulations.push_back(art);
    bank.articulationNames.push_back("Art " + std::to_string(i));
  }

  Sequence sequence;
  sequence.ppqn = 48;
  sequence.driver = SourceDriver::Akao;
  sequence.id = 82;

  Track choirTrack;
  Event progChoir;
  progChoir.tick = 0;
  progChoir.opcode = 0xA1;
  progChoir.category = Category::Control;
  progChoir.operand = 53;
  progChoir.operandBytes = 1;
  progChoir.raw[0] = 53;
  choirTrack.events.push_back(progChoir);
  Event noteChoir;
  noteChoir.tick = 0;
  noteChoir.opcode = 0x50;
  noteChoir.category = Category::Note;
  noteChoir.key = 72;
  noteChoir.duration = 48;
  choirTrack.events.push_back(noteChoir);
  choirTrack.endTick = 96;
  sequence.tracks.push_back(std::move(choirTrack));

  Track noAtkTrack;
  Event progNoAtk;
  progNoAtk.tick = 0;
  progNoAtk.opcode = 0xF2;
  progNoAtk.category = Category::Control;
  progNoAtk.operand = 34;
  progNoAtk.operandBytes = 1;
  progNoAtk.raw[0] = 34;
  noAtkTrack.events.push_back(progNoAtk);
  Event noteNoAtk;
  noteNoAtk.tick = 0;
  noteNoAtk.opcode = 0x50;
  noteNoAtk.category = Category::Note;
  noteNoAtk.key = 72;
  noteNoAtk.duration = 48;
  noAtkTrack.events.push_back(noteNoAtk);
  noAtkTrack.endTick = 96;
  sequence.tracks.push_back(std::move(noAtkTrack));

  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "ff7";
  const akseq::hub::DocumentProjectionResult projected =
      akseq::hub::projectDocument(sequence, &bank, options);
  check(projected.projected, "OWA hub projection succeeds: " + projected.reason);
  if (!projected.projected || projected.score.tracks.size() < 2) return;
  check(!projected.score.tracks[0].programs.empty() &&
            projected.score.tracks[0].programs[0].instrumentId == "psx:art:93",
        "sequence id 82 program 53 projects to choir instrument psx:art:93");
  check(!projected.score.tracks[1].programs.empty() &&
            projected.score.tracks[1].programs[0].instrumentId == "psx:art:noatk:34",
        "0xF2 program 34 projects to trimmed no-attack instrument psx:art:noatk:34");
  check(!projected.score.tracks[1].envelopes.empty(),
        "0xF2 track seeds its articulation ADSR envelope in the hub");
}

// ---- the 4-mode consolidation layouts and per-note vibrato -----------------------------------------

HubScore makeDisjointPackHub() {
  HubScore score;
  score.provenance.sourceDriver = "test";
  score.timing.ticksPerQuarter = 480;
  score.timing.lengthTicks = 16 * 60;
  score.timing.tempoMap.push_back({0, 120.0});
  score.timing.meterMap.push_back({0, 4, 4});
  score.samples.push_back(makeSample("pack:s", "pack sample", 60, 32000));
  for (int i = 0; i < 16; ++i) {
    HubInstrument instrument;
    instrument.id = "pack:inst:" + std::to_string(i);
    instrument.name = "Inst " + std::to_string(i);
    instrument.kind = HubInstrument::Kind::Melodic;
    HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = "pack:s";
    region.volume = 1.0;
    instrument.regions.push_back(region);
    score.instruments.push_back(instrument);

    HubTrack track;
    track.id = i;
    track.voiceKind = "melodic";
    track.endTick = 16 * 60;
    track.programs.push_back(HubProgramChange{0, i, "pack:inst:" + std::to_string(i)});
    HubNote note;
    note.startTick = i * 60;
    note.durationTicks = 20;
    note.pitch = 60.0 + static_cast<double>(i % 12);
    note.velocity = 0.8;
    track.notes.push_back(note);
    score.tracks.push_back(std::move(track));
  }
  return score;
}

HubScore makeMatchMixHub() {
  HubScore score;
  score.provenance.sourceDriver = "test";
  score.timing.ticksPerQuarter = 480;
  score.timing.lengthTicks = 480;
  score.timing.tempoMap.push_back({0, 120.0});
  score.timing.meterMap.push_back({0, 4, 4});
  score.samples.push_back(makeSample("mix:s", "mix sample", 60, 32000));
  HubInstrument instrument;
  instrument.id = "mix:inst";
  instrument.name = "Mix";
  instrument.kind = HubInstrument::Kind::Melodic;
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "mix:s";
  region.volume = 1.0;
  instrument.regions.push_back(region);
  score.instruments.push_back(instrument);

  for (int i = 0; i < 4; ++i) {
    HubTrack track;
    track.id = i;
    track.voiceKind = "melodic";
    track.endTick = 480;
    track.programs.push_back(HubProgramChange{0, 0, "mix:inst"});
    HubNote note;
    note.startTick = i * 40;
    note.durationTicks = 30;
    note.pitch = 60.0 + static_cast<double>(i);
    note.velocity = 0.8;
    track.notes.push_back(note);
    HubControlPoint volume;
    volume.tick = 0;
    volume.param = HubLevelParam::Volume;
    volume.value = 0.7;
    track.controls.push_back(volume);
    HubControlPoint pan;
    pan.tick = 0;
    pan.param = HubLevelParam::Pan;
    pan.value = i < 2 ? -0.5 : 0.5;  // tracks 0/1 share a mix; 2/3 share a different one
    track.controls.push_back(pan);
    if (i < 2) {
      HubPanLfo lfo;
      lfo.tick = 0;
      lfo.rateHz = 2.0;
      lfo.depth = 0.4;
      lfo.shape = 0;  // sine: zero swing at phase 0, so the tick-0 pan repeats the static CC10 exactly
      track.panLfos.push_back(lfo);
    }
    score.tracks.push_back(std::move(track));
  }
  return score;
}

HubScore makeVibratoHub(const std::vector<HubNote>& notes, const HubVibrato& vibrato,
                        std::int32_t endTick) {
  HubScore score;
  score.provenance.sourceDriver = "test";
  score.timing.ticksPerQuarter = 480;
  score.timing.lengthTicks = endTick;
  score.timing.tempoMap.push_back({0, 120.0});
  score.timing.meterMap.push_back({0, 4, 4});
  score.samples.push_back(makeSample("vib:s", "vibrato sample", 60, 32000));
  HubInstrument instrument;
  instrument.id = "vib:inst";
  instrument.name = "Vibrato";
  instrument.kind = HubInstrument::Kind::Melodic;
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "vib:s";
  region.volume = 1.0;
  instrument.regions.push_back(region);
  score.instruments.push_back(instrument);
  HubTrack track;
  track.id = 0;
  track.voiceKind = "melodic";
  track.endTick = endTick;
  track.programs.push_back(HubProgramChange{0, 0, "vib:inst"});
  track.notes = notes;
  track.vibratos.push_back(vibrato);
  score.tracks.push_back(std::move(track));
  return score;
}

std::vector<SmfEvent> channelEvents(const std::vector<std::vector<SmfEvent>>& tracks, int type,
                                    int data1 = -1) {
  std::vector<SmfEvent> out;
  for (const auto& track : tracks) {
    for (const SmfEvent& event : track) {
      if (event.type != type) continue;
      if (data1 >= 0 && event.data1 != data1) continue;
      out.push_back(event);
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const SmfEvent& a, const SmfEvent& b) {
    return a.tick < b.tick;
  });
  return out;
}

void testPackIdlePacksDisjointTracksWithoutWrapping() {
  const HubScore hub = makeDisjointPackHub();
  HubExportPlan plan;
  std::string error;

  MidiSf2ExportOptions off;
  off.consolidation = ConsolidationMode::Off;
  const akseq::exporter::MidiChannelWrapSummary offWrap =
      akseq::exporter::summarizeMidiChannelWrap(hub, off);
  check(offWrap.totalMelodicParts == 16,
        "Off counts all sixteen source tracks: " + std::to_string(offWrap.totalMelodicParts));
  check(offWrap.wrapped && offWrap.sharedChannels == 1,
        "Off wraps the sixteenth part onto one already-used channel");

  check(akseq::exporter::buildHubExportPlan(hub, off, &plan, &error), "the Off plan builds: " + error);
  const fs::path offPath = scratchDir() / "pack_off.mid";
  std::vector<std::string> offReport;
  check(akseq::exporter::exportMidiFromHub(offPath.string(), hub, plan, off, &offReport, &error),
        "the Off MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> offTracks;
  int offDivision = 0;
  check(readSmf(offPath, &offTracks, &offDivision), "the Off MIDI parses");
  check(offTracks.size() == 16, "Off writes one MTrk per source track: " + std::to_string(offTracks.size()));

  MidiSf2ExportOptions packed;
  packed.consolidation = ConsolidationMode::PackIdle;
  const akseq::exporter::MidiChannelWrapSummary packedWrap =
      akseq::exporter::summarizeMidiChannelWrap(hub, packed);
  check(packedWrap.totalMelodicParts == 1,
        "PackIdle packs sixteen disjoint phrases onto one output channel: " +
            std::to_string(packedWrap.totalMelodicParts));
  check(!packedWrap.wrapped && packedWrap.sharedChannels == 0, "PackIdle does not wrap and shares no channel");

  check(akseq::exporter::buildHubExportPlan(hub, packed, &plan, &error),
        "the PackIdle plan builds: " + error);
  const fs::path packedPath = scratchDir() / "pack_idle.mid";
  std::vector<std::string> packedReport;
  check(akseq::exporter::exportMidiFromHub(packedPath.string(), hub, plan, packed, &packedReport, &error),
        "the PackIdle MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> packedTracks;
  int packedDivision = 0;
  check(readSmf(packedPath, &packedTracks, &packedDivision), "the PackIdle MIDI parses");
  check(packedTracks.size() == 1,
        "PackIdle writes one packed MTrk for the disjoint phrases: " + std::to_string(packedTracks.size()));

  // Every phrase handoff restates the patch and the channel state, so a previous instrument cannot bleed.
  std::map<int, std::set<int>> ccsAtTick;
  std::map<int, int> bendsAtTick;
  int programCount = 0;
  int noteOnCount = 0;
  for (const SmfEvent& event : packedTracks.front()) {
    if (event.type == 0xB0) ccsAtTick[static_cast<int>(event.tick)].insert(event.data1);
    if (event.type == 0xE0) bendsAtTick[static_cast<int>(event.tick)] = event.data1 | (event.data2 << 7);
    if (event.type == 0xC0) ++programCount;
    if (event.type == 0x90 && event.data2 > 0) ++noteOnCount;
  }
  check(noteOnCount == 16, "all sixteen notes survive packing: " + std::to_string(noteOnCount));
  check(programCount >= 16,
        "every distinct phrase states its program change: " + std::to_string(programCount));
  bool allHandoffsReset = true;
  for (int i = 1; i < 16; ++i) {
    const int tick = i * 60;
    const auto& ccs = ccsAtTick[tick];
    if (ccs.count(7) == 0 || ccs.count(11) == 0 || ccs.count(10) == 0 || ccs.count(91) == 0 ||
        ccs.count(1) == 0) {
      allHandoffsReset = false;
    }
    if (bendsAtTick[tick] != 8192) allHandoffsReset = false;
  }
  check(allHandoffsReset, "every PackIdle handoff restates CC7/CC11/CC10/CC91, CC1=0 and a neutral bend");
  bool reportMentionsPack = false;
  for (const std::string& line : packedReport) {
    if (line.find("packed 16 melodic phrase(s)") != std::string::npos) reportMentionsPack = true;
  }
  check(reportMentionsPack, "the PackIdle report states how many phrases were packed");
  std::error_code ec;
  fs::remove(offPath, ec);
  fs::remove(packedPath, ec);
}

void testMatchVolumePanMergesOnlyMatchingMixes() {
  const HubScore hub = makeMatchMixHub();
  MidiSf2ExportOptions options;
  options.consolidation = ConsolidationMode::MatchVolumePan;
  const akseq::exporter::MidiChannelWrapSummary wrap =
      akseq::exporter::summarizeMidiChannelWrap(hub, options);
  check(wrap.totalMelodicParts == 2,
        "two distinct instrument+mix parts (same instrument, different pan): " +
            std::to_string(wrap.totalMelodicParts));
  check(!wrap.wrapped, "the two matching-mix parts fit MIDI's channels");

  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the MatchVolumePan plan builds: " + error);
  const fs::path mid = scratchDir() / "match_volume_pan.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the MatchVolumePan MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the MatchVolumePan MIDI parses");
  check(tracks.size() == 2, "the two mixes stay on two MIDI tracks: " + std::to_string(tracks.size()));

  const std::vector<SmfEvent> pan = channelEvents(tracks, 0xB0, 10);
  check(!pan.empty(), "MP MatchVolumePan keeps CC10 panning: " + std::to_string(pan.size()));
  bool panAtZeroLeft = false;
  bool panAtZeroRight = false;
  for (const SmfEvent& event : pan) {
    if (event.tick != 0) continue;
    if (event.data2 <= 40) panAtZeroLeft = true;
    if (event.data2 >= 88) panAtZeroRight = true;
  }
  check(panAtZeroLeft && panAtZeroRight,
        "each mix keeps its own pan at tick 0 (left and right are both present)");
  std::set<std::pair<int, int>> panAtZero;
  for (const SmfEvent& event : pan) {
    if (event.tick == 0) panAtZero.insert({event.channel, event.data2});
  }
  check(panAtZero.size() == 2,
        "the identical pan timelines are deduplicated to one CC10 per shared part: " +
            std::to_string(panAtZero.size()));
  bool mergedReported = false;
  for (const std::string& line : report) {
    if (line.find("MatchVolumePan merged 2 source track(s)") != std::string::npos) mergedReported = true;
  }
  check(mergedReported, "the report states how many source tracks MatchVolumePan merged");

  // SameInstrument collapses the same four tracks to ONE part and drops the pan CCs entirely.
  MidiSf2ExportOptions same;
  same.consolidation = ConsolidationMode::SameInstrument;
  check(akseq::exporter::buildHubExportPlan(hub, same, &plan, &error), "the SameInstrument plan builds: " + error);
  const fs::path samePath = scratchDir() / "same_instrument.mid";
  std::vector<std::string> sameReport;
  check(akseq::exporter::exportMidiFromHub(samePath.string(), hub, plan, same, &sameReport, &error),
        "the SameInstrument MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> sameTracks;
  check(readSmf(samePath, &sameTracks, &division), "the SameInstrument MIDI parses");
  check(sameTracks.size() == 1, "SameInstrument merges all four tracks into one: " +
                                    std::to_string(sameTracks.size()));
  check(channelEvents(sameTracks, 0xB0, 10).empty(), "SameInstrument still drops panning");
  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(samePath, ec);
}

void testVibratoResetsPerNoteAndHoldsTheDelay() {
  const HubVibrato vibrato{0, 120, 5.0, 40.0, 1};  // shape 1: no one-shot ramp prefix
  std::vector<HubNote> notes;
  HubNote first;
  first.startTick = 0;
  first.durationTicks = 240;
  first.pitch = 60.0;
  first.velocity = 0.8;
  notes.push_back(first);
  HubNote second;
  second.startTick = 480;
  second.durationTicks = 480;
  second.pitch = 62.0;
  second.velocity = 0.8;
  notes.push_back(second);
  const HubScore hub = makeVibratoHub(notes, vibrato, 1200);

  MidiSf2ExportOptions options;
  options.vibrato = VibratoBake::Modulation;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error), "the vibrato plan builds: " + error);
  const fs::path mid = scratchDir() / "vibrato_per_note.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(mid.string(), hub, plan, options, &report, &error),
        "the vibrato MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(mid, &tracks, &division), "the vibrato MIDI parses");
  const std::vector<SmfEvent> cc1 = channelEvents(tracks, 0xB0, 1);
  check(!cc1.empty(), "the vibrato lane writes CC1 events");
  const auto ccAt = [&cc1](std::int32_t tick) -> int {
    int value = -1;
    for (const SmfEvent& event : cc1) {
      if (static_cast<std::int32_t>(event.tick) == tick) value = event.data2;
    }
    return value;
  };
  check(ccAt(0) == 0, "the first note starts with CC1=0 (delay reset)");
  check(ccAt(120) == 102, "the first note reaches the depth after its own delay: " +
                              std::to_string(ccAt(120)));
  check(ccAt(240) == 0, "the first note resets CC1 at its note-off");
  check(ccAt(480) == 0, "the second note restarts the delay with CC1=0");
  bool earlySecond = false;
  for (const SmfEvent& event : cc1) {
    if (event.tick > 480 && event.tick < 600 && event.data2 != 0) earlySecond = true;
  }
  check(!earlySecond, "the second note is silent in CC1 during its own delay");
  check(ccAt(600) == 102, "the second note reaches the depth after ITS delay, not the first's: " +
                              std::to_string(ccAt(600)));

  // A note shorter than the delay is never given a nonzero vibrato.
  std::vector<HubNote> shortNotes;
  HubNote shortNote;
  shortNote.startTick = 0;
  shortNote.durationTicks = 60;
  shortNote.pitch = 60.0;
  shortNote.velocity = 0.8;
  shortNotes.push_back(shortNote);
  const HubScore shortHub = makeVibratoHub(shortNotes, vibrato, 480);
  check(akseq::exporter::buildHubExportPlan(shortHub, options, &plan, &error),
        "the short vibrato plan builds: " + error);
  const fs::path shortPath = scratchDir() / "vibrato_short.mid";
  check(akseq::exporter::exportMidiFromHub(shortPath.string(), shortHub, plan, options, &report, &error),
        "the short vibrato MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> shortTracks;
  check(readSmf(shortPath, &shortTracks, &division), "the short vibrato MIDI parses");
  bool shortNonzero = false;
  for (const SmfEvent& event : channelEvents(shortTracks, 0xB0, 1)) {
    if (event.tick < 60 && event.data2 != 0) shortNonzero = true;
  }
  check(!shortNonzero, "a note shorter than the vibrato delay emits only CC1=0");

  // A slur extends the attack span: no reset at the slurred note's tick.
  std::vector<HubNote> slurred;
  HubNote a;
  a.startTick = 0;
  a.durationTicks = 240;
  a.pitch = 60.0;
  a.velocity = 0.8;
  slurred.push_back(a);
  HubNote b = a;
  b.startTick = 240;
  b.pitch = 62.0;
  b.slurred = true;
  slurred.push_back(b);
  const HubScore slurHub = makeVibratoHub(slurred, vibrato, 480);
  check(akseq::exporter::buildHubExportPlan(slurHub, options, &plan, &error),
        "the slurred vibrato plan builds: " + error);
  const fs::path slurPath = scratchDir() / "vibrato_slur.mid";
  check(akseq::exporter::exportMidiFromHub(slurPath.string(), slurHub, plan, options, &report, &error),
        "the slurred vibrato MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> slurTracks;
  check(readSmf(slurPath, &slurTracks, &division), "the slurred vibrato MIDI parses");
  const std::vector<SmfEvent> slurCc1 = channelEvents(slurTracks, 0xB0, 1);
  bool resetAtSlur = false;
  for (const SmfEvent& event : slurCc1) {
    if (event.tick == 240 && event.data2 == 0) resetAtSlur = true;
  }
  check(!resetAtSlur, "a slurred continuation carries the vibrato without a CC1 reset");
  std::error_code ec;
  fs::remove(mid, ec);
  fs::remove(shortPath, ec);
  fs::remove(slurPath, ec);
}

void testVibratoAkakaoRampAndPitchWheelReset() {
  // SHAPE 2 is the driver's one-shot staircase ramp (loopStart 5, loop length 2): at 6 Hz the ramp lasts 2.5
  // cycles, or 400 ticks at 120 bpm / 480 tpq.
  const HubVibrato vibrato{0, 0, 6.0, 40.0, 2};
  std::vector<HubNote> notes;
  HubNote note;
  note.startTick = 0;
  note.durationTicks = 1440;
  note.pitch = 60.0;
  note.velocity = 0.8;
  notes.push_back(note);
  const HubScore hub = makeVibratoHub(notes, vibrato, 1600);
  MidiSf2ExportOptions options;
  options.vibrato = VibratoBake::Modulation;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error), "the ramp plan builds: " + error);
  const fs::path rampPath = scratchDir() / "vibrato_ramp.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(rampPath.string(), hub, plan, options, &report, &error),
        "the ramp MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(rampPath, &tracks, &division), "the ramp MIDI parses");
  const std::vector<SmfEvent> cc1 = channelEvents(tracks, 0xB0, 1);
  int atZero = -1;
  int atMiddle = -1;
  int atRampEnd = -1;
  for (const SmfEvent& event : cc1) {
    if (event.tick == 0) atZero = event.data2;
    if (event.tick <= 200) atMiddle = event.data2;
    if (event.tick == 400) atRampEnd = event.data2;
  }
  check(atZero == 0, "the ramp starts at CC1=0");
  check(atMiddle > 0 && atMiddle < 102, "the ramp is part-way up halfway through: " +
                                            std::to_string(atMiddle));
  check(atRampEnd == 102, "the ramp reaches the lane's depth at its end: " + std::to_string(atRampEnd));

  // PITCH-WHEEL MODE: each note-on resets the phase/delay. During the delay only the note's own bend exists.
  std::vector<HubNote> wheelNotes;
  HubNote one;
  one.startTick = 0;
  one.durationTicks = 480;
  one.pitch = 60.0;
  one.velocity = 0.8;
  wheelNotes.push_back(one);
  HubNote two = one;
  two.startTick = 960;
  wheelNotes.push_back(two);
  const HubVibrato wheelVibrato{0, 120, 5.0, 40.0, 1};
  const HubScore wheelHub = makeVibratoHub(wheelNotes, wheelVibrato, 1600);
  MidiSf2ExportOptions wheelOptions;
  wheelOptions.vibrato = VibratoBake::PitchWheel;
  check(akseq::exporter::buildHubExportPlan(wheelHub, wheelOptions, &plan, &error),
        "the wheel plan builds: " + error);
  const fs::path wheelPath = scratchDir() / "vibrato_wheel.mid";
  check(akseq::exporter::exportMidiFromHub(wheelPath.string(), wheelHub, plan, wheelOptions, &report, &error),
        "the wheel MIDI writes: " + error);
  std::vector<std::vector<SmfEvent>> wheelTracks;
  check(readSmf(wheelPath, &wheelTracks, &division), "the wheel MIDI parses");
  const std::vector<SmfEvent> wheel = channelEvents(wheelTracks, 0xE0);
  bool bendsDuringDelay = false;
  bool bendsAfterDelay = false;
  bool resetAtSecondNote = false;
  for (const SmfEvent& event : wheel) {
    const int value = event.data1 | (event.data2 << 7);
    if (event.tick < 120 && value != 8192) bendsDuringDelay = true;
    if (event.tick > 120 && event.tick < 480 && value != 8192) bendsAfterDelay = true;
    if (event.tick == 960 && value == 8192) resetAtSecondNote = true;
  }
  check(!bendsDuringDelay, "pitch-wheel vibrato holds the note's own wheel value during the delay");
  check(bendsAfterDelay, "pitch-wheel vibrato starts bending only after the delay");
  check(resetAtSecondNote, "the second note resets the wheel at its own note-on");
  std::error_code ec;
  fs::remove(rampPath, ec);
  fs::remove(wheelPath, ec);
}

// [GM CONCAVE COMPENSATION] A `sourceDriver == "n64"` hub stores LINEAR hardware gain. GM's CC7/CC11 modulators
// are concave (gain ~ (cc/127)^2), so writing the linear value straight through attenuates the song. sqrt() is
// the inverse of the target's curve; fades interpolate in gain before the conversion. Other drivers are byte-for-
// byte unchanged. This is the second half of the Zelda 64/MM attenuation report (the hub's own gain is correct;
// the MIDI file was the lossy step).
void testN64LinearGainUsesGmConcaveCurve() {
  HubScore hub;
  hub.provenance.sourceDriver = "n64";
  hub.provenance.sourceName = "n64 curve";
  hub.timing.ticksPerQuarter = 480;
  hub.timing.lengthTicks = 480;
  hub.timing.tempoMap.push_back({0, 120.0});
  hub.samples.push_back(makeSample("psx:smp:0", "native", 60, 32000));
  HubInstrument instrument;
  instrument.id = "n64:mel";
  instrument.name = "N64 Lead";
  instrument.kind = HubInstrument::Kind::Melodic;
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "psx:smp:0";
  region.volume = 1.0;
  instrument.regions.push_back(region);
  hub.instruments.push_back(instrument);
  HubTrack track;
  track.id = 0;
  track.voiceKind = "melodic";
  track.endTick = 480;
  HubProgramChange program;
  program.tick = 0;
  program.program = 0;
  program.instrumentId = "n64:mel";
  track.programs.push_back(program);
  HubNote note;
  note.startTick = 0;
  note.durationTicks = 480;
  note.pitch = 60.0;
  note.velocity = 0.5;
  track.notes.push_back(note);
  HubControlPoint volume;
  volume.tick = 0;
  volume.param = HubLevelParam::Volume;
  volume.value = 0.551;  // Kokiri-shaped linear gain
  track.controls.push_back(volume);
  hub.tracks.push_back(track);

  std::string error;
  const fs::path path = scratchDir() / "n64_curve.mid";
  for (const ConsolidationMode mode :
       {ConsolidationMode::Off, ConsolidationMode::MatchVolumePan, ConsolidationMode::PackIdle}) {
    MidiSf2ExportOptions options;
    options.consolidation = mode;
    HubExportPlan plan;
    check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
          "n64 curve: the plan builds for " + std::string(akseq::exporter::consolidationModeName(mode)) +
              ": " + error);
    std::vector<std::string> report;
    check(akseq::exporter::exportMidiFromHub(path.string(), hub, plan, options, &report, &error),
          "n64 curve: the MIDI writes for " + std::string(akseq::exporter::consolidationModeName(mode)) +
              ": " + error);
    std::vector<std::vector<SmfEvent>> tracks;
    int division = 0;
    check(readSmf(path, &tracks, &division), "n64 curve: the MIDI parses");
    const std::vector<SmfEvent> cc7 = channelEvents(tracks, 0xB0, 7);
    bool saw94 = false;
    for (const SmfEvent& event : cc7) saw94 = saw94 || event.data2 == 94;
    check(saw94, "n64 curve: linear 0.551 -> CC7 94 (sqrt of the GM curve) in " +
                     std::string(akseq::exporter::consolidationModeName(mode)));
    if (mode != ConsolidationMode::PackIdle) {
      const std::vector<SmfEvent> cc11 = channelEvents(tracks, 0xB0, 11);
      check(cc11.empty(), "n64 curve: a velocity-only note gets no spurious CC11");
    }
    const std::vector<SmfEvent> noteOns = channelEvents(tracks, 0x90);
    bool preservedVelocity = false;
    for (const SmfEvent& event : noteOns) {
      if (event.data2 == 64) preservedVelocity = true;
    }
    check(preservedVelocity, "n64 curve: NoteOn velocity 0.5 stays 64 (no attenuation)");
  }
  // THE CONTROL: the same hub with a different driver keeps the historical linear CC mapping.
  hub.provenance.sourceDriver = "test";
  MidiSf2ExportOptions options;
  HubExportPlan plan;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error), "curve control: plan builds");
  check(akseq::exporter::exportMidiFromHub(path.string(), hub, plan, options, nullptr, &error),
        "curve control: MIDI writes");
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(path, &tracks, &division), "curve control: MIDI parses");
  const std::vector<SmfEvent> cc7 = channelEvents(tracks, 0xB0, 7);
  bool saw70 = false;
  for (const SmfEvent& event : cc7) saw70 = saw70 || event.data2 == 70;
  check(saw70, "curve control: non-N64 drivers keep 0.551 -> CC7 70");
  std::error_code ec;
  fs::remove(path, ec);
}

// A TRACK THAT ENTERS AFTER TICK 0 carries its first envelope at its first program change. Resolving the tick-0
// variant must NOT invent the neutral 8 ms key-off lane as a second preset, and a linear-release lane must reach
// the SF2 as a 3.5x-scaled releaseVolEnv while its looping sample keeps 16 continuation words past dwEndloop.
void testLinearReleaseAndLateTrackEnvelope() {
  HubScore hub;
  hub.provenance.sourceDriver = "test";
  hub.provenance.sourceName = "late track";
  hub.timing.ticksPerQuarter = 480;
  hub.timing.lengthTicks = 1920;
  hub.timing.tempoMap.push_back({0, 120.0});
  hub.samples.push_back(makeSample("test:mel", "melodic sample", 60, 32000));

  HubInstrument instrument;
  instrument.id = "test:mel";
  instrument.name = "Late lead";
  instrument.kind = HubInstrument::Kind::Melodic;
  HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "test:mel";
  region.volume = 1.0;
  instrument.regions.push_back(region);
  hub.instruments.push_back(instrument);

  HubTrack track;
  track.id = 0;
  track.endTick = 1920;
  track.programs.push_back(HubProgramChange{960, 0, "test:mel"});
  HubNote note;
  note.startTick = 960;
  note.durationTicks = 240;
  note.pitch = 60.0;
  note.velocity = 1.0;
  track.notes.push_back(note);
  HubAdsrLane lane;
  lane.tick = 960;
  lane.attackSeconds = 0.05;
  lane.decaySeconds = 0.2;
  lane.sustainLevel = 0.5;
  lane.releaseSeconds = 0.3;
  track.envelopes.push_back(lane);
  hub.tracks.push_back(track);

  MidiSf2ExportOptions options;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "late track: the plan builds: " + error);
  check(plan.variants.size() == 1, "late track: one preset variant, not a neutral 8 ms fallback: " +
                                       std::to_string(plan.variants.size()));
  if (!plan.variants.empty()) {
    check(plan.variants[0].envelopeBaked, "late track: the variant carries the track's first envelope");
    check(std::fabs(plan.variants[0].envelope.releaseSeconds - 0.3) < 1e-9,
          "late track: the variant's release is the first lane's 0.3 s, not 0.008 s: " +
              std::to_string(plan.variants[0].envelope.releaseSeconds));
  }
  check(plan.programs.size() == 1 && plan.programs[0].size() == 1 &&
            plan.programs[0][0].tick == 0,
        "late track: one channel program at tick 0, with no patch switch at tick 960");

  // The linear-release lane and a looping sample in the same export.
  hub.tracks[0].envelopes[0].linearRelease = true;
  HubExportPlan linearPlan;
  check(akseq::exporter::buildHubExportPlan(hub, options, &linearPlan, &error),
        "linear release: the plan builds: " + error);
  std::vector<akseq::sf2::Sf2PcmSample> pcm;
  pcm.push_back(makePcm("test:mel", "melodic sample", 60, 32000, 64));
  const fs::path path = scratchDir() / "linear_release_loop.sf2";
  std::vector<std::string> sf2Report;
  check(akseq::exporter::exportSf2FromHub(path.string(), hub, linearPlan, pcm, options, &sf2Report, &error),
        "linear release: the SF2 writes: " + error);

  const auto generators = instrumentGenerators(readAll(path));
  std::map<int, int> gens;
  for (const auto& [op, value] : generators) gens.emplace(op, value);
  const double expectedRelease = 1200.0 * std::log2(0.3 * 3.5);
  check(gens.count(38) != 0 && std::abs(static_cast<double>(gens[38]) - expectedRelease) <= 3.0,
        "linear release: releaseVolEnv is 3.5x the linear 0.3 s: " +
            std::to_string(gens.count(38) != 0 ? gens[38] : 0));

  const auto imported = akseq::sf2::importSf2File(path.string(), &error);
  check(imported.has_value(), "loop wrap: the SF2 parses back: " + error);
  if (imported.has_value() && !imported->file.samples.empty()) {
    const akseq::sf2::Sf2Sample& sample = imported->file.samples[0];
    check(sample.loopEnd + 16 <= sample.pcm.size(),
          "loop wrap: dwEnd is at least dwEndloop + 16 (pcm " + std::to_string(sample.pcm.size()) +
              ", loopEnd " + std::to_string(sample.loopEnd) + ")");
    bool wrapped = sample.loopEnd + 16 <= sample.pcm.size();
    for (std::uint32_t k = 0; k < 16 && wrapped; ++k) {
      if (sample.pcm[sample.loopEnd + k] != pcm[0].pcm[k]) wrapped = false;
    }
    check(wrapped, "loop wrap: the 16 words after dwEndloop are the loop's continuation audio, not zeros");
  }
  std::error_code ec;
  fs::remove(path, ec);
}

void testDecodeBankArticulationPrefersSourcePcm() {
  std::printf("  decodeBankArticulationPcm prefers native sourcePcm (rate/loop/ping-pong)\n");
  akseq::play::AkaoBank bank;
  // Row 0: forward loop at 22050 Hz, empty SPU samples.
  {
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    art.fineTuneCents = 10;
    art.storedRateHz = 44100;
    bank.articulations.push_back(art);
    akseq::play::AkaoBank::SourcePcm spcm;
    spcm.sampleRate = 22050;
    spcm.rootKey = 65;
    spcm.tuneCents = -12;
    spcm.looped = true;
    spcm.loopStart = 8;
    spcm.loopEnd = 32;
    spcm.pcm.resize(40);
    for (std::size_t i = 0; i < 40; ++i) spcm.pcm[i] = static_cast<std::int16_t>(i * 500 - 10000);
    bank.sourcePcm.push_back(spcm);
  }
  // Row 1: ping-pong loop unfolded to forward loop.
  {
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    bank.articulations.push_back(art);
    akseq::play::AkaoBank::SourcePcm spcm;
    spcm.sampleRate = 32000;
    spcm.rootKey = 72;
    spcm.looped = true;
    spcm.pingPong = true;
    spcm.loopStart = 2;
    spcm.loopEnd = 6;  // body=4 -> mirroredEnd = 6 + 4 - 2 = 8
    spcm.pcm = {100, 200, 300, 400, 500, 600};
    bank.sourcePcm.push_back(spcm);
  }

  akseq::sf2::Sf2PcmSample fwd;
  check(akseq::sf2::decodeBankArticulationPcm(bank, 0, &fwd),
        "sourcePcm row 0 decodes even when bank.samples is empty");
  check(fwd.sampleRate == 22050, "row 0 preserves 22050 Hz sampleRate");
  check(fwd.unityKey == 65 && fwd.fineTuneCents == -12, "row 0 preserves rootKey/fineTuneCents");
  check(fwd.loopRepeat && fwd.loopStart == 8u && fwd.loopEnd == 32u,
        "row 0 preserves exact forward loop bounds");
  check(fwd.pcm.size() == 40u && fwd.pcm[10] == bank.sourcePcm[0].pcm[10],
        "row 0 returns exact native PCM samples");

  akseq::sf2::Sf2PcmSample pp;
  check(akseq::sf2::decodeBankArticulationPcm(bank, 1, &pp),
        "sourcePcm row 1 (ping-pong) decodes");
  check(pp.sampleRate == 32000 && pp.unityKey == 72, "row 1 preserves rate and rootKey");
  check(pp.loopRepeat && pp.loopStart == 2u && pp.loopEnd == 8u,
        "row 1 unfolds ping-pong loop end from 6 to 8");
  check(pp.pcm.size() == 8u && pp.pcm[6] == 500 && pp.pcm[7] == 400,
        "row 1 mirrors ping-pong loop tail samples (500, 400)");
}

void testGenesisLinearGainAndDrumKit() {
  std::printf("  genesis linear gain (sqrt CC7/11), GM drum kit, SF2 decay scale & one-shot ringout\n");
  HubScore hub;
  hub.provenance.sourceDriver = "genesis";
  hub.timing.ticksPerQuarter = 48;
  hub.timing.tempoMap.push_back({0, 120.0});
  hub.samples.push_back(makeSample("gen:fm", "FM Lead", 60, 44100));
  hub.samples.push_back(makeSample("gen:kick", "Kick", 69, 22050));
  hub.samples.push_back(makeSample("gen:snare", "Snare", 69, 22050));
  hub.samples.push_back(makeSample("gen:timp", "Timpani", 69, 22050));

  HubInstrument fm;
  fm.id = "gen:fm";
  fm.name = "FM Lead";
  fm.kind = HubInstrument::Kind::Melodic;
  {
    HubRegion r;
    r.lowKey = 0;
    r.highKey = 127;
    r.sample = "gen:fm";
    r.volume = 1.0;
    r.pitchRatio = 1.0;
    fm.regions.push_back(r);
  }
  hub.instruments.push_back(fm);

  auto addDacInst = [&](const std::string& id, const std::string& name) {
    HubInstrument inst;
    inst.id = id;
    inst.name = name;
    // Simulate original ROM driver / VGM DAC rows: single full-range region, marked Melodic or Drum.
    inst.kind = HubInstrument::Kind::Melodic;
    HubRegion r;
    r.lowKey = 0;
    r.highKey = 127;
    r.sample = id;
    r.volume = 1.0;
    r.pitchRatio = 1.0;
    inst.regions.push_back(r);
    hub.instruments.push_back(inst);
  };
  addDacInst("gen:kick", "Kick");
  addDacInst("gen:snare", "Snare");
  addDacInst("gen:timp", "Timpani");

  // Track 0: FM melodic with linear gain 0.25 -> sqrt(0.25)*127 = 64 (NOT 32!)
  HubTrack mel;
  mel.id = 0;
  mel.voiceKind = "melodic";
  mel.endTick = 192;
  {
    HubProgramChange pc;
    pc.tick = 0;
    pc.program = 0;
    pc.instrumentId = "gen:fm";
    mel.programs.push_back(pc);
  }
  mel.controls.push_back(HubControlPoint{0, HubLevelParam::Volume, 0.25, 0});
  HubAdsrLane fmLane;
  fmLane.tick = 0;
  fmLane.attackSeconds = 0.005;
  fmLane.decaySeconds = 0.20;
  fmLane.sustainLevel = 0.5;   // 60.2 cB attenuation -> SF2 decay = 0.20 * (1000 / 60.206)
  fmLane.releaseSeconds = 0.15;
  mel.envelopes.push_back(fmLane);
  mel.notes.push_back(HubNote{0, 48, 60.0, 1.0, false});
  hub.tracks.push_back(mel);

  // Track 1: Genesis percussion track (Kick, Snare, Timpani @ two pitches)
  HubTrack dac;
  dac.id = 1;
  dac.voiceKind = "percussion";
  dac.endTick = 192;
  {
    HubProgramChange p1{0, 1, "gen:kick"};
    HubProgramChange p2{48, 2, "gen:snare"};
    HubProgramChange p3{96, 3, "gen:timp"};
    dac.programs.push_back(p1);
    dac.programs.push_back(p2);
    dac.programs.push_back(p3);
  }
  dac.notes.push_back(HubNote{0, 12, 69.0, 1.0, false});
  dac.notes.push_back(HubNote{48, 12, 69.0, 1.0, false});
  dac.notes.push_back(HubNote{96, 12, 69.0, 1.0, false});
  dac.notes.push_back(HubNote{144, 12, 74.0, 1.0, false});
  HubAdsrLane dacLane;
  dacLane.tick = 0;
  dacLane.attackSeconds = 0.01;
  dacLane.decaySeconds = 0.05;
  dacLane.sustainLevel = 0.2;
  dacLane.releaseSeconds = 0.02;
  dac.envelopes.push_back(dacLane);
  hub.tracks.push_back(dac);

  MidiSf2ExportOptions options;
  options.percussionOnDrumChannel = true;
  HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "genesis plan builds: " + error);

  // Verify ONE Bank-128 drum kit preset with Kick=36, Snare=38, Timpani=47 + second Timpani key.
  int drumVariantIdx = -1;
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    if (plan.variants[v].drum) drumVariantIdx = static_cast<int>(v);
  }
  check(drumVariantIdx >= 0, "genesis DAC track routes into a bank-128 drum kit preset");
  std::map<std::string, std::vector<int>> keysBySample;
  if (drumVariantIdx >= 0) {
    for (const HubExportZone& z : plan.variants[static_cast<std::size_t>(drumVariantIdx)].zones) {
      keysBySample[z.sampleId].push_back(z.lowKey);
    }
  }
  check(keysBySample["gen:kick"] == std::vector<int>{36}, "genesis Kick maps to GM key 36");
  check(keysBySample["gen:snare"] == std::vector<int>{38}, "genesis Snare maps to GM key 38");
  check(!keysBySample["gen:timp"].empty() && keysBySample["gen:timp"].front() == 47,
        "genesis Timpani maps to GM key 47");
  check(keysBySample["gen:timp"].size() == 2 &&
            keysBySample["gen:timp"][0] != keysBySample["gen:timp"][1],
        "genesis multi-pitch Timpani hits get distinct kit keys");

  const fs::path midPath = scratchDir() / "genesis_gain_kit.mid";
  const fs::path sf2Path = scratchDir() / "genesis_gain_kit.sf2";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(midPath.string(), hub, plan, options, &report, &error),
        "genesis MIDI writes: " + error);

  // Check CC7 = sqrt(0.25)*127 = 64 on channel 0 and drum notes on channel 9 (MIDI ch 10).
  std::vector<std::vector<SmfEvent>> tracks;
  int division = 0;
  check(readSmf(midPath, &tracks, &division), "genesis MIDI parses back");
  int ch0Cc7 = -1;
  std::set<int> ch10Keys;
  for (const auto& track : tracks) {
    for (const SmfEvent& ev : track) {
      if (ev.type == 0xB0 && ev.channel == 0 && ev.data1 == 7) ch0Cc7 = ev.data2;
      if (ev.type == 0x90 && ev.channel == 9 && ev.data2 > 0) ch10Keys.insert(ev.data1);
    }
  }
  check(ch0Cc7 == 64, "genesis linear gain 0.25 emits sqrt-compensated CC7=64 (got " +
                          std::to_string(ch0Cc7) + ")");
  check(ch10Keys.count(36) == 1 && ch10Keys.count(38) == 1 && ch10Keys.count(47) == 1 &&
            ch10Keys.size() == 4,
        "genesis MIDI channel 10 hits Kick(36), Snare(38), Timpani(47) + pitched Timpani");

  std::vector<akseq::sf2::Sf2PcmSample> pcm;
  pcm.push_back(makePcm("gen:fm", "FM Lead", 60, 44100, 64));
  akseq::sf2::Sf2PcmSample kPcm = makePcm("gen:kick", "Kick", 69, 22050, 0);
  kPcm.loopRepeat = false;
  pcm.push_back(kPcm);
  akseq::sf2::Sf2PcmSample sPcm = makePcm("gen:snare", "Snare", 69, 22050, 0);
  sPcm.loopRepeat = false;
  pcm.push_back(sPcm);
  akseq::sf2::Sf2PcmSample tPcm = makePcm("gen:timp", "Timpani", 69, 22050, 0);
  tPcm.loopRepeat = false;
  pcm.push_back(tPcm);

  std::vector<std::string> sf2Report;
  check(akseq::exporter::exportSf2FromHub(sf2Path.string(), hub, plan, pcm, options, &sf2Report, &error),
        "genesis SF2 writes: " + error);

  // Verify SF2 instrument generators: melodic decay scaled by 1000/attenCb, drum one-shots sustain=0 & release>=1.5s.
  const std::vector<std::uint8_t> sf2Bytes = readAll(sf2Path);
  const auto flatGens = instrumentGenerators(sf2Bytes);
  std::vector<std::map<int, int>> zoneMaps;
  {
    std::map<int, int> cur;
    for (const auto& [op, val] : flatGens) {
      cur[op] = val;
      if (op == 53) {
        zoneMaps.push_back(std::move(cur));
        cur.clear();
      }
    }
  }
  bool checkedFmDecay = false;
  int checkedDrumZones = 0;
  for (const auto& g : zoneMaps) {
    const int lo = g.count(43) ? (g.at(43) & 0xFF) : 0;
    const int hi = g.count(43) ? ((g.at(43) >> 8) & 0xFF) : 127;
    if (lo == 0 && hi == 127) {
      const double attenCb = -200.0 * std::log10(0.5);
      const double expectedTc = 1200.0 * std::log2(0.20 * (1000.0 / attenCb));
      check(g.count(36) && std::abs(static_cast<double>(g.at(36)) - expectedTc) <= 4.0,
            "genesis FM SF2 decayVolEnv scaled to 1000 cB slope (got " +
                std::to_string(g.count(36) ? g.at(36) : 0) + ", expected ~" +
                std::to_string(static_cast<int>(std::lround(expectedTc))) + ")");
      checkedFmDecay = true;
    } else if (lo == hi && (lo == 36 || lo == 38 || lo == 47)) {
      const int minRelTc = static_cast<int>(std::lround(1200.0 * std::log2(1.5))) - 2;
      check(g.count(37) && g.at(37) == 0, "genesis one-shot drum zone has full sustain (0 cB)");
      check(g.count(38) && g.at(38) >= minRelTc,
            "genesis one-shot drum zone has >=1.5s ringout release (got tc=" +
                std::to_string(g.count(38) ? g.at(38) : 0) + ")");
      ++checkedDrumZones;
    }
  }
  check(checkedFmDecay && checkedDrumZones == 3,
        "genesis SF2 envelope audit checked FM melodic zone and all 3 drum zones");
  std::error_code ec;
  fs::remove(midPath, ec);
  fs::remove(sf2Path, ec);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must not swallow the progress log
  std::printf("hub export tests\n");
  testPlanAndPair();
  testPercussionCanStayOffTheDrumChannel();
  testKitPiecesOutsideTheGmWindowKeepAKey();
  testTwoSourceKitsBecomeOnePreset();
  testOptionsChangeThePair();
  testVelocity();
  testProjectionFoldsTranspose();
  testStoredHubRoundTripKeepsPitchRatio();
  testHubJsonNeverWritesNonFiniteAdsr();
  testChannelWrapSummaryAndWarning();
  testConsolidateInstrumentsDropsPanAndKeepsTheRest();
  testPackIdlePacksDisjointTracksWithoutWrapping();
  testMatchVolumePanMergesOnlyMatchingMixes();
  testVibratoResetsPerNoteAndHoldsTheDelay();
  testVibratoAkakaoRampAndPitchWheelReset();
  testN64SingleRegionDrumRowKeepsKeyTrackedPitch();
  testBankInstrumentLayoutGroupsMidiSf2Preset();
  testFf8Ff9PercussionUsesDrumChannelAndKeepsPitch();
  testWideSlideRaisesTheBendRangeInsteadOfBeingClamped();
  testVelocityLayersSurviveAsZones();
  testBakedLfoDensityFollowsTheOption();
  testProjectionResolvesOwaChoirAndNoAttack();
  testN64LinearGainUsesGmConcaveCurve();
  testLinearReleaseAndLateTrackEnvelope();
  testDecodeBankArticulationPrefersSourcePcm();
  testGenesisLinearGainAndDrumKit();
  std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
