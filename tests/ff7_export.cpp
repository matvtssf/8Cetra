// Akao Sequencer - FF7 PSF EXPORT: the sequence must start track 1 with the initial-state cluster.
//
// THE USER'S REPORT (2026-10-18): "test by doing FF9/FF8 to FF7 exports to PSF please, it seems FF7
// PSF exports are not working (the PSF stream is corrupted and doesn't play music)".
//
// THE ROOT CAUSE, in the PSF-SPU-Player's own detector (`source/src/providers/psf2_provider_audacious.cc`,
// `audacious_akao_initial_state_from_track`): for the EARLY (FF7 AKAO v1) format it scans TRACK 1'S FIRST
// 128 BYTES for the song's initial state - an 0xE8 tempo with a nonzero period, a valid 0xFD time
// signature and an 0xFE measure - and requires the three addresses inside one 64-byte window. When one is
// missing the monitor reports `akaoDetected=0`/`driverType=0` and players present the file as an
// unrecognised, corrupt stream.
//
// A lane-consolidated FF8/FF9 conversion can put that tick-0 trio on a LATER track. Measured on the
// current build before the fix (4 seconds through `tools\psf_trace.ps1 -RequireAkao`):
//
//   FF9 412 Assault of the White Dragons   akaoDetected=0 driverType=0   (tempo on track 23)
//   FF9 415 Dark Messenger                 akaoDetected=0 driverType=0
//   FF9 416 Final Battle                   akaoDetected=0 driverType=0   (tempo on track 2)
//   FF8 303 Movin'                         akaoDetected=0 driverType=0   (tempo on a later track)
//
// while the non-consolidated controls (FF9 105/131/205/409/119, FF8 102) reported detected=1. The
// encoder-side fix is `normaliseInitialStateBlock` in core/src/codec/akao/akao_encode.cpp: the tick-0
// globals are moved to the FRONT of track 1, a genuinely missing one is injected, and an already-good
// sequence is left byte-identical.
//
// WHAT THIS TEST DOES, without the external oracle (ctest may run on a machine without
// PSF-SPU-Player): imports the failing documents, runs the REAL export functions
// (`layoutImageLessSequence` then `encode`, exactly what `exportSong` calls for an image-less model),
// wraps the encoded sequence in a real PSF1 container (PS-X EXE header + text + tags, serialised and
// parsed back with CRC verification), and then asserts from the EXPORTED FILE's own program that
//   * track 1's first 128 bytes pass the detector's rule (a byte-faithful replica here), and
//   * FD, FE and E8 are track 1's first events, and
//   * the tag section is the spec-canonical `[TAG]utf8=1...` form (the second half of the export fix).
//
// ARRANGED exports are the same image-less sequence with the baked program numbers rewritten
// (`arrangeFf9SequenceOnFf7`/`arrangeFf8SequenceOnFf7`); they run through the same layout, so both are
// checked from one import.
//
// Exit codes, matching the other fixture tests: 0 pass, 1 failure, 3 fixtures absent (CTest SKIP - a
// skipped check is never a passing one).

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/song_edit.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#ifndef AKSEQ_FF8_DIR
#error "AKSEQ_FF8_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF9_DIR
#error "AKSEQ_FF9_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::psf::Psf;
using akseq::psf::WriteOptions;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
    std::fflush(stdout);
  }
}

// ============================================================================
// The exported container: a real PSF1 file around the encoder's own bytes
// ============================================================================
//
// The shell writes an image-less export by copying the encoded sequence into the FF7 HOST's flattened
// image at the host's own sequence VMA (`exportPsfTo`), then serialising the container. That is mirrored
// here with a synthetic PS-X EXE image instead of a fixture: the sequence lands at 0x801D0000, which is
// where `FF7PSF/101 The Prelude.minipsf` keeps its own sequence, so the exported file is the same shape
// a player sees.
constexpr std::uint32_t kHostLoadVma = 0x80010000;
constexpr std::uint32_t kSequenceVma = 0x801D0000;
constexpr std::size_t kPsxExeHeaderSize = 0x800;
constexpr std::size_t kHostTextBytes = 0x1D0000;  // holds kSequenceVma (offset 0x1C0000) plus the sequence; the whole program stays under the PSF spec's 2,033,664-byte limit

void putLe32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

std::vector<std::uint8_t> makeHostExe() {
  std::vector<std::uint8_t> exe(kPsxExeHeaderSize + kHostTextBytes, 0);
  std::memcpy(exe.data(), "PS-X EXE", 8);
  putLe32(exe, 0x10, kHostLoadVma);                              // initial PC
  putLe32(exe, 0x18, kHostLoadVma);                              // text VMA
  putLe32(exe, 0x1C, static_cast<std::uint32_t>(kHostTextBytes));  // text size
  putLe32(exe, 0x30, 0x801FFFF0);                                // initial SP
  return exe;
}

// THE DETECTOR'S RULE, a byte-faithful reduction of `audacious_akao_initial_state_from_track`'s
// early-format branch: track 1 begins at `0x16 + relative` (the 16-bit pointer at 0x14), the scan is its
// first 128 bytes, and the E8/FD/FE addresses must all sit inside one 64-byte window. This is the exact
// rule that reported detected=0 for the failing exports, so it is the right assertion for the fix.
bool detectorFindsEarlyHeader(std::span<const std::uint8_t> sequenceBytes) {
  if (sequenceBytes.size() < 0x16) return false;
  const std::uint32_t relative = static_cast<std::uint32_t>(sequenceBytes[0x14]) |
                                 (static_cast<std::uint32_t>(sequenceBytes[0x15]) << 8);
  const std::uint32_t start = 0x16u + relative;
  if (start + 4u >= sequenceBytes.size()) return false;
  std::uint32_t limit = start + 128u;
  if (limit > sequenceBytes.size()) limit = static_cast<std::uint32_t>(sequenceBytes.size());
  std::uint32_t tempoAt = 0;
  std::uint32_t meterAt = 0;
  std::uint32_t measureAt = 0;
  for (std::uint32_t at = start; at < limit; ++at) {
    if (tempoAt == 0 && at + 2u < limit && sequenceBytes[at] == 0xE8) {
      const std::uint32_t value = static_cast<std::uint32_t>(sequenceBytes[at + 1u]) |
                                  (static_cast<std::uint32_t>(sequenceBytes[at + 2u]) << 8);
      if (value != 0) tempoAt = at;
    } else if (meterAt == 0 && at + 2u < limit && sequenceBytes[at] == 0xFD) {
      const unsigned timebase = sequenceBytes[at + 1u];
      const unsigned beats = sequenceBytes[at + 2u];
      if (timebase >= 12u && timebase <= 192u && 192u % timebase == 0u && beats >= 1u && beats <= 16u) {
        meterAt = at;
      }
    } else if (measureAt == 0 && at + 1u < limit && sequenceBytes[at] == 0xFE) {
      measureAt = at;
    }
  }
  if (tempoAt == 0 || meterAt == 0 || measureAt == 0) return false;
  const std::uint32_t last = std::max(tempoAt, std::max(meterAt, measureAt));
  const std::uint32_t first = std::min(tempoAt, std::min(meterAt, measureAt));
  return last - first <= 64u;
}

// Serialise the export as a PSF1 container: PS-X EXE header + text, the sequence at kSequenceVma, and
// the canonical `[TAG]utf8=1` section that `rebuildTagSection` writes.
std::vector<std::uint8_t> makeExportedPsf(const Sequence& laidOut, const std::string& title) {
  auto encoded = akseq::codec::akao::encode(laidOut);
  if (!encoded.ok()) return {};
  std::vector<std::uint8_t> exe = makeHostExe();
  const std::size_t sequenceInExe = kPsxExeHeaderSize + (kSequenceVma - kHostLoadVma);
  if (sequenceInExe + encoded.value.size() > exe.size()) return {};
  std::copy(encoded.value.begin(), encoded.value.end(), exe.begin() + static_cast<std::ptrdiff_t>(sequenceInExe));

  Psf psf;
  psf.exe = std::move(exe);
  // Every real FF7 container declares utf8; the export carries that declaration and the writer emits
  // `utf8` once from it. Set it here so the canonical form under test is the one a player opens.
  psf.tags.declaresUtf8 = true;
  psf.tags.set("title", title);
  psf.tags.set("length", "1:00");
  psf.tags.set("fade", "0:00");
  akseq::psf::rebuildTagSection(psf);
  WriteOptions options;
  options.preserveOriginalProgram = false;
  options.compressionLevel = 6;
  auto bytes = akseq::psf::serialize(psf, options);
  if (!bytes.ok()) return {};
  return std::move(bytes.value);
}

// THE EXPORTED FILE, READ BACK. Every assertion below is made on the bytes a player would open.
void checkExported(const Sequence& laidOut, const std::string& label) {
  const std::vector<std::uint8_t> bytes = makeExportedPsf(laidOut, label);
  if (bytes.empty()) {
    check(false, label + ": the export serialises a PSF container");
    return;
  }
  auto parsed = akseq::psf::parse(bytes);  // verifies the CRC over the compressed program
  if (!parsed.ok()) {
    check(false, label + ": the exported PSF parses (" + std::string(akseq::base::codeName(parsed.error.code)) +
                       ": " + parsed.error.detail + ")");
    return;
  }
  check(true, label + ": the exported PSF parses, CRC and all");

  // THE TAG SECTION, BACK IN ITS SPEC-CANONICAL FORM. `[TAG]` is five bytes followed IMMEDIATELY by the
  // first tag line; the old writer put a newline between them, which no fixture does.
  const std::string section(parsed.value.tagSection.begin(), parsed.value.tagSection.end());
  check(parsed.value.hasTagSection && section.rfind("[TAG]utf8=1", 0) == 0,
        label + ": the tag section begins [TAG]utf8=1 with no separator newline");
  const auto title = parsed.value.tags.find("title");
  check(title.has_value() && *title == label, label + ": the title tag survives the container round trip");

  // THE SEQUENCE HEADER, PARSED FROM THE FILE'S OWN PROGRAM.
  auto exe = akseq::psf::parseExe(parsed.value.exe);
  if (!exe.ok()) {
    check(false, label + ": the exported program has a readable PS-X EXE header");
    return;
  }
  const std::span<const std::uint8_t> image = exe.value.text;
  auto decoded = akseq::codec::akao::decode(image, exe.value.textVma);
  if (!decoded.ok()) {
    check(false, label + ": the exported program's sequence decodes (" +
                       std::string(akseq::base::codeName(decoded.error.code)) + ": " + decoded.error.detail + ")");
    return;
  }
  check(decoded.value.vma == kSequenceVma, label + ": the sequence is where the FF7 host keeps its own");
  if (decoded.value.offset > image.size() || decoded.value.length > image.size() - decoded.value.offset) {
    check(false, label + ": the decoded sequence lies inside the exported image");
    return;
  }

  // (a) THE PLAYERS' RULE, ON THE EXPORTED BYTES.
  const auto sequenceBytes = image.subspan(decoded.value.offset, decoded.value.length);
  check(detectorFindsEarlyHeader(sequenceBytes),
        label + ": track 1's first 128 bytes pass the players' early-format detector");

  // (b) THE SAME FACT IN THE MODEL THE FILE HOLDS: FD, FE and E8 are track 1's FIRST events.
  if (decoded.value.tracks.empty()) {
    check(false, label + ": the exported sequence carries tracks");
    return;
  }
  const auto& firstTrack = decoded.value.tracks.front().events;
  bool haveTimeSignature = false;
  bool haveMeasure = false;
  bool haveTempo = false;
  for (const auto& event : firstTrack) {
    if (event.tick != 0) break;
    if (event.opcode == 0xFD) haveTimeSignature = true;
    else if (event.opcode == 0xFE) haveMeasure = true;
    else if (event.opcode == 0xE8) haveTempo = true;
    if (haveTimeSignature && haveMeasure && haveTempo) break;
  }
  check(haveTimeSignature && haveMeasure && haveTempo,
        label + ": FD, FE and E8 are among track 1's first tick-0 events");
}

// ============================================================================
// exportSong: the shell's own export preparation, in process
// ============================================================================
//
// THE DEFECT THIS PINS (measured 2026-10-18 with MSVC AddressSanitizer). `akseq::edit::exportSong` used to
// copy the ENCODED sequence into the source program unconditionally (`core/src/edit/song_edit.cpp:672`).
// That is correct when the source program is the song being edited, but an imported export uses the FF7
// HOST as the source (`FF7PSF/101 The Prelude.minipsf`), whose overlay is a 0x8000-byte PS-X EXE text: the
// sequence starts at +0x800, so exactly 0x8000 bytes are available - and converted FF8/FF9 sequences are
// routinely 40-66 KB. ASAN measured `heap-buffer-overflow ... WRITE of size 65353` for FF8 `407 The
// Legendary Beast`, 55915 for FF8 `214 Premonition`, 44298 for FF8 `409 The Extreme` and 40575 for FF9 `205
// Hunter's Chance`; in the Release shell those 8-30 KB heap overwrites crashed the process
// nondeterministically (0xC0000374 / 0xC0000005 / 0xC0000409), while sequences between 0x8000 and 0x10000
// bytes overran the same buffer silently.
//
// THE FIX: the copy only runs when the encoded sequence fits the source program. When it does not and the
// container is rebuilt from the flattened image (which has room), the copy is skipped; if neither carrier
// can hold the sequence, `exportSong` returns a structured error instead of corrupting memory.
//
// The check below runs the exact call with a synthetic host of the same shape and a model whose encoded
// sequence is larger than 0x8000. It is fixture-free: with the overflow present it overwrites this test
// process's heap (and is a fail-fast under a checked build), so a reappearance cannot pass quietly.
bool writePsfFile(const fs::path& path, std::vector<std::uint8_t> exe,
                  const std::vector<std::pair<std::string, std::string>>& tags) {
  Psf psf;
  psf.exe = std::move(exe);
  psf.tags.declaresUtf8 = true;
  for (const auto& [name, value] : tags) psf.tags.set(name, value);
  akseq::psf::rebuildTagSection(psf);
  WriteOptions options;
  options.preserveOriginalProgram = false;
  auto bytes = akseq::psf::serialize(psf, options);
  if (!bytes.ok()) return false;
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.value.data()),
            static_cast<std::streamsize>(bytes.value.size()));
  return out.good();
}

std::vector<std::uint8_t> makeSyntheticExe(std::uint32_t textVma, std::size_t textBytes) {
  std::vector<std::uint8_t> exe(kPsxExeHeaderSize + textBytes, 0);
  std::memcpy(exe.data(), "PS-X EXE", 8);
  putLe32(exe, 0x10, textVma);                                // initial PC
  putLe32(exe, 0x18, textVma);                                // text VMA
  putLe32(exe, 0x1C, static_cast<std::uint32_t>(textBytes));  // text size
  putLe32(exe, 0x30, 0x801FFFF0);                             // initial SP
  return exe;
}

// The shell's FF7 host, synthesised with the Prelude's own shape: a library program at 0x80010000 and a
// song overlay at 0x801D0000 with the Prelude's 0x8000-byte text. `image` is the flattened program the
// shell passes to `exportSong`; the `_lib` chain is what makes the export rebuild the container from the
// image (the imported-song path).
struct SyntheticHost {
  bool ok = false;
  fs::path songPath;
  std::vector<std::uint8_t> image;
};

SyntheticHost makeSyntheticHost() {
  SyntheticHost host;
  const fs::path dir("ff7-export-scratch");
  std::error_code ec;
  fs::create_directories(dir, ec);
  host.songPath = dir / "host.minipsf";
  const bool libOk =
      writePsfFile(dir / "host.psflib", makeSyntheticExe(kHostLoadVma, kHostTextBytes), {});
  const bool songOk =
      writePsfFile(host.songPath, makeSyntheticExe(kSequenceVma, 0x8000), {{"_lib", "host.psflib"}});
  if (!libOk || !songOk) return host;
  auto chain = akseq::psf::loadChain(host.songPath);
  if (!chain.ok()) return host;
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) return host;
  host.image = std::move(flat.value.image);
  host.ok = true;
  return host;
}

// The shell anchors an image-less model to the host's sequence slot before calling `exportSong`.
Sequence anchoredToHost(Sequence model) {
  model.vma = kSequenceVma;
  model.offset = kSequenceVma - kHostLoadVma;
  return model;
}

// Read an `exportSong` file back: parse the container (CRC included), decode the sequence from the file's
// own program, assert the players' detector rule, and compare the bytes with `expected` when given.
void checkExportedByExportSong(const fs::path& path, const std::string& label,
                               std::span<const std::uint8_t> expected = {}) {
  auto parsed = akseq::psf::parseFile(path);
  if (!parsed.ok()) {
    check(false, label + ": the exported file parses (" +
                       std::string(akseq::base::codeName(parsed.error.code)) + ": " + parsed.error.detail + ")");
    return;
  }
  check(true, label + ": the exported file parses, CRC and all");
  auto exe = akseq::psf::parseExe(parsed.value.exe);
  if (!exe.ok()) {
    check(false, label + ": the exported program has a readable PS-X EXE header");
    return;
  }
  const std::span<const std::uint8_t> image = exe.value.text;
  auto decoded = akseq::codec::akao::decode(image, exe.value.textVma);
  if (!decoded.ok()) {
    check(false, label + ": the exported program's sequence decodes (" +
                       std::string(akseq::base::codeName(decoded.error.code)) + ": " + decoded.error.detail + ")");
    return;
  }
  check(decoded.value.vma == kSequenceVma, label + ": the sequence is at the host's own sequence slot");
  if (decoded.value.offset > image.size() || decoded.value.length > image.size() - decoded.value.offset) {
    check(false, label + ": the decoded sequence lies inside the exported image");
    return;
  }
  const auto sequenceBytes = image.subspan(decoded.value.offset, decoded.value.length);
  check(detectorFindsEarlyHeader(sequenceBytes),
        label + ": track 1's first 128 bytes pass the players' early-format detector");
  if (!expected.empty()) {
    check(sequenceBytes.size() == expected.size() &&
              std::equal(expected.begin(), expected.end(), sequenceBytes.begin()),
          label + ": the exported sequence is exactly the encoder's output (" +
              std::to_string(expected.size()) + " bytes)");
  }
}

void testExportSongOverflowRegression() {
  std::printf("\n[export core] a sequence larger than the host overlay must not be written into it\n");
  const SyntheticHost host = makeSyntheticHost();
  check(host.ok, "the synthetic FF7 host pair is written and flattens");
  if (!host.ok) return;

  // A deliberately image-less model whose encoded sequence is larger than the host's 0x8000-byte overlay -
  // the size class of FF8 407's 65,353-byte sequence, the document that crashed the shell reliably.
  Sequence model;
  model.id = 1;
  model.trackBits = 1;
  model.ppqn = 48;
  Track track;
  for (int i = 0; i < 12000; ++i) {
    Event event;
    event.opcode = 0xEA;  // ReverbDepth: a three-byte control event
    event.category = Category::Control;
    event.mnemonic = "ReverbDepth";
    event.operandBytes = 2;
    event.raw[0] = 0x00;
    event.raw[1] = 0x28;
    track.events.push_back(event);
  }
  model.tracks.push_back(std::move(track));

  Sequence expectedModel = model;
  akseq::codec::akao::layoutImageLessSequence(expectedModel);
  auto expectedBytes = akseq::codec::akao::encode(expectedModel);
  if (!expectedBytes.ok()) {
    check(false, "the overflow fixture encodes");
    return;
  }
  check(expectedBytes.value.size() > 0x8000,
        "the fixture's encoded sequence (" + std::to_string(expectedBytes.value.size()) +
            " bytes) is larger than the host overlay (0x8000)");

  const fs::path out = fs::path("ff7-export-scratch") / "overflow-regression.psf";
  std::error_code ec;
  fs::remove(out, ec);
  // THE SHELL'S CALL, IN PROCESS. Before the fix this wrote the whole sequence past the source program's
  // heap vector (an 8-30 KB overflow); now the copy is skipped and the file is built from the image.
  auto report = akseq::edit::exportSong(host.songPath, anchoredToHost(model), host.image, out, {}, {}, {});
  check(report.ok(), report.ok()
                         ? "exportSong accepts a sequence larger than the source overlay"
                         : "exportSong accepts a sequence larger than the source overlay (" +
                               report.error.detail + ")");
  if (!report.ok()) return;
  check(report.value.sequenceBytes == expectedBytes.value.size(),
        "the report's sequence size is the encoder's (" + std::to_string(report.value.sequenceBytes) + ")");
  checkExportedByExportSong(out, "overflow regression", expectedBytes.value);
}

void runThroughExportSong(const SyntheticHost& host, Sequence model, const std::string& safeName,
                          const std::string& label) {
  const fs::path out = fs::path("ff7-export-scratch") / (safeName + ".psf");
  std::error_code ec;
  fs::remove(out, ec);
  auto report = akseq::edit::exportSong(host.songPath, anchoredToHost(std::move(model)), host.image, out,
                                        {}, {}, {});
  check(report.ok(), label + ": exportSong (the shell's path) accepts the converted sequence: " +
                          (report.ok() ? std::string()
                                       : std::string(akseq::base::codeName(report.error.code)) + ": " +
                                             report.error.detail));
  if (!report.ok()) return;
  check(report.value.sequenceBytes > 0x8000,
        label + ": the sequence is in the host-overlay-overflow size class (" +
            std::to_string(report.value.sequenceBytes) + " bytes)");
  checkExportedByExportSong(out, label);
}

// ============================================================================
// Imports: the model the shell exports
// ============================================================================

struct Loaded {
  bool ok = false;
  std::string detail;
  Sequence sequence;
  std::vector<int> programRow;
};

Loaded loadFf9(const fs::path& file) {
  Loaded out;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    out.detail = "chain: " + std::string(akseq::base::codeName(chain.error.code));
    return out;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = "flatten: " + program.error.detail;
    return out;
  }
  // THE SHELL'S OWN OPTIONS: the `length` tag caps the converted window (docs/76 section 5), and the
  // lane consolidation is what moves the header events, so it must be ON (the default).
  akseq::codec::akao::Ff9ImportOptions options;
  if (auto length = chain.value.back().tags.find("length")) {
    if (const auto seconds = akseq::psf::parseTagSeconds(*length)) options.maxSeconds = *seconds;
  }
  auto imported = akseq::codec::akao::importFf9(program.value.image, program.value.loadVma, options);
  if (!imported.ok()) {
    out.detail = "import: " + std::string(akseq::base::codeName(imported.error.code)) + " " +
                 imported.error.detail;
    return out;
  }
  out.sequence = std::move(imported.value.sequence);
  out.programRow = std::move(imported.value.programRow);
  out.ok = true;
  return out;
}

Loaded loadFf8(const fs::path& file) {
  Loaded out;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    out.detail = "chain: " + std::string(akseq::base::codeName(chain.error.code));
    return out;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = "flatten: " + program.error.detail;
    return out;
  }
  auto imported = akseq::codec::akao::importFf8(program.value.image, program.value.loadVma);
  if (!imported.ok()) {
    out.detail = "import: " + std::string(akseq::base::codeName(imported.error.code)) + " " +
                 imported.error.detail;
    return out;
  }
  out.sequence = std::move(imported.value.sequence);
  out.programRow = std::move(imported.value.programRow);
  out.ok = true;
  return out;
}

// The export path: the model is laid out (this is where the normalisation lives), encoded and wrapped in
// a container. Returns the laid-out sequence so the caller can read its diagnostics.
Sequence exportLayout(Sequence sequence) {
  akseq::codec::akao::layoutImageLessSequence(sequence);
  return sequence;
}

bool reportsNormalisation(const Sequence& laidOut) {
  for (const std::string& note : laidOut.diagnostics) {
    if (note.find("initial-state cluster normalised") != std::string::npos) return true;
  }
  return false;
}

// ============================================================================
// The documents
// ============================================================================

void runConverted(const fs::path& file, const std::string& label) {
  Loaded song = loadFf9(file);
  if (!song.ok) {
    check(false, label + ": the FF9 document imports (" + song.detail + ")");
    return;
  }
  check(song.sequence.tracks.size() <= 24,
        label + ": the conversion stays inside the 24-track model");
  check(!song.sequence.tracks.empty() && song.sequence.length == 0,
        label + ": the import is an image-less model (the export path this test covers)");
  Sequence laidOut = exportLayout(song.sequence);
  check(laidOut.tracks.size() == song.sequence.tracks.size(), label + ": the layout keeps the track count");
  checkExported(laidOut, label);
}

void runArrangedFf9(const fs::path& file, const std::string& label) {
  Loaded song = loadFf9(file);
  if (!song.ok) {
    check(false, label + ": the FF9 document imports for the arranged twin (" + song.detail + ")");
    return;
  }
  // ARRANGED MODE REWRITES THE BAKED PROGRAMS AND KEEPS THE HOST BANK; the sequence layout, and so the
  // header normalisation, is identical to the converted path.
  Sequence arranged = song.sequence;
  std::map<int, int> mapping;
  if (!song.programRow.empty()) mapping[song.programRow.front()] = 7;
  akseq::codec::akao::arrangeFf9SequenceOnFf7(arranged, song.programRow, mapping);
  Sequence laidOut = exportLayout(std::move(arranged));
  checkExported(laidOut, label);
}

void runConvertedFf8(const fs::path& file, const std::string& label) {
  Loaded song = loadFf8(file);
  if (!song.ok) {
    check(false, label + ": the FF8 document imports (" + song.detail + ")");
    return;
  }
  check(song.sequence.tracks.size() <= 24, label + ": the conversion stays inside the 24-track model");
  check(!song.sequence.tracks.empty() && song.sequence.length == 0,
        label + ": the import is an image-less model (the export path this test covers)");
  Sequence laidOut = exportLayout(song.sequence);
  checkExported(laidOut, label);
}

void runArrangedFf8(const fs::path& file, const std::string& label) {
  Loaded song = loadFf8(file);
  if (!song.ok) {
    check(false, label + ": the FF8 document imports for the arranged twin (" + song.detail + ")");
    return;
  }
  Sequence arranged = song.sequence;
  std::map<int, int> mapping;
  if (!song.programRow.empty()) mapping[song.programRow.front()] = 7;
  akseq::codec::akao::arrangeFf8SequenceOnFf7(arranged, song.programRow, mapping);
  Sequence laidOut = exportLayout(std::move(arranged));
  checkExported(laidOut, label);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const fs::path ff9Dir(AKSEQ_FF9_DIR);
  const fs::path ff8Dir(AKSEQ_FF8_DIR);
  const bool haveFf9 = fs::is_directory(ff9Dir);
  const bool haveFf8 = fs::is_directory(ff8Dir);
  std::printf("ff7_export: the FF7 PSF export must start track 1 with the initial-state cluster\n");

  // FIXTURE-FREE: the shell's export call itself, with a sequence larger than the host overlay. It runs
  // before the fixture check so a machine without FF9PSF/FF8PSF still checks the overflow regression.
  testExportSongOverflowRegression();
  if (!haveFf9 && !haveFf8) {
    std::printf("ff7_export: %d check(s), %d failure(s) (SKIP the corpus: no FF9PSF/ or FF8PSF/)\n",
                g_checks, g_failures);
    return 3;
  }
  const SyntheticHost host = makeSyntheticHost();
  check(host.ok, "the synthetic FF7 host is available for the exportSong checks");

  // ---- FF9: the lane-consolidated documents that reported detected=0 -----------------------------
  //
  // 412/415/416 exceed 24 source tracks and are consolidated onto lanes; that is the conversion shape
  // that put the tempo on a later track. 105 is the non-consolidated control: it already passed and must
  // still pass without the normalisation rewriting it.
  if (haveFf9) {
    std::printf("[1] FF9 lane-consolidated exports: 412 / 415 / 416 (converted + arranged)\n");
    for (const char* name : {"412 Assault of the White Dragons.psf", "415 Dark Messenger.psf",
                             "416 Final Battle.psf"}) {
      const fs::path file = ff9Dir / name;
      if (!fs::exists(file)) {
        check(false, std::string(name) + ": fixture present");
        continue;
      }
      const std::string label = file.filename().string();
      runConverted(file, label + " (converted)");
      runArrangedFf9(file, label + " (arranged)");
    }

    std::printf("[2] FF9 non-consolidated controls: 105 / 131 / 205 / 409 / 119\n");
    for (const char* name : {"105 Vivi's Theme.psf", "131 Zidane's Theme.psf", "205 Hunter's Chance.psf",
                             "409 You're Not Alone!.psf", "119 Fanfare.psf"}) {
      const fs::path file = ff9Dir / name;
      if (!fs::exists(file)) {
        check(false, std::string(name) + ": fixture present");
        continue;
      }
      Loaded song = loadFf9(file);
      if (!song.ok) {
        check(false, std::string(name) + ": imports (" + song.detail + ")");
        continue;
      }
      const bool needsNormalisation = [&]() {
        Sequence probe = song.sequence;
        akseq::codec::akao::layoutImageLessSequence(probe);
        return reportsNormalisation(probe);
      }();
      // A CONTROL THAT ALREADY PASSED MUST NOT BE REWRITTEN BY THE FIX. Its trio is on track 1 already,
      // so the normalisation must be a no-op - which is also the idempotence property in one assertion.
      check(!needsNormalisation,
            std::string(name) + ": the control already carries its cluster, so nothing is rewritten");
      runConverted(file, file.filename().string() + " (converted)");
    }
  }

  // ---- FF8: the documents whose source tracks exceed 24 (lane consolidation) ---------------------
  //
  // Scanned with `psfinfo --ff8-import`: 303 (31 source -> 22 kept), 402 (27 -> 23) and 412 Overture
  // (27 -> 24) are the ones that consolidate; 303 reported detected=0 before the fix. 102 (26 -> 24,
  // dense-overlap fallback: drops 2, keeps 24) is the control and already passed.
  if (haveFf8) {
    std::printf("[3] FF8 >24-source-track exports: 303 / 402 / 412 Overture (converted + arranged);"
                " 102 control\n");
    for (const char* name : {"303 Movin'.psf", "402 Ride On.psf", "412 Overture.psf"}) {
      const fs::path file = ff8Dir / name;
      if (!fs::exists(file)) {
        check(false, std::string(name) + ": fixture present");
        continue;
      }
      const std::string label = file.filename().string();
      runConvertedFf8(file, label + " (converted)");
      runArrangedFf8(file, label + " (arranged)");
    }
    const fs::path control = ff8Dir / "102 Balamb Garden.psf";
    if (fs::exists(control)) {
      Loaded song = loadFf8(control);
      if (!song.ok) {
        check(false, "102 Balamb Garden.psf: imports (" + song.detail + ")");
      } else {
        Sequence probe = song.sequence;
        akseq::codec::akao::layoutImageLessSequence(probe);
        check(!reportsNormalisation(probe),
              "102 Balamb Garden.psf: the control already carries its cluster, so nothing is rewritten");
        runConvertedFf8(control, "102 Balamb Garden.psf (converted)");
      }
    }
  }

  // ---- the largest documents through the SHELL'S export call -------------------------------------
  //
  // These are the four documents that crashed the shell process while exporting before the fix: their
  // converted sequences are 40-66 KB, larger than the FF7 host overlay's 0x8000 bytes. Converted and
  // arranged twins both go through `exportSong`; the arranged twin passes no bank rewrite (host bank) and
  // the converted one a bank splice in the shell (a no-op here - the overflow path is the same and the file
  // is rebuilt from the image either way).
  if (host.ok) {
    std::printf("[4] the largest documents through exportSong (the shell's path): 205 / 214 / 407 / 409\n");
    if (haveFf9) {
      const fs::path file = ff9Dir / "205 Hunter's Chance.psf";
      if (!fs::exists(file)) {
        check(false, "205 Hunter's Chance.psf: fixture present");
      } else {
        Loaded song = loadFf9(file);
        if (!song.ok) {
          check(false, "205 Hunter's Chance.psf: imports (" + song.detail + ")");
        } else {
          runThroughExportSong(host, song.sequence, "shell-205-converted",
                               "205 Hunter's Chance.psf (converted, shell)");
          Sequence arranged = song.sequence;
          std::map<int, int> mapping;
          if (!song.programRow.empty()) mapping[song.programRow.front()] = 7;
          akseq::codec::akao::arrangeFf9SequenceOnFf7(arranged, song.programRow, mapping);
          runThroughExportSong(host, std::move(arranged), "shell-205-arranged",
                               "205 Hunter's Chance.psf (arranged, shell)");
        }
      }
    }
    if (haveFf8) {
      struct ShellDoc {
        const char* name;
        const char* safe;
      };
      for (const ShellDoc& doc : {ShellDoc{"214 Premonition.psf", "shell-214"},
                                  ShellDoc{"407 The Legendary Beast.psf", "shell-407"},
                                  ShellDoc{"409 The Extreme.psf", "shell-409"}}) {
        const fs::path file = ff8Dir / doc.name;
        if (!fs::exists(file)) {
          check(false, std::string(doc.name) + ": fixture present");
          continue;
        }
        const std::string label = file.filename().string();
        Loaded song = loadFf8(file);
        if (!song.ok) {
          check(false, label + ": imports (" + song.detail + ")");
          continue;
        }
        runThroughExportSong(host, song.sequence, std::string(doc.safe) + "-converted",
                             label + " (converted, shell)");
        Sequence arranged = song.sequence;
        std::map<int, int> mapping;
        if (!song.programRow.empty()) mapping[song.programRow.front()] = 7;
        akseq::codec::akao::arrangeFf8SequenceOnFf7(arranged, song.programRow, mapping);
        runThroughExportSong(host, std::move(arranged), std::string(doc.safe) + "-arranged",
                             label + " (arranged, shell)");
      }
    }
  }

  std::printf("\nff7_export: %d check(s), %d failure(s)\n", g_checks, g_failures);
  std::fflush(stdout);
  return g_failures == 0 ? 0 : 1;
}
