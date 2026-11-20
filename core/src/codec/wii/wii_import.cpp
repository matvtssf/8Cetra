// Akao Sequencer — Wii JAudio2 import (implementation): BRSAR asset scan, RSEQ + RBNK/RWAR -> hub.
#include "akseq/codec/wii/wii_import.h"

#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/codec/wad/wad.h"
#include "akseq/codec/wii/rbnk.h"
#include "akseq/hub/envelope_matrix.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <utility>

namespace akseq::codec::wii {
namespace {

constexpr std::uint32_t kMaxBrsarBytes = 256u * 1024u * 1024u;

[[nodiscard]] std::uint16_t readBe16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[at]) << 8) | bytes[at + 1]);
}

[[nodiscard]] std::uint32_t readBe32(std::span<const std::uint8_t> bytes, std::size_t at) {
  return (static_cast<std::uint32_t>(bytes[at]) << 24) | (static_cast<std::uint32_t>(bytes[at + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 8) | bytes[at + 3];
}

[[nodiscard]] bool inBounds(std::span<const std::uint8_t> bytes, std::size_t at, std::size_t length) {
  return at <= bytes.size() && length <= bytes.size() - at;
}

[[nodiscard]] base::Error refuse(base::Code code, std::string detail, std::size_t offset = 0) {
  return {.code = code, .detail = std::move(detail), .offset = offset};
}

struct BrsarLayout {
  std::uint32_t fileSize = 0;
  std::uint16_t headerSize = 0;
  std::uint16_t sectionCount = 0;
  std::uint32_t symbOffset = 0;
  std::uint32_t symbSize = 0;
  std::uint32_t infoOffset = 0;
  std::uint32_t infoSize = 0;
  std::uint32_t fileOffset = 0;
  std::uint32_t fileSectionSize = 0;
  std::vector<std::string> names;
};

[[nodiscard]] Result<BrsarLayout> parseBrsarLayout(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 0x40 || std::memcmp(bytes.data(), "RSAR", 4) != 0) {
    return {.error = refuse(base::Code::BadSignature, "not a Wii BRSAR (expected RSAR at offset 0)")};
  }
  if (readBe16(bytes, 4) != 0xFEFF) {
    return {.error = refuse(base::Code::CorruptHeader, "BRSAR byte-order mark is not 0xFEFF", 4)};
  }
  BrsarLayout layout;
  layout.fileSize = readBe32(bytes, 0x08);
  layout.headerSize = readBe16(bytes, 0x0C);
  layout.sectionCount = readBe16(bytes, 0x0E);
  if (layout.fileSize > bytes.size() || layout.fileSize < 0x40) {
    return {.error = refuse(base::Code::CorruptHeader, "BRSAR file size leaves the input", 0x08)};
  }
  if (layout.sectionCount < 3 || layout.sectionCount > 16 ||
      !inBounds(bytes, 0x10, static_cast<std::size_t>(layout.sectionCount) * 8)) {
    return {.error = refuse(base::Code::CorruptHeader, "BRSAR section table is outside the file", 0x0E)};
  }
  for (std::uint16_t i = 0; i < layout.sectionCount; ++i) {
    const std::size_t at = 0x10 + static_cast<std::size_t>(i) * 8;
    const std::uint32_t offset = readBe32(bytes, at);
    const std::uint32_t size = readBe32(bytes, at + 4);
    if (!inBounds(bytes, offset, size)) {
      return {.error = refuse(base::Code::CorruptHeader, "BRSAR section leaves the file", at)};
    }
    if (i == 0) {
      layout.symbOffset = offset;
      layout.symbSize = size;
    } else if (i == 1) {
      layout.infoOffset = offset;
      layout.infoSize = size;
    } else if (i == 2) {
      layout.fileOffset = offset;
      layout.fileSectionSize = size;
    }
  }
  // SYMB: at +8 is the offset (relative to section+8) of the file-name table: u32 count then name offsets.
  if (layout.symbSize < 12) return {.error = refuse(base::Code::CorruptHeader, "BRSAR SYMB is too small", layout.symbOffset)};
  const std::size_t nameTableOffset = layout.symbOffset + 8 + readBe32(bytes, layout.symbOffset + 8);
  if (!inBounds(bytes, nameTableOffset, 4)) {
    return {.error = refuse(base::Code::CorruptHeader, "BRSAR name table leaves the file", layout.symbOffset + 8)};
  }
  const std::uint32_t nameCount = readBe32(bytes, nameTableOffset);
  if (nameCount > 65536 || !inBounds(bytes, nameTableOffset + 4, static_cast<std::size_t>(nameCount) * 4)) {
    return {.error = refuse(base::Code::CorruptHeader, "BRSAR name count is implausible", nameTableOffset)};
  }
  layout.names.reserve(nameCount);
  for (std::uint32_t i = 0; i < nameCount; ++i) {
    const std::uint32_t relative = readBe32(bytes, nameTableOffset + 4 + static_cast<std::size_t>(i) * 4);
    const std::size_t start = layout.symbOffset + 8 + relative;
    if (start >= layout.symbOffset + layout.symbSize) {
      return {.error = refuse(base::Code::CorruptHeader, "BRSAR name leaves SYMB", start)};
    }
    const auto end = std::find(bytes.begin() + static_cast<std::ptrdiff_t>(start),
                               bytes.begin() + static_cast<std::ptrdiff_t>(layout.symbOffset + layout.symbSize),
                               static_cast<std::uint8_t>(0));
    if (end == bytes.begin() + static_cast<std::ptrdiff_t>(layout.symbOffset + layout.symbSize)) {
      return {.error = refuse(base::Code::CorruptHeader, "BRSAR name is not NUL-terminated", start)};
    }
    layout.names.emplace_back(bytes.begin() + static_cast<std::ptrdiff_t>(start), end);
  }
  return {.value = std::move(layout)};
}

struct BrsarBody {
  const char* magic = "";
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

// The FILE section is a sequence of 0x20-aligned bodies, each stating its size at +8. The first MM9 body is at
// FILE+0x20 (measured on all 144 bodies); scanning by magic keeps the loader independent of the INFO tree.
[[nodiscard]] Result<std::vector<BrsarBody>> scanBrsarBodies(std::span<const std::uint8_t> bytes,
                                                           const BrsarLayout& layout) {
  std::vector<BrsarBody> bodies;
  if (layout.fileOffset == 0 || layout.fileSectionSize < 0x20 ||
      !inBounds(bytes, layout.fileOffset, layout.fileSectionSize)) {
    return {.error = refuse(base::Code::CorruptHeader, "BRSAR FILE section leaves the file", layout.fileOffset)};
  }
  const std::size_t end = static_cast<std::size_t>(layout.fileOffset) + layout.fileSectionSize;
  std::size_t at = static_cast<std::size_t>(layout.fileOffset) + 0x20;
  while (at + 0x20 <= end) {
    const char* magic = nullptr;
    if (std::memcmp(bytes.data() + at, "RSEQ", 4) == 0) magic = "RSEQ";
    else if (std::memcmp(bytes.data() + at, "RBNK", 4) == 0) magic = "RBNK";
    else if (std::memcmp(bytes.data() + at, "RWSD", 4) == 0) magic = "RWSD";
    else if (std::memcmp(bytes.data() + at, "RWAR", 4) == 0) magic = "RWAR";
    else if (std::memcmp(bytes.data() + at, "RSAR", 4) == 0) magic = "RSAR";
    if (magic == nullptr) break;
    const std::uint32_t size = readBe32(bytes, at + 8);
    if (size < 0x20 || at + size > end) {
      return {.error = refuse(base::Code::CorruptHeader, std::string("BRSAR ") + magic + " body leaves FILE", at)};
    }
    bodies.push_back({magic, static_cast<std::uint32_t>(at), size});
    at = (at + size + 0x1F) & ~static_cast<std::size_t>(0x1F);
  }
  return {.value = std::move(bodies)};
}

[[nodiscard]] int waveIndexFromSampleId(const std::string& id) {
  const auto hash = id.rfind('#');
  if (hash == std::string::npos) return -1;
  return std::atoi(id.c_str() + hash + 1);
}

// THE RBNK ENVELOPE BYTES -> SECONDS (docs/197 §197.13, measured 2026-11-14). The Wii sound archive states
// attack/decay/sustain/release/hold as bytes whose JAS2 time law is NOT in the archive. The user's own SF2
// conversion of the same Wii Shop Channel bank (gc/wiishop/WIPL_BGM_SHOP.sf2) preserves them, and its SF2
// generators give the numbers this function uses:
//   attack 127  -> attackVolEnv -11959 timecents = 1.0 ms
//   decay 127   -> decayVolEnv -32768 (no decay)
//   sustain 127 -> sustainVolEnv 0 cB (full level)
//   release 120..127 -> 45.3 / 36.9 / 30.1 / 22.6 / 15.1 / 7.48 / 3.77 / 1.31 ms
//                     (measured 120,122,123,124,125,126,127; 121 is the geometric interpolation of its neighbours)
}  // namespace

bool looksLikeWiiSet(std::span<const std::uint8_t> bytes) noexcept {
  return bytes.size() >= 12 && std::memcmp(bytes.data(), kWiiSetMagic, 4) == 0;
}

Result<std::span<const std::uint8_t>> parseWiiSet(std::span<const std::uint8_t> bytes) {
  if (!looksLikeWiiSet(bytes)) {
    return {.error = refuse(base::Code::BadSignature, "not a Wii JAudio2 set (expected WJ2S)")};
  }
  const std::uint32_t version = readBe32(bytes, 4);
  if (version != kWiiSetVersion) {
    return {.error = refuse(base::Code::UnsupportedVersion,
                  "Wii JAudio2 set version " + std::to_string(version) + " is not supported", 4)};
  }
  const std::uint32_t size = readBe32(bytes, 8);
  if (size > kMaxBrsarBytes || !inBounds(bytes, 12, size)) {
    return {.error = refuse(base::Code::CorruptHeader, "Wii JAudio2 set BRSAR size leaves the input", 8)};
  }
  return {.value = bytes.subspan(12, size)};
}

Result<std::vector<WiiSequenceInfo>> listBrsarSequences(std::span<const std::uint8_t> brsar) {
  auto layout = parseBrsarLayout(brsar);
  if (!layout.ok()) return {.error = layout.error};
  auto bodies = scanBrsarBodies(brsar, layout.value);
  if (!bodies.ok()) return {.error = bodies.error};
  std::vector<std::string> names;
  for (const std::string& name : layout.value.names) {
    if (name.rfind("SEQ_", 0) == 0) names.push_back(name);
  }
  std::vector<WiiSequenceInfo> sequences;
  for (const BrsarBody& body : bodies.value) {
    if (std::strcmp(body.magic, "RSEQ") != 0) continue;
    WiiSequenceInfo info;
    info.name = sequences.size() < names.size() ? names[sequences.size()]
                                                : "SEQ_" + std::to_string(sequences.size());
    info.offset = body.offset;
    info.size = body.size;
    sequences.push_back(std::move(info));
  }
  if (sequences.empty()) return {.error = refuse(base::Code::NoSequence, "the BRSAR has no RSEQ sequence")};
  return {.value = std::move(sequences)};
}

Result<WiiImportResult> importBrsarSong(std::span<const std::uint8_t> brsar, int sequenceIndex) {
  auto layout = parseBrsarLayout(brsar);
  if (!layout.ok()) return {.error = layout.error};
  auto bodies = scanBrsarBodies(brsar, layout.value);
  if (!bodies.ok()) return {.error = bodies.error};

  std::vector<const BrsarBody*> sequences;
  std::vector<const BrsarBody*> bankBodies;
  std::vector<const BrsarBody*> archives;
  std::vector<const BrsarBody*> rwsdBodies;
  for (const BrsarBody& body : bodies.value) {
    if (std::strcmp(body.magic, "RSEQ") == 0) sequences.push_back(&body);
    else if (std::strcmp(body.magic, "RBNK") == 0) bankBodies.push_back(&body);
    else if (std::strcmp(body.magic, "RWAR") == 0) archives.push_back(&body);
    else if (std::strcmp(body.magic, "RWSD") == 0) rwsdBodies.push_back(&body);
  }
  if (sequenceIndex < 0 || static_cast<std::size_t>(sequenceIndex) >= sequences.size()) {
    return {.error = refuse(base::Code::UnsupportedValue,
                  "Wii sequence slot " + std::to_string(sequenceIndex) + " is outside the BRSAR's " +
                      std::to_string(sequences.size()) + " document(s)")};
  }
  if (bankBodies.empty()) return {.error = refuse(base::Code::NoSequence, "the BRSAR has no RBNK bank")};
  if (archives.empty()) return {.error = refuse(base::Code::NoSequence, "the BRSAR has no RWAR wave archive")};

  auto decoded = decodeRseq(brsar.subspan(sequences[sequenceIndex]->offset, sequences[sequenceIndex]->size));
  if (!decoded.ok()) return {.error = decoded.error};
  const RseqSequence& rseq = decoded.value;
  if (rseq.notes.empty()) return {.error = refuse(base::Code::NoSequence, "the RSEQ document has no notes")};

  // WHICH BANK IS THIS DOCUMENT'S? (measured 2026-11-14 on the Wii Shop Channel BRSAR, which has several RBNKs;
  // docs/197 §197.12). The old loader took the FIRST RBNK body, so a document whose programs belong to a later
  // bank played another bank's instruments: the Shop music (programs 0..11) got the 11-program SFX bank, track
  // 11's program was missing, and the engine's default-instrument fallback covered it silently. A JAudio2
  // document states its programs (0xE3 per track); the bank that serves it is the one whose program span matches
  // and which has an instrument for every program the document names. "Span" is the bank's highest program + 1,
  // which is how the BRSAR numbers these banks (12 programs 0..11, 23 programs 0..22, ...).
  std::vector<int> usedPrograms;
  for (const RseqProgram& change : rseq.programs) {
    if (std::find(usedPrograms.begin(), usedPrograms.end(), change.program) == usedPrograms.end()) {
      usedPrograms.push_back(change.program);
    }
  }
  if (usedPrograms.empty()) usedPrograms.push_back(0);
  int maxProgram = 0;
  for (const int program : usedPrograms) maxProgram = std::max(maxProgram, program);
  struct BankChoice {
    const BrsarBody* body = nullptr;
    RbnkBank parsed;
    int span = 0;
    std::size_t covered = 0;
  };
  std::vector<BankChoice> choices;
  std::vector<std::string> bankNotes;
  for (const BrsarBody* candidate : bankBodies) {
    auto parsed = parseBank(brsar.subspan(candidate->offset, candidate->size));
    if (!parsed.ok()) {
      bankNotes.push_back("an RBNK body was not parsed: " + parsed.error.detail);
      continue;
    }
    BankChoice choice;
    choice.body = candidate;
    for (const RbnkProgram& slot : parsed.value.programs) {
      choice.span = std::max(choice.span, slot.program + 1);
    }
    for (const int program : usedPrograms) {
      for (const RbnkProgram& slot : parsed.value.programs) {
        if (slot.program == program) {
          ++choice.covered;
          break;
        }
      }
    }
    choice.parsed = std::move(parsed.value);
    choices.push_back(std::move(choice));
  }
  if (choices.empty()) {
    return {.error = refuse(base::Code::NoSequence, "none of the BRSAR's RBNK banks parsed")};
  }
  // Rank: every used program covered first; then an exact program span (programs 0..N usually mean span N+1);
  // then the smallest span that still covers (the music bank rather than a larger multi-purpose one); then the
  // most covered programs. The chosen bank and the rejection reason are reported.
  const std::size_t usedCount = usedPrograms.size();
  std::stable_sort(choices.begin(), choices.end(), [&](const BankChoice& left, const BankChoice& right) {
    const bool leftAll = left.covered == usedCount;
    const bool rightAll = right.covered == usedCount;
    if (leftAll != rightAll) return leftAll;
    const bool leftExact = leftAll && left.span == maxProgram + 1;
    const bool rightExact = rightAll && right.span == maxProgram + 1;
    if (leftExact != rightExact) return leftExact;
    if (leftAll && rightAll) {
      const bool leftFits = left.span >= maxProgram + 1;
      const bool rightFits = right.span >= maxProgram + 1;
      if (leftFits != rightFits) return leftFits;
      if (left.span != right.span) return left.span < right.span;
    }
    if (left.covered != right.covered) return left.covered > right.covered;
    return left.span < right.span;
  });
  const BankChoice& chosenBank = choices.front();
  const BrsarBody* bankBody = chosenBank.body;
  const RbnkBank& bank = chosenBank.parsed;

  // WHICH WAVE ARCHIVE? The bank's wave indices are local to the archive its BRSAR group names. The old rule took
  // the LARGEST archive that could hold them, which on the Shop BRSAR chose a 23-wave SFX archive for a 10-wave
  // music bank (and gave every note the wrong sample, many of them 6-194 ms one-shots cut by their gates). The
  // rule now is: an EXACT fit (an archive whose wave count is the bank's highest index + 1) first, else the
  // smallest archive that still holds every index; ties keep the earlier body.
  std::size_t maximumWaveIndex = 0;
  for (const int wave : bank.usedWaveIndices) {
    if (wave < 0) continue;
    maximumWaveIndex = std::max(maximumWaveIndex, static_cast<std::size_t>(wave) + 1);
  }
  const BrsarBody* chosenArchive = nullptr;
  WaveArchive chosenParsed;
  std::size_t chosenIndex = 0;
  bool chosenExact = false;
  for (std::size_t i = 0; i < archives.size(); ++i) {
    auto parsed = parseWaveArchive(brsar.subspan(archives[i]->offset, archives[i]->size));
    if (!parsed.ok()) continue;
    bool fits = true;
    for (const int wave : bank.usedWaveIndices) {
      if (wave < 0 || static_cast<std::size_t>(wave) >= parsed.value.waves.size()) fits = false;
    }
    if (!fits) continue;
    const bool exact = parsed.value.waves.size() == maximumWaveIndex;
    if (chosenArchive == nullptr) {
      chosenArchive = archives[i];
      chosenParsed = std::move(parsed.value);
      chosenIndex = i;
      chosenExact = exact;
      continue;
    }
    if (exact != chosenExact) {
      if (!exact) continue;
    } else if (parsed.value.waves.size() >= chosenParsed.waves.size()) {
      continue;
    }
    chosenArchive = archives[i];
    chosenParsed = std::move(parsed.value);
    chosenIndex = i;
    chosenExact = exact;
  }
  if (chosenArchive == nullptr) {
    return {.error = refuse(base::Code::NoSequence, "no RWAR archive can hold the bank's wave indices")};
  }
  const std::string archiveName = "RWAR_" + std::string(chosenIndex < 10 ? "00" : "0") +
                                  std::to_string(chosenIndex);
  auto material = buildHubMaterial(bank, chosenParsed,
                                   brsar.subspan(chosenArchive->offset, chosenArchive->size), 0, archiveName);
  if (!material.ok()) return {.error = material.error};

  WiiImportResult result;
  std::vector<std::string> sequenceNames;
  for (const std::string& name : layout.value.names) {
    if (name.rfind("SEQ_", 0) == 0) sequenceNames.push_back(name);
  }
  result.title = static_cast<std::size_t>(sequenceIndex) < sequenceNames.size()
                     ? sequenceNames[static_cast<std::size_t>(sequenceIndex)]
                     : "SEQ_" + std::to_string(sequenceIndex);
  result.versionText = "Wii JAudio2 (BRSAR 1.4, RSEQ)";
  result.bankLabel = "Wii JAudio2 BGM bank (RBNK, " + std::to_string(chosenParsed.waves.size()) +
                     " waves, " + std::to_string(bank.programs.size()) + " programs)";
  result.report.push_back("Wii JAudio2: " + std::to_string(sequences.size()) + " RSEQ document(s), " +
                          std::to_string(bank.programs.size()) + " bank program(s), " +
                          std::to_string(chosenParsed.waves.size()) + " wave(s) in " + archiveName);
  // THE BANK/ARCHIVE CHOICE IS REPORTED, not just used: a BRSAR can hold several RBNKs and RWARs, and the
  // document's programs are what pick one (docs/197 §197.12).
  result.report.push_back("bank: RBNK at BRSAR+" + std::to_string(bankBody->offset) + " (" +
                          std::to_string(bank.programs.size()) + " programs, " +
                          std::to_string(bankBodies.size()) + " candidate(s)) serves the document's program(s)");
  if (chosenBank.covered != usedCount) {
    result.report.push_back("bank: " + std::to_string(usedCount - chosenBank.covered) +
                            " of the document's " + std::to_string(usedCount) +
                            " program(s) have no instrument in any bank; their notes fall back to the engine's "
                            "default and are counted");
  }
  if (chosenExact) {
    result.report.push_back("archive: " + archiveName + " is an exact fit for the bank's waves 0.." +
                            std::to_string(maximumWaveIndex == 0 ? 0 : maximumWaveIndex - 1));
  }
  for (const std::string& line : bankNotes) result.report.push_back("bank " + line);
  for (const auto& item : decoded.value.notProjected) result.report.push_back(std::string("RSEQ ") + item.detail);
  for (const auto& line : bank.notProjected) result.report.push_back(std::string("RBNK ") + line);
  for (const auto& line : material.value.notProjected) result.report.push_back(std::string("Wii material ") + line);

  // The hub's samples/instruments.
  for (const auto& instrument : material.value.instruments) {
    hub::HubInstrument hub;
    hub.id = instrument.id;
    hub.name = instrument.id;
    hub.kind = instrument.percussion ? hub::HubInstrument::Kind::Drum : hub::HubInstrument::Kind::Melodic;
    for (const auto& region : instrument.regions) {
      hub.regions.push_back({.lowKey = region.lowKey,
                             .highKey = region.highKey,
                             .sample = region.sample,
                             .volume = region.volume,
                             .pitchRatio = region.pitchRatio});
    }
    if (!hub.regions.empty()) result.score.instruments.push_back(std::move(hub));
  }
  for (const auto& sample : material.value.samples) {
    hub::HubSample hub;
    hub.id = sample.id;
    hub.name = sample.name;
    hub.encoding = sample.encoding;
    hub.sampleRate = sample.sampleRate;
    hub.rootKey = sample.rootKey;
    hub.encodedBytes = sample.encodedBytes;
    hub.loop = {.start = sample.loopStart, .end = sample.loopEnd, .repeat = sample.loops};
    result.score.samples.push_back(std::move(hub));
  }

  // The PCM material the GC DSP engine sounds (no PSX bake; the source samples decode exactly, docs/197).
  auto native = std::make_shared<play::GcNativeMaterial>();
  for (const auto& sample : material.value.samples) {
    const int waveIndex = waveIndexFromSampleId(sample.id);
    if (waveIndex < 0 || static_cast<std::size_t>(waveIndex) >= chosenParsed.waves.size()) continue;
    auto pcm = decodeWave(brsar.subspan(chosenArchive->offset, chosenArchive->size),
                          chosenParsed.waves[static_cast<std::size_t>(waveIndex)]);
    if (!pcm.ok()) {
      native->report.push_back("Wii sample " + sample.name + " was not decoded: " + pcm.error.detail);
      continue;
    }
    play::GcNativeSample decodedSample;
    decodedSample.id = sample.id;
    decodedSample.pcm = std::move(pcm.value.samples);
    decodedSample.looped = sample.loops && decodedSample.pcm.size() > 1;
    decodedSample.loopStart = sample.loops ? std::min<std::size_t>(sample.loopStart, decodedSample.pcm.size() - 1) : 0;
    decodedSample.loopEnd = sample.loops ? std::min<std::size_t>(sample.loopEnd, decodedSample.pcm.size())
                                         : decodedSample.pcm.size();
    if (decodedSample.loopEnd <= decodedSample.loopStart) decodedSample.looped = false;
    decodedSample.sampleRate = sample.sampleRate;
    decodedSample.rootKey = sample.rootKey;
    native->samples.push_back(std::move(decodedSample));
  }
  if (native->samples.empty()) return {.error = refuse(base::Code::NoSequence, "none of the bank's waves decoded to PCM")};
  // A WAVE THAT DID NOT DECODE IS NAMED IN THE IMPORT REPORT (docs/197 §197.12): the shared decoder refuses a
  // multi-channel wave (the Wii Shop BRSAR has 20 two-channel waves), and this list used to be dropped, which
  // hid exactly the reason a note had no sample.
  for (const std::string& line : native->report) result.report.push_back("Wii " + line);
  result.nativeMaterial = std::move(native);

  // Notes, programs and tracks.
  std::map<int, std::vector<RseqProgram>> programsByTrack;
  for (const auto& change : rseq.programs) programsByTrack[change.track].push_back(change);
  for (auto& [track, changes] : programsByTrack) {
    std::sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.tick < b.tick; });
  }
  std::map<int, hub::HubTrack> tracks;
  std::map<int, bool> percussionTrack;
  std::size_t measuredEnvelopeLanes = 0;
  std::size_t unmeasuredEnvelopes = 0;
  std::map<int, std::array<std::uint8_t, 8>> programAdsrFields;
  std::size_t noteIndex = 0;
  for (const auto& note : rseq.notes) {
    if (noteIndex < 5 || noteIndex % 50 == 0) {
    }
    ++noteIndex;
    hub::HubTrack& track = tracks[note.track];
    track.id = note.track;
    hub::HubNote hub;
    hub.startTick = static_cast<std::int32_t>(note.tick);
    hub.durationTicks = static_cast<std::int32_t>(std::max<std::uint32_t>(1, note.gateTicks));
    hub.pitch = static_cast<double>(note.pitch);
    hub.velocity = std::clamp(static_cast<double>(note.velocity) / 127.0, 0.0, 1.0);
    track.notes.push_back(hub);
    track.endTick = std::max(track.endTick, hub.startTick + hub.durationTicks);
    int program = 0;
    const auto found = programsByTrack.find(note.track);
    if (found != programsByTrack.end()) {
      for (const auto& change : found->second) {
        if (change.tick > note.tick) break;
        program = change.program;
      }
    }
    if (program == bank.drumProgram) percussionTrack[note.track] = true;
  }
  for (auto& [id, track] : tracks) {
    std::stable_sort(track.notes.begin(), track.notes.end(),
                     [](const hub::HubNote& a, const hub::HubNote& b) {
                       if (a.startTick != b.startTick) return a.startTick < b.startTick;
                       return a.pitch < b.pitch;
                     });
    const auto found = programsByTrack.find(id);
    if (found != programsByTrack.end()) {
      for (const auto& change : found->second) {
        hub::HubProgramChange hub;
        hub.tick = static_cast<std::int32_t>(change.tick);
        hub.program = change.program;
        for (const auto& instrument : material.value.instruments) {
          if (instrument.program == change.program) {
            hub.instrumentId = instrument.id;
            break;
          }
        }
        track.programs.push_back(std::move(hub));
      }
    }
    if (track.programs.empty()) {
      track.programs.push_back({0, 0, "wii:0:program0"});
    }
    // THE INSTRUMENT ENVELOPE (docs/197 §197.13): each program change names a bank program whose InstParam carries
    // the A/D/S/R bytes. The measured family (127/127/127/release) becomes a hub ADSR lane at the change's tick;
    // anything else keeps the default and is counted. Without this lane the Shop music's notes decayed 20% in
    // 50 ms and released over 100 ms, where the bank's own bytes state a full-level hold and a 1-45 ms release.
    for (const hub::HubProgramChange& change : track.programs) {
      const RbnkInstParam* param = nullptr;
      for (const RbnkProgram& program : bank.programs) {
        if (program.program != change.program) continue;
        if (program.kind == RbnkNodeKind::InstParam) {
          param = &program.param;
        } else {
          param = instrumentForProgramKey(bank, change.program, 60);
        }
        break;
      }
      if (param == nullptr) continue;
      bool approx = false;
      const hub::HubAdsrLane lane = hub::hubEnvelopeFromWiiRbnkAdsr(
          hub::WiiRbnkAdsrParams{param->attack, param->decay, param->sustain, param->release, param->hold},
          &approx, change.tick);
      if (approx) {
        ++unmeasuredEnvelopes;
      } else {
        ++measuredEnvelopeLanes;
      }
      track.envelopes.push_back(lane);
      programAdsrFields.try_emplace(change.program, hub::psxAdsrFromHubEnvelope(lane));
    }
    if (percussionTrack[id]) track.voiceKind = "percussion";
    result.score.tracks.push_back(std::move(track));
  }
  if (result.score.tracks.empty()) return {.error = refuse(base::Code::NoSequence, "the RSEQ document produced no tracks")};
  if (measuredEnvelopeLanes != 0) {
    result.report.push_back("RBNK envelope(s): " + std::to_string(measuredEnvelopeLanes) +
                            " hub ADSR lane point(s) from the measured byte family (127/127/127/release; "
                            "release 120..127 = 45.3..1.31 ms, docs/197 §197.13)");
  }
  if (unmeasuredEnvelopes != 0) {
    result.report.push_back("RBNK envelope(s): " + std::to_string(unmeasuredEnvelopes) +
                            " hub ADSR lane point(s) from non-127 RBNK parameters projected via the "
                            "cross-system ADSR matrix (Nitro-lineage approximation)");
  }

  // THE PARAMETER COMMANDS, PROJECTED AS THE EDITOR'S LANES (2026-11-14, user: "velocity is obviously being used
  // but you're not representing it. there's no pitch bend tabs or vibrato being used"). Roles from the measured
  // JAudio2 MML map (mrst/BrawlLib): C0 Pan, C1 Volume, C3 Transpose, C4 Pitch Bend (signed), C5 Bend Range,
  // CA Mod Depth, CB Mod Speed, D5 Volume2/Expression. The values are the source's own 0..127; the vibrato rate
  // uses the measured speed byte as a 0.1 Hz unit and its depth is carried in cents (a named approximation - the
  // Wii AX modulation law is unmeasured). A4 is the canonical pitch-wheel event; B5 the vibrato depth; AA/A3/A8
  // the pan/volume/expression lanes.
  std::size_t fxSendPoints = 0;
  std::map<int, std::vector<const RseqCommand*>> commandsByTrack;
  for (const auto& command : rseq.commands) commandsByTrack[command.track].push_back(&command);
  for (auto& [trackId, commands] : commandsByTrack) {
    std::stable_sort(commands.begin(), commands.end(), [](const auto* a, const auto* b) { return a->tick < b->tick; });
    hub::HubTrack* track = nullptr;
    for (auto& candidate : result.score.tracks) {
      if (candidate.id == trackId) track = &candidate;
    }
    if (track == nullptr) continue;
    double modSpeed = 8.0;
    int transposeSemitones = 0;
    int pitchBendRaw = 0;
    int pitchBendRangeSemitones = 2;  // JAudio2 / SSEQ default: +/-2 semitones across -128..+127
    auto emitHubPitch = [&](std::uint32_t tick) {
      double lastPitch = track->notes.empty() ? 60.0 : track->notes.front().pitch;
      for (const auto& note : track->notes) {
        if (note.startTick <= static_cast<std::int32_t>(tick)) lastPitch = note.pitch;
      }
      const double totalSemitones =
          static_cast<double>(transposeSemitones) +
          static_cast<double>(std::clamp(pitchBendRaw, -128, 127)) *
              static_cast<double>(pitchBendRangeSemitones) / 128.0;
      track->slides.push_back(
          {static_cast<std::int32_t>(tick), 1, lastPitch + totalSemitones});
    };
    for (const RseqCommand* command : commands) {
      if (command->operandCount < 1) continue;
      const int value = command->operands[0];
      switch (command->opcode) {
        case 0xC0:  // Pan: 0..127, 64 centre
          track->controls.push_back({static_cast<std::int32_t>(command->tick), hub::HubLevelParam::Pan,
                                     std::clamp((static_cast<double>(value) - 64.0) / 63.0, -1.0, 1.0), 0});
          break;
        case 0xC1:  // Volume
          track->controls.push_back({static_cast<std::int32_t>(command->tick), hub::HubLevelParam::Volume,
                                     std::clamp(static_cast<double>(value) / 127.0, 0.0, 1.0), 0});
          break;
        case 0xD5:  // Volume2 / expression
          track->controls.push_back({static_cast<std::int32_t>(command->tick), hub::HubLevelParam::Expression,
                                     std::clamp(static_cast<double>(value) / 127.0, 0.0, 1.0), 0});
          break;
        case 0xD9:  // FX send A (BrawlLib's MML_FXSEND_A) - the AX reverb bus send
          track->controls.push_back({static_cast<std::int32_t>(command->tick), hub::HubLevelParam::ReverbSend,
                                     std::clamp(static_cast<double>(value) / 127.0, 0.0, 1.0), 0});
          ++fxSendPoints;
          break;
        case 0xCB:  // Mod speed -> vibrato rate; the measured map names CB but not its unit, and the old
                    // "8 + 0.1*value" offset made every song at least 8 Hz (the user: "rates seem off").
          modSpeed = std::clamp(static_cast<double>(value) * 0.1, 3.0, 10.0);
          break;
        case 0xCA: {  // Mod depth -> vibrato depth in cents (named approximation)
          hub::HubVibrato vibrato;
          vibrato.tick = static_cast<std::int32_t>(command->tick);
          vibrato.rateHz = modSpeed;
          // THE MOD-DEPTH UNIT IS NOT CENTS: using the raw RSEQ byte made MM9 wobble like a police car
          // (the user, 2026-11-16). The measured mrst/BrawlLib map names CA as mod depth but not its unit;
          // a quarter of the raw byte keeps the vibrato musical until a reference measures the law.
          vibrato.depthCents = std::min(static_cast<double>(value) * 0.25, 12.0);
          track->vibratos.push_back(vibrato);
          break;
        }
        case 0xC3:  // Transpose: signed semitone offset
          transposeSemitones = static_cast<int>(static_cast<std::int8_t>(value));
          emitHubPitch(command->tick);
          break;
        case 0xC4:  // Pitch bend: signed s8 scaled by bendRange / 128 (NOT raw semitones)
          pitchBendRaw = static_cast<int>(static_cast<std::int8_t>(value));
          emitHubPitch(command->tick);
          break;
        case 0xC5:  // Bend range: semitones at +/-128 (default 2)
          pitchBendRangeSemitones = std::clamp(value, 1, 24);
          if (pitchBendRaw != 0) emitHubPitch(command->tick);
          break;
        default:
          break;
      }
    }
  }

  if (fxSendPoints != 0) {
    result.report.push_back(std::to_string(fxSendPoints) +
                            " FX-send point(s) (0xD9) projected as per-track reverb sends");
  }
  // THE RSSD SOUND SEND (2026-11-16, the user's "Wii Shop is far too wet / Mega Man 9 should have no reverb"):
  // NW4R carries the AUX send on each wave sound (`fxSendA`), not in the RSEQ, and our engine's no-source default
  // is dry. Project the MEAN non-zero FX-A send of the archive's sounds as each track's starting ReverbSend: a
  // game whose sounds define reverb gets that amount; a game whose sounds send nothing (fxSendA 0) stays dry.
  {
    double sendTotal = 0.0;
    std::size_t sendCount = 0;
    std::size_t soundCount = 0;
    std::size_t rwsdParsed = 0;
    std::string sendExamples;
    for (const BrsarBody* body : rwsdBodies) {
      auto soundFile = parseWaveSound(brsar.subspan(body->offset, body->size));
      if (!soundFile.ok()) continue;
      ++rwsdParsed;
      for (const RwsdSound& sound : soundFile.value.sounds) {
        ++soundCount;
        if (sound.fxSendA == 0) continue;
        sendTotal += static_cast<double>(sound.fxSendA) / 127.0;
        ++sendCount;
        if (sendExamples.size() < 60) sendExamples += " " + std::to_string(sound.fxSendA);
      }
    }
    if (sendCount > 0) {
      const double meanSend = sendTotal / static_cast<double>(sendCount);
      for (auto& track : result.score.tracks) {
        bool hasSend = false;
        for (const auto& control : track.controls) {
          if (control.param == hub::HubLevelParam::ReverbSend) hasSend = true;
        }
        if (!hasSend) {
          track.controls.push_back({0, hub::HubLevelParam::ReverbSend, meanSend, 0});
        }
      }
      result.report.push_back("Wii AUX send: mean " + std::to_string(meanSend) + " from " +
                              std::to_string(sendCount) + " of " + std::to_string(soundCount) + " RSSD sound(s) (" +
                              std::to_string(rwsdParsed) + " RWSD file(s); FX-A" + sendExamples + ")");
    } else {
      result.report.push_back("Wii AUX send: " + std::to_string(soundCount) + " RSSD sound(s) parsed from " +
                              std::to_string(rwsdParsed) + " RWSD file(s), none with a non-zero FX-A send, so the "
                              "song stays dry");
    }
  }
  result.score.timing.ticksPerQuarter = rseq.timebase == 0 ? 96 : rseq.timebase;
  result.score.timing.lengthTicks = static_cast<std::int32_t>(rseq.hasLoop ? rseq.loopEndTick : 0);
  for (const auto& track : result.score.tracks) {
    result.score.timing.lengthTicks = std::max(result.score.timing.lengthTicks, track.endTick);
  }
  if (rseq.tempos.empty()) {
    result.score.timing.tempoMap.push_back({0, 120.0});
  } else {
    for (const auto& tempo : rseq.tempos) {
      result.score.timing.tempoMap.push_back({static_cast<std::int32_t>(tempo.tick), static_cast<double>(tempo.bpm)});
    }
  }
  result.score.timing.loop.kind = rseq.hasLoop ? hub::HubLoopKind::Infinite : hub::HubLoopKind::None;
  result.score.timing.loop.startTick = static_cast<std::int32_t>(rseq.loopStartTick);
  result.score.timing.loop.endTick = static_cast<std::int32_t>(rseq.loopEndTick);
  result.score.provenance.sourceDriver = "wii";
  result.score.provenance.sourceName = result.title;
  result.score.provenance.sourceContainer = "Wii BRSAR (decrypted WAD)";
  result.score.provenance.decodedAt = "2026-11-14";
  result.noteCount = rseq.notes.size();
  result.trackCount = result.score.tracks.size();

  // The display model the editor draws (notes + A1 + E8); playback reads the hub above.
  result.sequence.ppqn = result.score.timing.ticksPerQuarter;
  result.sequence.trackBits = result.score.tracks.empty()
                                  ? 0
                                  : ((result.score.tracks.size() >= 63)
                                         ? ~std::uint64_t{0}
                                         : ((std::uint64_t{1} << result.score.tracks.size()) - 1));
  for (const auto& hubTrack : result.score.tracks) {
    codec::akao::Track display;
    display.offset = static_cast<std::uint32_t>(hubTrack.id);
    display.endTick = hubTrack.endTick;
    if (hubTrack.voiceKind == "percussion") display.voiceKind = codec::akao::VoiceKind::Percussion;
    std::vector<codec::akao::Event> events;
    for (const auto& change : hubTrack.programs) {
      codec::akao::Event event;
      event.opcode = 0xA1;
      event.category = codec::akao::Category::Control;
      event.mnemonic = "ProgramChange";
      event.tick = change.tick;
      // THE OPERAND WIDTH IS PART OF THE EVENT, NOT A DECORATION. Every consumer that asks "which programs does
      // this sequence name?" tests `opcode == 0xA1 && operandBytes >= 1` (`MainWindow::psfBankRewrite`'s program
      // span, the mapping modal's row list, the SF2/MIDI preset scan). Left at its 0 default the event looked
      // like a program change with no operand: the modal answered "the loaded sequence names no program", the
      // bank splice compacted to a ONE-program bank, and every note played program 0 - the user's "why does the
      // Wii Shop Channel sound like NES tones" (2026-11-17). Measured: `gc -> ff7: SKIP not offered: the loaded
      // sequence names no program` for a document whose hub carries twelve.
      event.operandBytes = 1;
      event.operand = change.program;
      event.raw[0] = static_cast<std::uint8_t>(std::clamp(change.program, 0, 255));
      event.raw[1] = event.raw[0];
      events.push_back(event);
    }
    for (const auto& note : hubTrack.notes) {
      codec::akao::Event event;
      event.opcode = 0x80;
      event.category = codec::akao::Category::Note;
      event.mnemonic = "Note";
      event.tick = note.startTick;
      event.deltaTime = note.durationTicks;
      event.duration = note.durationTicks;
      event.key = std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
      event.operand = event.key;
      events.push_back(event);
    }
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.opcode == 0xA1 && b.opcode != 0xA1;
    });
    for (auto& event : events) {
      event.offset = static_cast<std::uint32_t>(display.events.size());
      display.events.push_back(event);
    }
    result.sequence.tracks.push_back(std::move(display));
  }
  // THE EDITOR'S EFFECT EVENTS, from the same commands. Without these the rack only offers Main/Tempo/Markers:
  // `effectRack` reads the canonical events, not the hub. A4 = pitch wheel, B5 = vibrato depth,
  // AA pan, A3 volume, A8 expression, C0 whole-semitone transpose + D8 sub-semitone tuning.
  struct DisplayPitchState {
    int transpose = 0;
    int bend = 0;
    int bendRange = 2;
    int lastWhole = 0;
    int lastTuning = 0;
    bool pitchTabTouched = false;
  };
  for (auto& [trackId, cmds] : commandsByTrack) {
    codec::akao::Track* displayTarget = nullptr;
    for (auto& display : result.sequence.tracks) {
      if (display.offset == static_cast<std::uint32_t>(trackId)) {
        displayTarget = &display;
        break;
      }
    }
    if (displayTarget == nullptr) continue;
    DisplayPitchState pitchState;
    for (const RseqCommand* command : cmds) {
      if (command->operandCount < 1) continue;
      const int value = command->operands[0];
      const std::int32_t tick = static_cast<std::int32_t>(command->tick);
      if (command->opcode == 0xC3 || command->opcode == 0xC4 || command->opcode == 0xC5) {
        if (command->opcode == 0xC3) pitchState.transpose = static_cast<int>(static_cast<std::int8_t>(value));
        else if (command->opcode == 0xC4) pitchState.bend = static_cast<int>(static_cast<std::int8_t>(value));
        else pitchState.bendRange = std::clamp(value, 1, 24);
        const double total =
            static_cast<double>(pitchState.transpose) +
            static_cast<double>(std::clamp(pitchState.bend, -128, 127)) *
                static_cast<double>(pitchState.bendRange) / 128.0;
        const int whole = std::clamp(static_cast<int>(std::lround(total)), -128, 127);
        const double residual = total - static_cast<double>(whole);
        const int tuningRaw = std::clamp(static_cast<int>(std::lround(residual / 0.09375)), -64, 63);
        if (whole != pitchState.lastWhole) {
          codec::akao::Event ev;
          ev.tick = tick;
          ev.category = codec::akao::Category::Control;
          ev.opcode = 0xC0;
          ev.mnemonic = command->opcode == 0xC3 ? "Transpose" : "PitchBend";
          ev.operandBytes = 1;
          ev.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(whole));
          ev.operand = whole;
          displayTarget->events.push_back(ev);
          pitchState.lastWhole = whole;
          pitchState.pitchTabTouched = true;
        }
        if (tuningRaw != pitchState.lastTuning ||
            (!pitchState.pitchTabTouched && command->opcode == 0xC4 && value != 0)) {
          codec::akao::Event ev;
          ev.tick = tick;
          ev.category = codec::akao::Category::Control;
          ev.opcode = 0xD8;
          ev.mnemonic = "Tuning";
          ev.operandBytes = 1;
          ev.raw[0] = static_cast<std::uint8_t>(static_cast<std::int8_t>(tuningRaw));
          ev.operand = tuningRaw;
          displayTarget->events.push_back(ev);
          pitchState.lastTuning = tuningRaw;
          pitchState.pitchTabTouched = true;
        }
        continue;
      }
      codec::akao::Event event;
      event.tick = tick;
      event.category = codec::akao::Category::Control;
      event.operandBytes = 1;
      switch (command->opcode) {
        case 0xC0:
          event.opcode = 0xAA;
          event.mnemonic = "Pan";
          event.operand = value;
          event.raw[0] = static_cast<std::uint8_t>(value);
          break;
        case 0xC1:
          event.opcode = 0xA3;
          event.mnemonic = "Volume";
          event.operand = value;
          event.raw[0] = static_cast<std::uint8_t>(value);
          break;
        case 0xD5:
          event.opcode = 0xA8;
          event.mnemonic = "Expression";
          event.operand = value;
          event.raw[0] = static_cast<std::uint8_t>(value);
          break;
        case 0xCA:
          event.opcode = 0xB5;
          event.mnemonic = "VibratoDepth";
          event.operand = value;
          event.raw[0] = static_cast<std::uint8_t>(value);
          break;
        default:
          continue;
      }
      displayTarget->events.push_back(event);
    }
  }
  for (auto& display : result.sequence.tracks) {
    std::stable_sort(display.events.begin(), display.events.end(), [](const auto& a, const auto& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.opcode == 0xA1 && b.opcode != 0xA1;
    });
    for (std::size_t i = 0; i < display.events.size(); ++i) {
      display.events[i].offset = static_cast<std::uint32_t>(i);
    }
  }
  // A 4/4 meter: RSEQ carries no meter command and every MM9 document is 4/4 in the SMF oracle, so the model
  // states the default explicitly (the rack/notation otherwise reports "no time signature").
  result.score.timing.meterMap.push_back({0, 4, 4});
  if (!result.sequence.tracks.empty()) {
    codec::akao::Event meter;
    meter.opcode = 0xFD;
    meter.category = codec::akao::Category::Control;
    meter.mnemonic = "TimeSignature";
    meter.tick = 0;
    meter.raw[0] = static_cast<std::uint8_t>(result.sequence.ppqn > 0 ? result.sequence.ppqn : 96);
    meter.raw[1] = 4;
    meter.operand = meter.raw[0];
    result.sequence.tracks.front().events.push_back(meter);
  }
  if (!result.sequence.tracks.empty() && !result.score.timing.tempoMap.empty()) {
    codec::akao::Track& host = result.sequence.tracks.front();
    const int ppqn = result.sequence.ppqn > 0 ? result.sequence.ppqn : 48;
    for (const auto& point : result.score.timing.tempoMap) {
      if (point.bpm <= 0.0) continue;
      constexpr double kFreqV1 = 0x43D1;
      constexpr double kClockPer8 = 33868800.0 / 8.0;
      const double periodValue = 65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8) * point.bpm / 60.0;
      if (periodValue < 1.0) continue;
      const auto period = static_cast<std::uint16_t>(std::min(65535.0, periodValue) + 0.5);
      if (period == 0) continue;
      codec::akao::Event event;
      event.opcode = 0xE8;
      event.category = codec::akao::Category::Tempo;
      event.mnemonic = "Tempo";
      event.tick = point.tick;
      event.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      event.raw[1] = static_cast<std::uint8_t>(period >> 8);
      event.operand = period;
      host.events.push_back(event);
    }
    std::stable_sort(host.events.begin(), host.events.end(), [](const auto& a, const auto& b) {
      return a.tick < b.tick;
    });
    for (std::size_t i = 0; i < host.events.size(); ++i) host.events[i].offset = static_cast<std::uint32_t>(i);
  }
  // VELOCITY IS A SIDE TABLE (docs/138 §4.6): the RSEQ note's byte is the source's velocity, keyed by the
  // display note event's final offset. Without it the Velocity tab is not built even though the notes carry it.
  for (const auto& display : result.sequence.tracks) {
    for (const auto& hubTrack : result.score.tracks) {
      if (hubTrack.id != static_cast<int>(display.offset)) continue;
      std::size_t velocityNoteIndex = 0;
      for (const auto& event : display.events) {
        if (event.opcode != 0x80 || velocityNoteIndex >= hubTrack.notes.size()) continue;
        const auto& note = hubTrack.notes[velocityNoteIndex++];
        const int velocity = std::clamp(static_cast<int>(std::lround(note.velocity * 127.0)), 1, 127);
        result.velocities.set(static_cast<std::uint8_t>(display.offset), event.offset, velocity);
      }
      break;
    }
  }
  result.report.push_back("projected " + std::to_string(result.noteCount) + " notes over " +
                          std::to_string(result.trackCount) + " track(s); " +
                          std::to_string(result.nativeMaterial->samples.size()) + " PCM sample(s) for the GC DSP engine");
  if (auto baked = codec::gc::bakeHubMaterialToAkaoBank(result.score, *result.nativeMaterial, programAdsrFields);
      baked.ok()) {
    result.bank = std::move(baked.value.bank);
    result.report.push_back("baked " + std::to_string(result.bank.articulationCount()) +
                            " articulation(s) (" + std::to_string(result.bank.samples.size()) +
                            " PSX-ADPCM bytes) for cross-driver playback and Convert Original");
  }
  return {.value = std::move(result)};
}

Result<std::vector<std::uint8_t>> buildWiiSetFromExtractedFolder(const std::filesystem::path& folder,
                                                                 std::string* error) {
  if (error != nullptr) error->clear();
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec)) {
    if (error != nullptr) *error = "not a directory: " + folder.string();
    return {.error = refuse(base::Code::UnsupportedValue, "Wii extracted contents need a folder")};
  }
  std::vector<std::filesystem::path> apps;
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (!entry.is_regular_file()) continue;
    std::string extension = entry.path().extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".app") apps.push_back(entry.path());
  }
  std::sort(apps.begin(), apps.end());
  for (const auto& app : apps) {
    std::ifstream in(app, std::ios::binary);
    if (!in) continue;
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    auto members = codec::wad::readU8(bytes);
    if (!members.ok()) continue;
    for (const auto& member : members.value) {
      std::string path = member.path;
      std::transform(path.begin(), path.end(), path.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (!path.ends_with(".brsar")) continue;
      if (!inBounds(bytes, member.offset, member.size)) continue;
      std::vector<std::uint8_t> set;
      set.reserve(12 + member.size);
      set.insert(set.end(), std::begin(kWiiSetMagic), std::end(kWiiSetMagic));
      auto appendU32 = [&set](std::uint32_t v) {
        set.push_back(static_cast<std::uint8_t>(v >> 24));
        set.push_back(static_cast<std::uint8_t>(v >> 16));
        set.push_back(static_cast<std::uint8_t>(v >> 8));
        set.push_back(static_cast<std::uint8_t>(v));
      };
      appendU32(kWiiSetVersion);
      appendU32(member.size);
      set.insert(set.end(), bytes.begin() + static_cast<std::ptrdiff_t>(member.offset),
                 bytes.begin() + static_cast<std::ptrdiff_t>(member.offset + member.size));
      return {.value = std::move(set)};
    }
  }
  if (error != nullptr) *error = "no U8 archive with a .brsar member in this folder's .app files";
  return {.error = refuse(base::Code::NoSequence, "no .brsar member found in the extracted contents")};
}

}  // namespace akseq::codec::wii
