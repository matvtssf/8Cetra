#include "akseq/export/instrument_export.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/sf2/sf2_import.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::exporter::InstrumentExportFormat;
using akseq::exporter::InstrumentExportOptions;

namespace {

int failures = 0;
void check(bool condition, const std::string& message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << "\n";
  ++failures;
}

std::string readText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::uint32_t u32At(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) | (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

std::vector<std::uint8_t> readHexAttribute(const std::string& text, const std::string& needle) {
  const std::size_t name = text.find(needle);
  if (name == std::string::npos) return {};
  const std::size_t data = text.find("data=\"", name);
  if (data == std::string::npos) return {};
  const std::size_t start = data + 6;
  const std::size_t end = text.find('"', start);
  const std::string hex = text.substr(start, end - start);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::vector<std::uint8_t> bytes;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    const int hi = nibble(hex[i]);
    const int lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) return {};
    bytes.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return bytes;
}

bool ba73Tag(const std::vector<std::uint8_t>& bytes, std::uint8_t tag, std::uint32_t* out) {
  if (bytes.size() < 0x2A0) return false;
  for (std::size_t i = 0; i < 128; ++i) {
    const std::uint8_t id = bytes[0x220 + i];
    if (id == 0) break;
    if (id == tag) {
      if (out != nullptr) *out = u32At(bytes, 0x20 + i * 4);
      return true;
    }
  }
  return false;
}

std::string rawDataAttribute(const std::string& text, const std::string& needle) {
  const std::size_t name = text.find(needle);
  if (name == std::string::npos) return {};
  const std::size_t data = text.find("data=\"", name);
  if (data == std::string::npos) return {};
  const std::size_t start = data + 6;
  const std::size_t end = text.find('"', start);
  return end == std::string::npos ? std::string() : text.substr(start, end - start);
}

std::vector<std::pair<int, int>> sf2Presets(const std::vector<std::uint8_t>& bytes) {
  std::vector<std::pair<int, int>> out;
  for (std::size_t i = 0; i + 8 <= bytes.size(); ++i) {
    if (bytes[i] != 'p' || bytes[i + 1] != 'h' || bytes[i + 2] != 'd' || bytes[i + 3] != 'r') continue;
    const std::uint32_t size = u32At(bytes, i + 4);
    const std::size_t records = size / 38;
    for (std::size_t r = 0; r + 1 < records; ++r) {
      const std::size_t at = i + 8 + r * 38;
      const int program = bytes[at + 20] | (bytes[at + 21] << 8);
      const int bank = bytes[at + 22] | (bytes[at + 23] << 8);
      out.emplace_back(bank, program);
    }
    break;
  }
  return out;
}

int countOccurrences(const std::string& text, const std::string& needle) {
  int count = 0;
  for (std::size_t at = 0; (at = text.find(needle, at)) != std::string::npos; at += needle.size()) ++count;
  return count;
}

std::string sfcParam(const std::string& xml, int id) {
  const std::string idNeedle = "id=\"" + std::to_string(id) + "\"";
  const std::size_t idAt = xml.find(idNeedle);
  if (idAt == std::string::npos) return {};
  const std::size_t valueAt = xml.find("value=\"", idAt);
  if (valueAt == std::string::npos) return {};
  const std::size_t start = valueAt + 7;
  return xml.substr(start, xml.find('"', start) - start);
}

akseq::config::InstrumentModel makeModel() {
  using namespace akseq::config;
  InstrumentModel model;
  model.samples.resize(2);
  for (int i = 0; i < 2; ++i) {
    model.samples[static_cast<std::size_t>(i)].id = i;
    model.samples[static_cast<std::size_t>(i)].name = i == 0 ? "Piano Wave" : "String Wave";
    model.samples[static_cast<std::size_t>(i)].unityKey = 60;
  }
  auto add = [&](int program, const char* name, int patch, int bank, InstrumentKind kind) {
    Instrument instrument;
    instrument.program = program;
    instrument.name = name;
    instrument.generalMidiPatch = patch;
    instrument.generalMidiBank = bank;
    instrument.kind = kind;
    instrument.samples = {0};
    model.instruments.push_back(instrument);
  };
  add(0, "Grand Piano", 40, 0, InstrumentKind::Melodic);
  add(1, "Warm Strings", 40, 0, InstrumentKind::Melodic);
  add(5, "Hard Lead", -1, 0, InstrumentKind::Melodic);
  add(8, "Kit", -1, 0, InstrumentKind::Drum);
  // The second sample is a different key-split region with its own envelope override and tuning.
  model.instruments[1].samples.clear();
  InstrumentRegion low;
  low.lowKey = 0;
  low.highKey = 59;
  low.sample = 0;
  low.pan = 32;
  low.coarseTune = -12;
  low.envelope = {5, 20, 4, 10};
  InstrumentRegion high;
  high.lowKey = 60;
  high.highKey = 127;
  high.sample = 1;
  high.pan = 96;
  high.fineTune = 17;
  high.envelope = {8, 16, 6, 20};
  model.instruments[1].regions = {low, high};
  return model;
}

akseq::play::AkaoBank makeBank() {
  using namespace akseq::play;
  AkaoBank bank;
  bank.articulations.resize(2);
  bank.sourcePcm.resize(2);
  for (int i = 0; i < 2; ++i) {
    auto& art = bank.articulations[static_cast<std::size_t>(i)];
    art.unityKey = 60;
    art.fineTuneCents = i == 0 ? 0 : -7;
    art.instrumentVibratoRateHz = i == 0 ? 6.0 : 5.5;
    art.instrumentVibratoDepthCents = i == 0 ? 40.0 : 80.0;
    art.instrumentVibratoDelaySeconds = i == 0 ? 0.050 : 0.100;
    art.adsrFields = {20, 9, 8, 34, 12, 0, 0, 0};
    auto& pcm = bank.sourcePcm[static_cast<std::size_t>(i)];
    pcm.sampleRate = 44100;
    pcm.rootKey = 60;
    pcm.tuneCents = 0;
    pcm.looped = true;
    pcm.loopStart = 4;
    pcm.loopEnd = 60;
    for (int frame = 0; frame < 64; ++frame) {
      const double phase = 2.0 * 3.14159265358979323846 * frame / 64.0;
      pcm.pcm.push_back(static_cast<std::int16_t>(std::lround(std::sin(phase + i) * 12000.0)));
    }
  }
  return bank;
}

}  // namespace

int main() {
  const auto model = makeModel();
  const auto bank = makeBank();
  const auto placements = akseq::exporter::instrumentGmPlacements(model);
  check(placements.size() == 4, "one placement per instrument");
  check(placements[0].bank == 0 && placements[0].program == 40 && placements[0].explicitMetadata,
        "saved GM bank/program is honoured");
  check(placements[1].bank == 1 && placements[1].program == 40 && placements[1].movedForDuplicate,
        "duplicate saved GM placement keeps its program and moves to a free bank");
  check(placements[2].bank == 0 && placements[2].program == 5 && !placements[2].explicitMetadata,
        "unassigned instrument keeps its program placement");
  check(placements[3].bank == 128 && placements[3].drum, "drums use the SF2 percussion bank");

  const fs::path base = fs::path(AKSEQ_SOURCE_DIR) / "scratch" / "instrument_export" / "gate_output";
  fs::create_directories(base);
  const std::string templatePath =
      (fs::path(AKSEQ_SOURCE_DIR) / "library" / "samples" / "chipsynth_sfc_template.fermatax").string();

  {
    InstrumentExportOptions options;
    options.format = InstrumentExportFormat::Sf2;
    const fs::path out = base / "bank.sf2";
    const auto result = akseq::exporter::exportInstruments(out.string(), model, &bank, options);
    check(result.ok, "whole-bank SF2 export succeeds: " + result.error);
    const std::string bytes = readText(out);
    check(bytes.rfind("RIFF", 0) == 0 && bytes.substr(8, 4) == "sfbk" && bytes.find("smpl") != std::string::npos,
          "SF2 has RIFF/sfbk, sample data and pdta");
    const auto presets = sf2Presets(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    const std::set<std::pair<int, int>> got(presets.begin(), presets.end());
    check(presets.size() == 4 && got.count({0, 40}) && got.count({1, 40}) && got.count({0, 5}) &&
              got.count({128, 0}),
          "SF2 preset table carries all four unique placements");
    check(bytes.find("vibLfoToPitch") == std::string::npos, "binary SF2 uses numeric generator ids");
    std::string parseError;
    const std::vector<std::uint8_t> sf2Bytes(bytes.begin(), bytes.end());
    const auto reparsed = akseq::sf2::parseSf2Bytes(sf2Bytes, &parseError);
    check(reparsed.has_value() && reparsed->file.presets.size() == 4 && reparsed->file.samples.size() == 2,
          "the repository's own strict SF2 reader accepts the bank: " + parseError);

    options.instrumentIndex = 0;
    const auto single = akseq::exporter::exportInstruments((base / "single.sf2").string(), model, &bank, options);
    check(single.ok, "individual SF2 export succeeds");
    const std::string one = readText(base / "single.sf2");
    check(sf2Presets(std::vector<std::uint8_t>(one.begin(), one.end())).size() == 1,
          "individual SF2 contains only the selected preset");
  }

  {
    InstrumentExportOptions options;
    options.format = InstrumentExportFormat::Sfz;
    const fs::path dir = base / "sfz-bank";
    const auto result = akseq::exporter::exportInstruments(dir.string(), model, &bank, options);
    check(result.ok, "bulk SFZ export succeeds: " + result.error);
    int sfz = 0;
    int wav = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
      if (entry.path().extension() == ".sfz") {
        ++sfz;
        const std::string text = readText(entry.path());
        check(text.find("<region>") != std::string::npos,
              "SFZ emits playable <region> blocks for Sforzando");
        check(text.find("<group>") == std::string::npos,
              "SFZ does not emit orphaned <group> blocks");
        check(text.find("pitchlfo_wave=") == std::string::npos,
              "SFZ does not emit invalid pitchlfo_wave opcode");
        check(text.find("loop_mode=loop_continuous") != std::string::npos &&
                  text.find("loop_start=4") != std::string::npos &&
                  text.find("loop_end=59") != std::string::npos,
              "looped SFZ regions include explicit loop_start and inclusive loop_end");
        check(text.find("ampeg_attack=") != std::string::npos && text.find("ampeg_sustain=") != std::string::npos,
              "SFZ carries the envelope lane");
      } else if (entry.is_directory() && entry.path().filename() == "samples") {
        for (const auto& sample : fs::directory_iterator(entry.path())) {
          if (sample.path().extension() == ".wav") {
            ++wav;
            const std::string w = readText(sample.path());
            std::vector<std::uint8_t> wb(w.begin(), w.end());
            check(w.rfind("RIFF", 0) == 0 && w.substr(8, 4) == "WAVE",
                  "SFZ sample is a valid RIFF WAVE");
            // Parse RIFF chunks and verify the 60-byte standard `smpl` chunk layout.
            bool foundSmpl = false;
            for (std::size_t pos = 12; pos + 8 <= wb.size();) {
              const std::string tag(reinterpret_cast<const char*>(wb.data() + pos), 4);
              const std::uint32_t sz = u32At(wb, pos + 4);
              if (tag == "smpl") {
                foundSmpl = true;
                check(sz == 60, "WAV smpl chunk is exactly 60 bytes (36 header + 24 loop)");
                if (sz == 60 && pos + 8 + sz <= wb.size()) {
                  const std::size_t p = pos + 8;
                  check(u32At(wb, p + 28) == 1, "WAV smpl cSampleLoops == 1");
                  check(u32At(wb, p + 32) == 0, "WAV smpl cbSamplerData == 0");
                  check(u32At(wb, p + 44) == 4, "WAV smpl dwStart == 4");
                  check(u32At(wb, p + 48) == 59, "WAV smpl dwEnd == 59 (inclusive)");
                  check(u32At(wb, p + 52) == 0, "WAV smpl dwFraction == 0");
                  check(u32At(wb, p + 56) == 0, "WAV smpl dwPlayCount == 0");
                }
              }
              pos += 8 + sz + (sz & 1U);
            }
            check(foundSmpl, "SFZ looped sample WAV includes a smpl chunk");
          }
        }
      }
    }
    check(sfz == 4, "bulk SFZ writes one file per instrument");
    check(wav == 2, "bulk SFZ writes shared sample assets once");
    const std::string strings = readText(base / "sfz-bank" / "040_001_001_Warm_Strings.sfz");
    check(strings.find("pitchlfo_freq=6") != std::string::npos &&
              strings.find("pitchlfo_depth=20") != std::string::npos &&
              strings.find("hikey=59") != std::string::npos && strings.find("hikey=127") != std::string::npos,
          "individual zones and oscillator are written into the SFZ");
    check(strings.find("moved to this free bank") != std::string::npos,
          "duplicate GM movement is disclosed in the SFZ");

    // Verify one-shot regions emit loop_mode=no_loop and fineTune > 100 folds into transpose.
    {
      auto edgeModel = model;
      edgeModel.instruments[0].fineTune = 135;
      auto edgeBank = bank;
      edgeBank.sourcePcm[0].looped = false;
      InstrumentExportOptions edgeOpts;
      edgeOpts.format = InstrumentExportFormat::Sfz;
      edgeOpts.instrumentIndex = 0;
      const fs::path edgeFile = base / "oneshot-edge.sfz";
      const auto edgeRes = akseq::exporter::exportInstruments(edgeFile.string(), edgeModel, &edgeBank, edgeOpts);
      check(edgeRes.ok, "one-shot + >100c fineTune SFZ export succeeds: " + edgeRes.error);
      const std::string edgeText = readText(edgeFile);
      check(edgeText.find("<region>") != std::string::npos, "edge SFZ emits <region>");
      check(edgeText.find("loop_mode=no_loop") != std::string::npos, "one-shot SFZ emits loop_mode=no_loop");
      check(edgeText.find("transpose=1") != std::string::npos && edgeText.find("tune=35") != std::string::npos,
            "SFZ folds fineTune > 100 cents into transpose + tune in [-100, 100]");
    }

    options.instrumentIndex = 1;
    const fs::path fn = base / "warm-strings.sfz";
    const auto single = akseq::exporter::exportInstruments(fn.string(), model, &bank, options);
    check(single.ok && fs::exists(fn) && fs::is_directory(base / "warm-strings.samples"),
          "individual SFZ has its own sample directory");
  }

  {
    InstrumentExportOptions options;
    options.format = InstrumentExportFormat::ChipsynthSfc;
    options.templatePath = templatePath;
    const fs::path dir = base / "sfc-bank";
    const auto result = akseq::exporter::exportInstruments(dir.string(), model, &bank, options);
    check(result.ok, "bulk chipsynth SFC export succeeds: " + result.error);
    int count = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
      if (entry.path().extension() != ".fermatax") continue;
      ++count;
      const std::string xml = readText(entry.path());
      check(xml.find("<!--AKSEQ_SFC_PARAMS-->") == std::string::npos &&
                xml.find("<!--AKSEQ_SFC_TARGETS-->") == std::string::npos &&
                xml.find("__AKSEQ_SFC_ROUTING__") == std::string::npos &&
                xml.find("__AKSEQ_SFC_CC_") == std::string::npos,
            "chipsynth template markers are replaced");
      check(countOccurrences(xml, "|BA73|") == 16, "chipsynth preset emits all 16 BA73 sample slots");
      check(countOccurrences(xml, "|575A|") == 15, "chipsynth preset emits all 15 575A wave slots");
      check(countOccurrences(xml, "|C665|") == 4, "chipsynth preset emits all 4 C665 curve slots");
      check(xml.find("|7E87|00") != std::string::npos && xml.find("|7E87|02") != std::string::npos,
            "chipsynth preset emits ARAM and sample-list metadata targets");
    }
    check(count == 4, "bulk chipsynth SFC writes one preset per instrument");

    const std::string piano = readText(dir / "000_Grand_Piano.fermatax");
    const std::string rawBa73 = rawDataAttribute(piano, "|BA73|00");
    check(!rawBa73.empty() &&
              std::none_of(rawBa73.begin(), rawBa73.end(), [](char c) { return c >= 'a' && c <= 'f'; }),
          "chipsynth BA73 hex payload is uppercase");
    const auto header = readHexAttribute(piano, "|BA73|00");
    std::uint32_t loopStart = 0, loopEnd = 0, c4Mode = 0, c4Rate = 0;
    std::uint32_t ar = 0, dr = 0, sl = 0, sr = 0;
    check(header.size() == 0x2A0 + 64 * 2 && u32At(header, 0) == 64 &&
              ba73Tag(header, 0x03, &loopStart) && loopStart == 4 &&
              ba73Tag(header, 0x04, &loopEnd) && loopEnd == 59 &&
              ba73Tag(header, 0xFA, &c4Mode) && c4Mode == 2 &&
              ba73Tag(header, 0xFC, &c4Rate) && c4Rate == 44100,
          "chipsynth BA73 TLV header carries frame count, loop tags 0x03/0x04, and custom C4 rate 0xFA/0xFC");
    check(piano.find("<CustomData htype=\"BA73\" version=\"0\" size=\"800\"") != std::string::npos,
          "small BA73 payload (< 32768 bytes) uses <CustomData>");
    check(piano.find("<Param id=\"0\"") == std::string::npos,
          "redundant Param id=0 is omitted alongside Main id=0");
    const auto lane = akseq::hub::hubEnvelopeFromPsxAdsr({20, 9, 8, 34, 12, 0, 0, 0});
    const auto sdsp = akseq::hub::sdspAdsrFromHubEnvelope(lane);
    const int expectedA = 15 - std::clamp(sdsp.ar, 0, 15);
    const int expectedD = 7 - std::clamp(sdsp.dr, 0, 7);
    const int expectedS = std::clamp(sdsp.sl, 0, 7);
    const int expectedD2 = 31 - std::clamp(sdsp.sr, 0, 31);
    check(ba73Tag(header, 0xF0, &ar) && ar == static_cast<std::uint32_t>(expectedA) &&
              ba73Tag(header, 0xF1, &dr) && dr == static_cast<std::uint32_t>(expectedD) &&
              ba73Tag(header, 0xF2, &sl) && sl == static_cast<std::uint32_t>(expectedS) &&
              ba73Tag(header, 0xF3, &sr) && sr == static_cast<std::uint32_t>(expectedD2),
          "chipsynth ADSR TLV tags (0xF0..0xF3) invert A/D/D2 from SNES rates and keep S");
    check(sfcParam(piano, 768) == std::to_string(expectedA) &&
              sfcParam(piano, 769) == std::to_string(expectedD) &&
              sfcParam(piano, 770) == std::to_string(expectedS) &&
              sfcParam(piano, 771) == std::to_string(expectedD2),
          "chipsynth channel ADSR params (768..771) match inverted A/D/D2 and kept S");
    check(piano.find("SOURCE=STEP3;DESTINATION=Voice Detune") != std::string::npos &&
              piano.find("|575A|03") != std::string::npos && piano.find("AMOUNT=0.2") != std::string::npos,
          "chipsynth hard-coded vibrato is baked into a step-sequencer pitch route");
    check(piano.find("SOURCE=STEP0;CONTROL=CC1") != std::string::npos &&
              piano.find("SOURCE=CC7;") == std::string::npos &&
              piano.find("SOURCE=CC11;") == std::string::npos &&
              sfcParam(piano, 1280) == "1",
          "default chipsynth SFC export keeps STEP0/CC1 and omits CC7/CC11 scale routes");
    check(sfcParam(piano, 773) == "0", "chipsynth channel 1 selects sample slot A");
    const double stepsPerSecond = (125.0 / 60.0) * std::stod(sfcParam(piano, 1336)) /
                                  std::stod(sfcParam(piano, 1335)) / 4.0 * std::stod(sfcParam(piano, 1334));
    check(std::abs(stepsPerSecond / std::stod(sfcParam(piano, 1333)) - 6.0) < 0.001 &&
              sfcParam(piano, 1339) == "50",
          "chipsynth LFO step rate and delay encode the source oscillator's Hz and seconds");

    options.instrumentIndex = 0;
    options.includeEnvelope = false;
    options.includeVibrato = false;
    const fs::path single = base / "piano.fermatax";
    const auto one = akseq::exporter::exportInstruments(single.string(), model, &bank, options);
    check(one.ok, "individual chipsynth SFC export succeeds: " + one.error);
    const std::string simple = readText(single);
    check(countOccurrences(simple, "|BA73|") == 16 &&
              countOccurrences(simple, "htype=\"BA73\" version=\"0\" size=\"0\"") == 15,
          "individual chipsynth SFC populates only its sample slot and leaves 15 empty slots");
    check(simple.find("id=\"768\"") == std::string::npos && simple.find("SOURCE=STEP3") == std::string::npos,
          "unchecked envelope and vibrato options are omitted");
    const auto simpleHdr = readHexAttribute(simple, "|BA73|00");
    std::uint32_t defA = 99, defD = 99, defS = 99, defD2 = 99;
    check(ba73Tag(simpleHdr, 0xF0, &defA) && defA == 0 &&
              ba73Tag(simpleHdr, 0xF1, &defD) && defD == 7 &&
              ba73Tag(simpleHdr, 0xF2, &defS) && defS == 7 &&
              ba73Tag(simpleHdr, 0xF3, &defD2) && defD2 == 31,
          "unchecked envelope writes neutral chipsynth ADSR defaults (A=0, D=7, S=7, D2=31)");

    // Opt-in full Poly-Timbral CC modulation matrix.
    {
      InstrumentExportOptions ccOpts;
      ccOpts.format = InstrumentExportFormat::ChipsynthSfc;
      ccOpts.templatePath = templatePath;
      ccOpts.instrumentIndex = 0;
      ccOpts.includeChipsynthCcMatrix = true;
      const fs::path ccOut = base / "piano_cc_matrix.fermatax";
      const auto ccRes = akseq::exporter::exportInstruments(ccOut.string(), model, &bank, ccOpts);
      check(ccRes.ok, "chipsynth SFC export with full CC matrix succeeds: " + ccRes.error);
      const std::string ccXml = readText(ccOut);
      check(ccXml.find("__AKSEQ_SFC_CC_") == std::string::npos &&
                ccXml.find("SOURCE=CC7;") != std::string::npos &&
                ccXml.find("SOURCE=CC11;") != std::string::npos &&
                ccXml.find("SOURCE=CC73;") != std::string::npos &&
                ccXml.find("SOURCE=CC91;") != std::string::npos &&
                ccXml.find("SOURCE=STEP1;") != std::string::npos &&
                ccXml.find("SOURCE=STEP2;") != std::string::npos &&
                sfcParam(ccXml, 1296) == "1" && sfcParam(ccXml, 1312) == "1",
            "opt-in CC matrix preserves CC7/CC11/CC73/CC91/STEP1/STEP2 routes and params");
    }

    // Large unlooped sample (>= 32768 bytes -> <CustomDataLarge>) and Echo param 777 (not 521).
    {
      auto largeModel = model;
      auto largeBank = bank;
      largeModel.instruments[0].samples.clear();
      akseq::config::InstrumentRegion echoRegion;
      echoRegion.lowKey = 0;
      echoRegion.highKey = 127;
      echoRegion.sample = 0;
      echoRegion.reverb = 1;
      largeModel.instruments[0].regions = {echoRegion};
      largeBank.sourcePcm[0].looped = false;
      largeBank.sourcePcm[0].pcm.assign(40000, 1234);
      InstrumentExportOptions largeOpts;
      largeOpts.format = InstrumentExportFormat::ChipsynthSfc;
      largeOpts.templatePath = templatePath;
      largeOpts.instrumentIndex = 0;
      const fs::path largeOut = base / "large_sample.fermatax";
      const auto largeRes = akseq::exporter::exportInstruments(largeOut.string(), largeModel, &largeBank, largeOpts);
      check(largeRes.ok, "large chipsynth SFC export succeeds: " + largeRes.error);
      const std::string largeXml = readText(largeOut);
      const std::size_t expectedSize = 0x2A0 + 40000 * 2;
      check(largeXml.find("<CustomDataLarge htype=\"BA73\" version=\"0\" size=\"" +
                          std::to_string(expectedSize) + "\"") != std::string::npos,
            "large BA73 payload (>= 32768 bytes) uses <CustomDataLarge>");
      check(largeXml.find("<CustomData htype=\"BA73\" version=\"0\" size=\"" +
                          std::to_string(expectedSize) + "\"") == std::string::npos,
            "large BA73 payload never uses <CustomData>");
      const auto largeHdr = readHexAttribute(largeXml, "|BA73|00");
      check(!ba73Tag(largeHdr, 0x03, nullptr) && !ba73Tag(largeHdr, 0x04, nullptr),
            "unlooped chipsynth sample omits loop tags 0x03/0x04");
      check(sfcParam(largeXml, 777) == "1" && sfcParam(largeXml, 521).empty(),
            "chipsynth Echo uses param 777, not 521");
      check(largeXml.find("ARAM: ") != std::string::npos &&
                largeXml.find("size=22500&#x0A;") != std::string::npos,
            "chipsynth 7E87 metadata reports BRR size and trailing LF");
    }

    // 1. Auto-discovery finds library/samples/chipsynth_sfc_template.fermatax with an empty templatePath.
    options.templatePath.clear();
    const fs::path autoOut = base / "piano_autodiscover.fermatax";
    const auto autoRes = akseq::exporter::exportInstruments(autoOut.string(), model, &bank, options);
    check(autoRes.ok && fs::is_regular_file(autoOut),
          "chipsynth SFC template auto-discovery succeeds: " + autoRes.error);

    // 2. UTF-8 non-ASCII output path succeeds and produces a valid preset.
    const fs::path unicodeOut = base / fs::path(u8"caf\u00e9_\u97f3\u8272.fermatax");
    const std::u8string unicodeU8 = unicodeOut.u8string();
    const std::string unicodeUtf8(reinterpret_cast<const char*>(unicodeU8.data()), unicodeU8.size());
    const auto unicodeRes = akseq::exporter::exportInstruments(unicodeUtf8, model, &bank, options);
    check(unicodeRes.ok && fs::is_regular_file(unicodeOut),
          "UTF-8 non-ASCII chipsynth SFC export succeeds: " + unicodeRes.error);

    // 3. Refusing to overwrite the template file itself leaves the template intact.
    const fs::path tempTemplate = base / "temp_template.fermatax";
    std::error_code copyEc;
    fs::copy_file(fs::path(templatePath), tempTemplate, fs::copy_options::overwrite_existing, copyEc);
    const std::string originalTemplate = readText(tempTemplate);
    options.templatePath = tempTemplate.string();
    const auto overwriteRes =
        akseq::exporter::exportInstruments(tempTemplate.string(), model, &bank, options);
    check(!overwriteRes.ok && overwriteRes.error.find("template") != std::string::npos,
          "export refuses to overwrite the chipsynth SFC template file");
    check(readText(tempTemplate) == originalTemplate,
          "refused template overwrite leaves the template unchanged");

    // 4. Passing an existing directory as a single-file destination fails with a message naming the path.
    const fs::path dirAsFile = base / "existing_dir_dest";
    fs::create_directories(dirAsFile);
    const auto dirRes = akseq::exporter::exportInstruments(dirAsFile.string(), model, &bank, options);
    check(!dirRes.ok && dirRes.error.find("existing_dir_dest") != std::string::npos,
          "single-file export rejects a directory destination and names the path");
  }

  // Drum instrument carrying BOTH regions and drumRecords must export its drumRecords (and keep
  // pitch_keycenter == art.unityKey when relUnityKey == key).
  {
    auto drumModel = makeModel();
    auto drumBank = makeBank();
    drumBank.articulations[0].unityKey = 41;
    drumBank.sourcePcm[0].rootKey = 41;
    auto& kit = drumModel.instruments[3];
    kit.kind = akseq::config::InstrumentKind::Drum;
    kit.regions.clear();
    akseq::config::InstrumentRegion staleRegion;
    staleRegion.lowKey = 48;
    staleRegion.highKey = 48;
    staleRegion.sample = 0;
    staleRegion.pan = 0;
    kit.regions.push_back(staleRegion);
    kit.drumRecords.clear();
    akseq::config::InstrumentDrumRecord rec;
    rec.key = 36;
    rec.relUnityKey = 36;
    rec.sample = 0;
    rec.volume = 127;
    rec.pan = 127;
    rec.reverb = 1;
    kit.drumRecords.push_back(rec);

    InstrumentExportOptions sfzOpts;
    sfzOpts.format = InstrumentExportFormat::Sfz;
    sfzOpts.instrumentIndex = 3;
    const fs::path drumSfzPath = base / "drum_records_override.sfz";
    const auto res = akseq::exporter::exportInstruments(drumSfzPath.string(), drumModel, &drumBank, sfzOpts);
    check(res.ok, "drumRecords-over-regions SFZ export succeeds: " + res.error);
    const std::string drumSfz = readText(drumSfzPath);
    check(drumSfz.find("lokey=36 hikey=36") != std::string::npos &&
              drumSfz.find("lokey=48") == std::string::npos,
          "Drum export uses drumRecords key 36 instead of stale region key 48");
    check(drumSfz.find("pitch_keycenter=41") != std::string::npos,
          "Drum export preserves art.unityKey=41 when relUnityKey == key (36)");
    check(drumSfz.find("pan=98.44") != std::string::npos,
          "Drum export uses drumRecords pan=127 (SFZ pan=98.44) instead of region pan=0");
  }

  if (failures != 0) {
    std::cerr << failures << " instrument export check(s) failed\n";
    return 1;
  }
  std::cout << "instrument_export: PASS\n";
  return 0;
}
