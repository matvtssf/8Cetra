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
using akseq::exporter::HubExportNote;
using akseq::exporter::HubExportPlan;
using akseq::exporter::MidiSf2ExportOptions;
using akseq::exporter::VibratoBake;
using akseq::hub::HubAdsrLane;
using akseq::hub::HubControlPoint;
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
        if (event.metaType == 0x06 && event.metaText == "LOOP_START") loopStart = true;
        if (event.metaType == 0x06 && event.metaText == "LOOP_END") loopEnd = true;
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
  check(loopStart && loopEnd, "the loop point is marked with LOOP_START / LOOP_END");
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
  options.consolidateInstruments = true;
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
  options.consolidateInstruments = true;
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
  testFf8Ff9PercussionUsesDrumChannelAndKeepsPitch();
  testWideSlideRaisesTheBendRangeInsteadOfBeingClamped();
  testVelocityLayersSurviveAsZones();
  testBakedLfoDensityFollowsTheOption();
  testProjectionResolvesOwaChoirAndNoAttack();
  std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}

