// Tests for the SF2 sound-library import (docs/153 §153.7) and the exporter structure fixed in the audit
// round. Fixture-free: the test writes a small bank + model through the real exporter, then reads the bytes
// two ways — structurally (RIFF/pdta walk) and through the new reader/model builder.
//
// What is pinned here:
//   * the exporter's RIFF structure: generator 58 (overridingRootKey) instead of 43 (keyRange) in the
//     instrument zones, monotonic inst/ibag indices with melodic instruments before drum zones, ONE
//     "Drum Kit" preset with a zone per kit piece, and terminal phdr/pbag/pgen indices equal to the exact
//     zone/generator counts (audit findings 10a–10c);
//   * the reader: sample names/PCM, presets, the editable InstrumentModel with GM patch matching and drum
//     pieces (one instrument per keyed piece), and a deterministic report that names the stereo downmix and
//     other approximations instead of hiding them;
//   * malformed files fail with one sentence and no crash.

#include "akseq/sf2/sf2_export.h"
#include "akseq/sf2/sf2_import.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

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

namespace fs = std::filesystem;
const char* kTmp = "test_sf2_import_tmp.sf2";

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

std::uint16_t u16(const std::vector<std::uint8_t>& b, std::size_t o) {
  return static_cast<std::uint16_t>(b[o] | (b[o + 1] << 8));
}
std::uint32_t u32(const std::vector<std::uint8_t>& b, std::size_t o) {
  return static_cast<std::uint32_t>(b[o]) | (static_cast<std::uint32_t>(b[o + 1]) << 8) |
         (static_cast<std::uint32_t>(b[o + 2]) << 16) |
         (static_cast<std::uint32_t>(b[o + 3]) << 24);
}
std::string tag(const std::vector<std::uint8_t>& b, std::size_t o) {
  return std::string(reinterpret_cast<const char*>(b.data() + o), 4);
}
std::string fixedName(const std::vector<std::uint8_t>& b, std::size_t o) {
  std::string out;
  for (std::size_t i = 0; i < 20; ++i) {
    const char c = static_cast<char>(b[o + i]);
    if (c == '\0') break;
    out.push_back(c);
  }
  return out;
}

struct ChunkSpan {
  std::size_t offset = 0;
  std::size_t size = 0;
};

std::map<std::string, ChunkSpan> pdtaChunks(const std::vector<std::uint8_t>& b) {
  std::map<std::string, ChunkSpan> found;
  std::size_t offset = 12;
  while (offset + 8 <= b.size()) {
    const std::string id = tag(b, offset);
    const std::uint32_t size = u32(b, offset + 4);
    const std::size_t payload = offset + 8;
    if (payload + size > b.size()) break;
    if (id == "LIST" && size >= 4 && tag(b, payload) == "pdta") {
      std::size_t inner = payload + 4;
      while (inner + 8 <= payload + size) {
        const std::string sub = tag(b, inner);
        const std::uint32_t subSize = u32(b, inner + 4);
        found[sub] = ChunkSpan{inner + 8, subSize};
        inner += 8 + subSize + (subSize & 1u);
      }
      break;
    }
    offset = payload + size + (size & 1u);
  }
  return found;
}

// A bank with one 16-byte (28-frame) ADPCM block: enough for the exporter to write a real shdr entry.
akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.samples.assign(16, 0);
  akseq::play::AkaoArticulation art;
  art.spuStart = 0x1000;
  art.spuLoop = 0x1000;
  art.unityKey = 60;
  art.fineTuneCents = 5;
  bank.articulations.push_back(art);
  return bank;
}

akseq::config::InstrumentModel makeModel() {
  akseq::config::InstrumentModel model;
  akseq::config::Sample sample;
  sample.id = 0;
  sample.name = "Grand";
  sample.source = "test";
  sample.unityKey = 60;
  sample.fineTuneCents = 5;
  model.samples.push_back(sample);

  akseq::config::Instrument piano;
  piano.program = 0;
  piano.name = "Piano";
  piano.generalMidiPatch = 0;
  piano.generalMidiBank = 0;
  piano.samples = {0};
  model.instruments.push_back(piano);

  akseq::config::Instrument kick;
  kick.program = 1;
  kick.name = "Kick";
  kick.kind = akseq::config::InstrumentKind::Drum;
  kick.drumNote = 36;
  kick.samples = {0};
  model.instruments.push_back(kick);

  akseq::config::Instrument snare;
  snare.program = 2;
  snare.name = "Snare";
  snare.kind = akseq::config::InstrumentKind::Drum;
  snare.drumNote = 38;
  snare.samples = {0};
  model.instruments.push_back(snare);
  return model;
}

std::vector<std::uint8_t> exportFixture(std::string* error) {
  const akseq::play::AkaoBank bank = makeBank();
  const akseq::config::InstrumentModel model = makeModel();
  check(akseq::sf2::exportSf2(kTmp, bank, model, error), "fixture: export succeeds: " +
                                                             (error != nullptr ? *error : std::string()));
  return readFile(kTmp);
}

void testExporterStructure(const std::vector<std::uint8_t>& bytes) {
  auto chunks = pdtaChunks(bytes);
  check(chunks.count("inst") == 1 && chunks.count("igen") == 1 && chunks.count("phdr") == 1 &&
            chunks.count("pbag") == 1 && chunks.count("pgen") == 1,
        "structure: the pdta chunks are present");

  const auto inst = chunks["inst"];
  const auto ibag = chunks["ibag"];
  const auto igen = chunks["igen"];
  const auto phdr = chunks["phdr"];
  const auto pbag = chunks["pbag"];
  const auto pgen = chunks["pgen"];
  if (inst.size == 0 || ibag.size == 0 || igen.size == 0 || phdr.size == 0 || pbag.size == 0 ||
      pgen.size == 0) {
    check(false, "structure: chunk spans are non-empty");
    return;
  }

  const std::size_t instRecords = inst.size / 22;
  const std::size_t igenRecords = igen.size / 4;
  const std::size_t phdrRecords = phdr.size / 38;
  const std::size_t pbagRecords = pbag.size / 4;
  const std::size_t pgenRecords = pgen.size / 4;

  // A. the melodic inst records come FIRST and wInstBagNdx is monotonic (audit 10b).
  bool monotonic = true;
  int previous = -1;
  for (std::size_t i = 0; i < instRecords; ++i) {
    const int bagIndex = static_cast<int>(u16(bytes, inst.offset + i * 22 + 20));
    if (bagIndex < previous) monotonic = false;
    previous = bagIndex;
  }
  check(monotonic, "structure: the inst bag indices are monotonically non-decreasing");

  // B. generator 58 (overridingRootKey) is used; keyRange 43 must not appear in the instrument zones
  //    (audit 10a). The preset zones DO use 43 legitimately, so only the igen chunk is checked.
  bool hasRootKey = false;
  bool hasKeyRange = false;
  for (std::size_t i = 0; i < igenRecords; ++i) {
    const std::uint16_t oper = u16(bytes, igen.offset + i * 4);
    if (oper == 58) hasRootKey = true;
    if (oper == 43) hasKeyRange = true;
  }
  check(hasRootKey, "structure: igen writes overridingRootKey (58)");
  check(!hasKeyRange, "structure: igen does not write keyRange (43) into instrument zones");

  // C. exactly ONE "Drum Kit" preset header (audit 10c).
  int drumKitHeaders = 0;
  for (std::size_t i = 0; i < phdrRecords; ++i) {
    if (fixedName(bytes, phdr.offset + i * 38) == "Drum Kit") ++drumKitHeaders;
  }
  check(drumKitHeaders == 1, "structure: one Drum Kit preset, not one per piece, got " +
                                 std::to_string(drumKitHeaders));

  // D. terminal records carry the exact counts: EOP.wPresetBagNdx == pbag records minus the terminal,
  //    and the terminal pbag's wGenNdx == pgen records minus the terminal.
  const std::size_t terminalPhdr = phdr.offset + (phdrRecords - 1) * 38;
  check(fixedName(bytes, terminalPhdr) == "EOP", "structure: the terminal phdr is EOP");
  const std::size_t eopBag = u16(bytes, terminalPhdr + 24);
  check(eopBag == pbagRecords - 1, "structure: EOP's bag index equals the preset-zone count (" +
                                       std::to_string(eopBag) + " vs " +
                                       std::to_string(pbagRecords - 1) + ")");
  const std::size_t terminalPbag = pbag.offset + (pbagRecords - 1) * 4;
  const std::size_t terminalPbagGen = u16(bytes, terminalPbag);
  check(terminalPbagGen == pgenRecords - 1,
        "structure: the terminal pbag's generator index equals the preset-generator count (" +
            std::to_string(terminalPbagGen) + " vs " + std::to_string(pgenRecords - 1) + ")");
}

void testReader(const std::vector<std::uint8_t>& bytes) {
  std::string error;
  auto result = akseq::sf2::parseSf2Bytes(bytes, &error);
  check(result.has_value(), "reader: the exported file parses: " + error);

  // Reading the same bytes through the file entry point must agree (the project loader will use bytes).
  auto fromFile = akseq::sf2::importSf2File(kTmp, &error);
  check(fromFile.has_value(), "reader: the exported file opens from disk: " + error);
  if (!result.has_value() || !fromFile.has_value()) return;

  check(result->file.samples.size() == 1, "reader: one sample was read, got " +
                                              std::to_string(result->file.samples.size()));
  if (!result->file.samples.empty()) {
    check(result->file.samples[0].name == "Grand", "reader: the sample keeps the model's name");
    check(!result->file.samples[0].pcm.empty(), "reader: the sample carries PCM frames");
  }
  check(!result->file.presets.empty(), "reader: the presets were read");
  check(result->pcmBytes > 0, "reader: the PCM byte figure is reported");
  check(result->sourceBytes == bytes,
        "reader: the original file bytes are kept for the .8CT project's embedded SoundFont");

  // The editable model: GM patch matching works for the melodic preset, and the Drum Kit produced one
  // instrument per keyed piece with the right drum notes.
  const akseq::config::Instrument* piano = result->model.instrumentForGm(0, 0);
  check(piano != nullptr && piano->name == "Piano",
        "reader: GM bank 0 patch 0 resolves to the Piano preset");
  int drumPieces = 0;
  std::vector<int> drumNotes;
  for (const auto& instrument : result->model.instruments) {
    if (instrument.kind != akseq::config::InstrumentKind::Drum) continue;
    ++drumPieces;
    drumNotes.push_back(instrument.drumNote);
  }
  check(drumPieces == 2, "reader: the Drum Kit becomes two keyed pieces, got " +
                             std::to_string(drumPieces));
  std::sort(drumNotes.begin(), drumNotes.end());
  check(drumNotes == std::vector<int>({36, 38}), "reader: the drum notes are 36 and 38");
  for (const auto& instrument : result->model.instruments) {
    if (instrument.kind != akseq::config::InstrumentKind::Drum) continue;
    check(result->model.drumNoteForProgram(instrument.program) == instrument.drumNote,
          "reader: drumNoteForProgram agrees with the piece");
  }

  bool summary = false;
  bool playbackNote = false;
  bool budget = false;
  for (const std::string& line : result->report) {
    if (line.find("sound library:") != std::string::npos) summary = true;
    if (line.find("playback through the AKAO sample bank is not wired") != std::string::npos) {
      playbackNote = true;
    }
    if (line.find("budget: about") != std::string::npos &&
        line.find("SPU RAM") != std::string::npos) {
      budget = true;
    }
  }
  check(summary, "reader: the report has the library summary line");
  check(playbackNote, "reader: the report is honest about playback not being wired");
  check(budget, "reader: the report has the PSX-ADPCM/SPU budget line");
}

void testMalformed() {
  std::string error;
  check(!akseq::sf2::parseSf2Bytes({}, &error).has_value(), "malformed: empty bytes are refused");
  check(error.find("RIFF") != std::string::npos, "malformed: the empty-file error names the header");

  std::vector<std::uint8_t> fake{'R', 'I', 'F', 'F', 0, 0, 0, 0, 's', 'f', 'b', 'k'};
  error.clear();
  check(!akseq::sf2::parseSf2Bytes(fake, &error).has_value(),
        "malformed: a header with no chunks is refused");
  check(error.find("pdta") != std::string::npos, "malformed: the error names the missing pdta list");

  // A valid export truncated in the middle of the pdta list must fail, not read past the buffer.
  const auto bytes = readFile(kTmp);
  if (bytes.size() > 40) {
    std::vector<std::uint8_t> truncated(bytes.begin(), bytes.begin() + bytes.size() / 2);
    error.clear();
    check(!akseq::sf2::parseSf2Bytes(truncated, &error).has_value(),
          "malformed: a truncated file is refused");
  }
  check(!akseq::sf2::importSf2File("does-not-exist.sf2", &error).has_value(),
        "malformed: a missing path fails");
}

}  // namespace

int main() {
  std::printf("== sf2: exporter structure (audit 10) ==\n");
  std::string error;
  const std::vector<std::uint8_t> bytes = exportFixture(&error);
  testExporterStructure(bytes);

  std::printf("== sf2: reader + editable model ==\n");
  testReader(bytes);

  std::printf("== sf2: malformed files ==\n");
  testMalformed();

  fs::remove(kTmp);
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
