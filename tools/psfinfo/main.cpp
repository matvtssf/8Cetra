// psfinfo — inspect PSF1 files and verify the M1 acceptance gate (G1).
//
//   psfinfo <file>            dump header, PS-X EXE fields, tags, `_lib` chain, flattened layout
//   psfinfo --verify <dir>    run gate G1 over every .minipsf/.psflib in a directory
//
// Gate G1 (docs/04-verification-and-testing.md 4.2):
//   * an unmodified file re-emits byte-for-byte
//   * a re-compressed file re-parses to the same program image and the same tags
//   * the `_lib` chain resolves, and the flattened image takes PC/SP from the deepest library
//     with every overlay landing inside the library's address range
//
// Exit codes: 0 pass, 1 gate failure, 2 usage/IO error, 3 fixtures absent (skipped, never "pass"),
//             4 `--disasm` output truncated by an explicit event cap (docs/20 20.10.1). Deliberately
//             NOT 3: 3 already means "skipped, not failed" tool-wide, and overloading it would let a
//             truncated dump be read as a skip - the very confusion 20.10.1 exists to remove.

#include "akseq/psf/psf_file.h"
#include "akseq/base/sha256.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/nds/nds_import.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/mml_seq.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_locate.h"
#include "akseq/codec/n64/n64_rom.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/codec/psx/sntp_import.h"
#include "akseq/codec/smd/smd_import.h"
#include "akseq/codec/psx/sony_seq_import.h"
#include "akseq/codec/snes/akao_snes_v1.h"
// Outside the AKSEQ_NO_CHIP guard: this tool builds without the chip, and the modulation-span analysis
// has no chip dependency.
#include "akseq/edit/modulation.h"
#include "akseq/play/akao_bank.h"
#include "akseq/view/piano_roll.h"
#ifndef AKSEQ_NO_CHIP
#include "akseq/play/player.h"
#endif
#include "akseq/edit/modulation.h"
#include "akseq/play/akao_bank.h"
#include "akseq/edit/song_edit.h"
#include "akseq/emu/mips.h"
#include "akseq/emu/machine.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq::psf;
namespace akao = akseq::codec::akao;
namespace emu = akseq::emu;

namespace {

int g_pass = 0;
int g_fail = 0;

// The two bank options, lifted out of argv before any mode sees it (see the pre-pass in main). They are
// properties of the BANK a mode renders through, not positional arguments of the mode, so `--render-bank`
// and `--ff4-dump` both read them and neither has to repeat them.
fs::path g_ff4RomPath;
fs::path g_ff4SpcPath;
// FF8 track consolidation: on by default (the static conversion's way to keep every part), turned off
// with `--ff8-no-merge` so the old drop-to-24 behaviour can be compared.
bool g_ff8NoMerge = false;
// The FF9 twin: `--ff9-no-merge`.
bool g_ff9NoMerge = false;

void pass(const std::string& what) {
  ++g_pass;
  std::printf("  [ ok ] %s\n", what.c_str());
}

void fail(const std::string& what, const std::string& why) {
  ++g_fail;
  std::printf("  [FAIL] %s -- %s\n", what.c_str(), why.c_str());
}

bool readAll(const fs::path& path, std::vector<std::uint8_t>& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const std::streamoff size = in.tellg();
  if (size < 0) return false;
  in.seekg(0);
  out.resize(static_cast<std::size_t>(size));
  if (size > 0) {
    in.read(reinterpret_cast<char*>(out.data()), size);
    if (in.gcount() != size) return false;
  }
  return true;
}

std::string lowered(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string hex32(std::uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08X", v);
  return buf;
}

void printTags(const Tags& tags) {
  std::printf("  tags        : %zu%s\n", tags.items.size(),
              tags.declaresUtf8 ? "  (utf8=1 declared)" : "  (no utf8 tag; raw bytes preserved)");
  for (const auto& [name, value] : tags.items) {
    std::printf("      %-12s = %s\n", name.c_str(), value.c_str());
  }
}

void printExe(const PsxExe& exe) {
  std::printf("      initial PC  : %s\n", hex32(exe.initialPc).c_str());
  std::printf("      text VMA    : %s\n", hex32(exe.textVma).c_str());
  std::printf("      text size   : %s%s\n", hex32(exe.textSize).c_str(),
              (exe.textSize % 2048 == 0) ? "  (multiple of 2048)" : "  (NOT a multiple of 2048)");
  std::printf("      initial SP  : %s\n", hex32(exe.initialSp).c_str());
  std::printf("      region      : %s\n", exe.region.empty() ? "(none)" : exe.region.c_str());
}

int info(const fs::path& path) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::printf("error: cannot read %s\n", path.string().c_str());
    return 2;
  }

  auto parsed = parse(bytes);
  if (!parsed.ok()) {
    std::printf("error: %s: %s\n", codeName(parsed.error.code), parsed.error.detail.c_str());
    return 1;
  }
  const Psf& psf = parsed.value;

  std::printf("file        : %s\n", path.filename().string().c_str());
  std::printf("size        : %zu bytes\n", bytes.size());
  std::printf("version     : 0x%02X%s\n", psf.header.version, psf.header.version == 1 ? " (PSF1)" : "");
  std::printf("reserved    : %u bytes\n", psf.header.reservedSize);
  std::printf("program     : %u compressed bytes\n", psf.header.programSize);
  std::printf("crc32       : %s (verified over the compressed program)\n", hex32(psf.header.crc32).c_str());
  std::printf("program out : %zu bytes decompressed\n", psf.exe.size());
  std::printf("tag section : %s\n", psf.hasTagSection ? "present" : "absent");

  auto exe = parseExe(psf.exe);
  if (exe.ok()) {
    std::printf("PS-X EXE    :\n");
    printExe(exe.value);
  } else {
    std::printf("PS-X EXE    : %s -- %s\n", codeName(exe.error.code), exe.error.detail.c_str());
  }

  printTags(psf.tags);

  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("`_lib` chain: %s -- %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }

  std::printf("`_lib` chain: %zu member(s), deepest first\n", chain.value.size());
  for (std::size_t i = 0; i < chain.value.size(); ++i) {
    auto memberExe = parseExe(chain.value[i].exe);
    std::printf("    [%zu] %s  program=%zu", i, i == 0 ? "(base)" : "(overlay)",
                chain.value[i].exe.size());
    if (memberExe.ok()) {
      std::printf("  vma=%s size=%s", hex32(memberExe.value.textVma).c_str(),
                  hex32(memberExe.value.textSize).c_str());
    }
    std::printf("\n");
  }

  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("flattened   : %s -- %s\n", codeName(program.error.code), program.error.detail.c_str());
    return 1;
  }
  std::printf("flattened   : %zu bytes, %s .. %s\n", program.value.image.size(),
              hex32(program.value.loadVma).c_str(), hex32(program.value.endVma).c_str());
  std::printf("              initial PC %s, initial SP %s (from the deepest library)\n",
              hex32(program.value.initialPc).c_str(), hex32(program.value.initialSp).c_str());
  return 0;
}

// A directory-taking mode was handed the wrong KIND of path.
//
// Returning 3 is correct - that is the SKIP code, and a skipped gate must never look like a pass - but
// the message used to read "fixture directory does not exist" whether the path was missing or was a
// FILE that plainly exists. That wording sent one investigation off after a nonexistent-file theory
// when the real mistake was passing a single song where a folder was wanted, and because the caller was
// filtering output, the SKIP line was never read at all. The two cases are now distinguished, because
// the fix for each is different.
int notADirectory(const fs::path& dir) {
  if (fs::exists(dir)) {
    std::printf("error: expected a DIRECTORY but this is a file: %s\n", dir.string().c_str());
    std::printf("      These modes census a whole collection - pass the FOLDER, not one song.\n");
  } else {
    std::printf("SKIP: directory does not exist: %s\n", dir.string().c_str());
    std::printf("      Fixtures are user-supplied and never committed (dossier D9).\n");
    std::printf("      Point the build at them with -DAKSEQ_FIXTURE_DIR=<dir>.\n");
  }
  std::printf("      A skipped gate is not a passing gate.\n");
  return 3;
}

int verify(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    return notADirectory(dir);
  }

  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    const std::string ext = lowered(entry.path().extension().string());
    if (ext == ".minipsf" || ext == ".psflib") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());

  if (files.empty()) {
    std::printf("SKIP: no .minipsf or .psflib fixtures in %s\n", dir.string().c_str());
    std::printf("      Fixtures are user-supplied and never committed (dossier D9).\n");
    std::printf("      A skipped gate is not a passing gate.\n");
    return 3;
  }

  std::printf("gate G1 over %zu file(s) in %s\n\n", files.size(), dir.string().c_str());

  for (const auto& file : files) {
    const std::string name = file.filename().string();
    const std::string ext = lowered(file.extension().string());
    std::printf("%s\n", name.c_str());

    std::vector<std::uint8_t> bytes;
    if (!readAll(file, bytes)) {
      fail(name, "cannot read file");
      continue;
    }

    auto parsed = parse(bytes);
    if (!parsed.ok()) {
      fail(name, std::string(codeName(parsed.error.code)) + ": " + parsed.error.detail);
      continue;
    }
    const Psf& psf = parsed.value;

    // --- G1a: an unmodified file re-emits byte-for-byte -------------------
    auto reemitted = serialize(psf, WriteOptions{true, 6});
    if (!reemitted.ok()) {
      fail(name, std::string("re-emit failed: ") + reemitted.error.detail);
    } else if (reemitted.value == bytes) {
      pass(name + ": byte-exact re-emit (" + std::to_string(bytes.size()) + " bytes)");
    } else {
      fail(name, "re-emit is " + std::to_string(reemitted.value.size()) + " bytes vs " +
                     std::to_string(bytes.size()) + " -- not byte-identical");
    }

    // --- G1b: re-compression preserves the program and the tags ----------
    auto recompressed = serialize(psf, WriteOptions{false, 6});
    if (!recompressed.ok()) {
      fail(name, std::string("re-compress failed: ") + recompressed.error.detail);
    } else {
      auto reparsed = parse(recompressed.value);
      if (!reparsed.ok()) {
        fail(name, std::string("re-compressed file does not re-parse: ") + reparsed.error.detail);
      } else if (reparsed.value.exe != psf.exe) {
        fail(name, "program image differs after re-compression");
      } else if (reparsed.value.tags.items != psf.tags.items) {
        fail(name, "tags differ after re-compression");
      } else {
        pass(name + ": re-compress round-trip (" + std::to_string(psf.program.size()) + " -> " +
             std::to_string(recompressed.value.size() - 16 - psf.reserved.size() -
                            psf.tagSection.size()) +
             " bytes)");
      }
    }

    if (ext != ".minipsf") continue;

    // --- G1c: `_lib` chain resolves and flattens correctly ---------------
    auto chain = loadChain(file);
    if (!chain.ok()) {
      fail(name, std::string("chain: ") + codeName(chain.error.code) + ": " + chain.error.detail);
      continue;
    }
    if (chain.value.size() < 2) {
      fail(name, "chain has " + std::to_string(chain.value.size()) +
                     " member(s); a MiniPSF needs at least its library");
      continue;
    }

    auto libExe = parseExe(chain.value.front().exe);
    auto program = flatten(chain.value);
    if (!program.ok()) {
      fail(name, std::string("flatten: ") + program.error.detail);
      continue;
    }

    const std::uint64_t libStart = libExe.value.textVma;
    const std::uint64_t libEnd = static_cast<std::uint64_t>(libExe.value.textVma) + libExe.value.textSize;
    auto overlayExe = parseExe(chain.value.back().exe);

    if (program.value.initialPc != libExe.value.initialPc ||
        program.value.initialSp != libExe.value.initialSp) {
      fail(name, "flattened PC/SP did not come from the deepest library");
    } else if (!overlayExe.ok()) {
      fail(name, std::string("overlay EXE: ") + overlayExe.error.detail);
    } else if (overlayExe.value.textVma < libStart ||
               static_cast<std::uint64_t>(overlayExe.value.textVma) + overlayExe.value.textSize > libEnd) {
      fail(name, "overlay " + hex32(overlayExe.value.textVma) + "+" + hex32(overlayExe.value.textSize) +
                     " falls outside the library range " + hex32(static_cast<std::uint32_t>(libStart)) +
                     ".." + hex32(static_cast<std::uint32_t>(libEnd)));
    } else {
      pass(name + ": chain=" + std::to_string(chain.value.size()) + ", image=" +
           std::to_string(program.value.image.size()) + " bytes, PC=" +
           hex32(program.value.initialPc) + ", overlay inside library range");
    }
  }

  std::printf("\n----------------------------------------\n");
  std::printf("G1: %d passed, %d failed\n", g_pass, g_fail);
  if (g_fail == 0) std::printf("G1 GREEN\n");
  return g_fail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// AKAO decoding (milestone M2)
// ---------------------------------------------------------------------------

// Interpret an event's operand bytes.
//
// The codec hands over raw bytes on purpose: several opcodes pack two or three independent
// fields rather than one value, so treating every operand pair as a little-endian word is wrong
// for many of them. Deciding the meaning is the consumer's job — here, and later the score layer.
std::string describeOperands(const akao::Event& e) {
  const std::uint8_t* r = e.raw.data();
  const std::uint16_t le16 = static_cast<std::uint16_t>(r[1] | (r[2] << 8));
  const unsigned len0 = r[0] == 0 ? 256u : r[0];  // 0 means 256 for every length field
  char buf[160];

  switch (e.opcode) {
    case 0xB4:  // Vibrato: delay, rate, type
    case 0xB8:  // Tremolo: delay, rate, type
      std::snprintf(buf, sizeof(buf), "delay %u  rate %u  type %u", r[0],
                    r[1] == 0 ? 256u : r[1], r[2]);
      break;
    case 0xBC:  // Pan LFO: rate, type
      std::snprintf(buf, sizeof(buf), "rate %u  type %u", r[0] == 0 ? 256u : r[0], r[1]);
      break;
    case 0xFD:  // Time signature: ticks per beat, beats per measure
      std::snprintf(buf, sizeof(buf), "ticksPerBeat %u  beatsPerMeasure %u", r[0], r[1]);
      break;
    case 0xA4:  // Pitch slide: length, semitones (signed)
      std::snprintf(buf, sizeof(buf), "length %u  semitones %d", len0,
                    static_cast<int>(static_cast<std::int8_t>(r[1])));
      break;
    case 0xA9:  // Expression fade: length, target
    case 0xAB:  // Pan fade
    case 0xDD:  // Vibrato depth fade
    case 0xDE:  // Tremolo depth fade
    case 0xDF:  // Pan LFO depth fade
    case 0xF7:  // Overlay volume balance fade
      std::snprintf(buf, sizeof(buf), "length %u  target %u", len0, r[1]);
      break;
    case 0xB0:  // ADSR decay rate and sustain level
      std::snprintf(buf, sizeof(buf), "decayRate %u  sustainLevel %u", r[0], r[1]);
      break;
    case 0xF4:  // Overlay voice on: primary and secondary program numbers
      std::snprintf(buf, sizeof(buf), "primary %u  secondary %u", r[0], r[1]);
      break;
    case 0xE9:  // Tempo fade: length, tempo
      std::snprintf(buf, sizeof(buf), "length %u  tempo %u", len0, le16);
      break;
    case 0xEB:  // Reverb depth fade: length, depth (signed)
      std::snprintf(buf, sizeof(buf), "length %u  depth %d", len0,
                    static_cast<int>(static_cast<std::int16_t>(le16)));
      break;
    case 0xEF:  // CPU-conditional jump: value, destination
      std::snprintf(buf, sizeof(buf), "value %u  target +0x%X", r[0], e.target);
      break;
    case 0xF0:  // Loop branch: count, destination
    case 0xF1:  // Loop break: count, destination
      std::snprintf(buf, sizeof(buf), "count %u  target +0x%X", len0, e.target);
      break;
    case 0xE8:  // Tempo
      std::snprintf(buf, sizeof(buf), "tempo %u", e.operand);
      break;
    case 0xEA:  // Reverb depth (signed 16-bit)
      std::snprintf(buf, sizeof(buf), "depth %d", e.signedOperand);
      break;
    case 0xEC:  // Drum kit on: a self-relative offset
      std::snprintf(buf, sizeof(buf), "relative 0x%X", e.signedOperand);
      break;
    case 0xFE:  // Measure marker
      std::snprintf(buf, sizeof(buf), "measure %u", e.operand);
      break;
    default:
      if (e.operandBytes == 0) {
        buf[0] = '\0';
      } else if (e.operandBytes == 1) {
        std::snprintf(buf, sizeof(buf), "value %u", e.operand);
      } else {
        std::snprintf(buf, sizeof(buf), "value %u (0x%X)", e.operand, e.operand);
      }
      break;
  }
  return buf;
}

// `--disasm` with no count passes this, so "no cap" cannot be confused with "cap of 0 events". The
// default used to be 48, which printed 624 of the Prelude's 4535 events (13.8%), ended "... 1074 more"
// and exited 0 - a partial dump that looked complete (docs/20 20.10.1).
constexpr std::size_t kNoEventLimit = static_cast<std::size_t>(-1);

// Load a MiniPSF, resolve its `_lib` chain, flatten the overlay, and decode the sequence.
int disasm(const fs::path& path, std::size_t maxEventsPerTrack) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s: %s\n", codeName(program.error.code), program.error.detail.c_str());
    return 1;
  }

  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s (at +0x%llX)\n", codeName(decoded.error.code),
                decoded.error.detail.c_str(),
                static_cast<unsigned long long>(decoded.error.offset));
    return 1;
  }
  const akao::Sequence& seq = decoded.value;

  std::printf("image       : %zu bytes at 0x%08X\n", program.value.image.size(),
              program.value.loadVma);
  std::printf("sequence    : +0x%X (vma 0x%08X)\n", seq.offset, seq.vma);
  std::printf("id / size   : %u / 0x%X\n", seq.id, seq.size);
  std::printf("reverb type : %u\n", seq.reverbType);
  std::printf("timestamp   : %s\n", akao::timestampText(seq).c_str());
  std::printf("ppqn        : %d\n", seq.ppqn);
  std::printf("track bits  : 0x%06llX -> %zu track(s)\n",
              static_cast<unsigned long long>(seq.trackBits), seq.tracks.size());

  std::size_t totalEvents = 0;
  std::size_t ended = 0;
  std::size_t loops = 0;
  std::size_t notesBeforeOctave = 0;
  for (const auto& track : seq.tracks) {
    totalEvents += track.events.size();
    if (track.reachedEnd) ++ended;
    if (track.loops) ++loops;
    notesBeforeOctave += track.notesBeforeOctave;
  }
  std::printf("events      : %zu   notes: %zu\n", totalEvents, seq.noteCount);
  std::printf("termination : %zu at EVENT_END, %zu at a loop point, %zu unresolved\n", ended, loops,
              seq.tracks.size() - ended - loops);
  if (notesBeforeOctave != 0) {
    std::printf("note        : %zu note(s) decoded before any Octave event "
                "(initial octave assumed 0)\n",
                notesBeforeOctave);
  }

  std::size_t cappedTracks = 0;
  std::size_t cappedEvents = 0;
  for (std::size_t ti = 0; ti < seq.tracks.size(); ++ti) {
    const akao::Track& track = seq.tracks[ti];
    std::printf("\ntrack %2zu  offset +0x%-5X events %-5zu endTick %-6d %s", ti + 1, track.offset,
                track.events.size(), track.endTick,
                track.reachedEnd ? "EVENT_END" : (track.loops ? "loops" : "unresolved"));
    if (track.loops) std::printf(" (returns to +0x%X)", track.loopPoint);
    std::printf("\n");

    const std::size_t shown = std::min(maxEventsPerTrack, track.events.size());
    for (std::size_t i = 0; i < shown; ++i) {
      const akao::Event& e = track.events[i];
      std::printf("    +0x%-5X op %02X  %-22s tick %-6d", e.offset, e.opcode, e.mnemonic, e.tick);
      switch (e.category) {
        case akao::Category::Note:
          std::printf("key %-3d dur %-3d d %d\n", e.key, e.duration, e.deltaTime);
          break;
        case akao::Category::Tie:
          std::printf("dur %-3d d %d\n", e.duration, e.deltaTime);
          break;
        case akao::Category::Rest:
          std::printf("d %d\n", e.deltaTime);
          break;
        case akao::Category::Jump:
        case akao::Category::Loop:
          // `LoopUntil` (0xC9) carries a COUNT, not a jump address, and printing `target` for the whole
          // Loop category hid it: every one of the 1225 in the FF7 set showed "+0x0" and could be read
          // as 256 (the 0-means-256 rule) when the field being printed was never the count at all.
          // A measurement that cannot show the number you need is not a measurement.
          if (e.opcode == 0xC9) {
            const unsigned count = e.operand == 0 ? 256u : static_cast<unsigned>(e.operand);
            std::printf("count %u%s\n", count, e.operand == 0 ? " (raw 0 means 256)" : "");
          } else {
            std::printf("target +0x%X\n", e.target);
          }
          break;
        default: {
          const std::string desc = describeOperands(e);
          std::printf("%s\n", desc.c_str());
          break;
        }
      }
    }
    if (track.events.size() > shown) {
      ++cappedTracks;
      cappedEvents += track.events.size() - shown;
      // Loud, because the old line ("... N more") was printed and then the tool returned 0, so a
      // capped dump was indistinguishable from a complete one by anything but reading every line.
      std::printf("    TRUNCATED   cap %zu, shown %zu, total %zu, hidden %zu\n", maxEventsPerTrack,
                  shown, track.events.size(), track.events.size() - shown);
    }
  }
  if (cappedTracks != 0) {
    std::printf(
        "\nTRUNCATED: %zu of %zu track(s) capped at %zu event(s) per track; %zu event(s) not shown.\n"
        "           Run `--disasm <file>` with NO count to dump every event, or `--disasm <file>"
        " <count>` with a larger count.\n",
        cappedTracks, seq.tracks.size(), maxEventsPerTrack, cappedEvents);
    return 4;
  }
  return 0;
}

int decodeDir(const fs::path& dir, bool verbose) {
  if (!fs::is_directory(dir)) {
    return notADirectory(dir);
  }

  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    if (lowered(entry.path().extension().string()) == ".minipsf") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  std::printf("gate M2 (AKAO decode) over %zu file(s) in %s\n\n", files.size(),
              dir.string().c_str());

  std::size_t passed = 0;
  std::size_t failed = 0;
  std::size_t allTracks = 0;
  std::size_t allEvents = 0;
  std::size_t allNotes = 0;
  std::size_t allEnded = 0;
  std::size_t allLoops = 0;

  for (const auto& file : files) {
    const std::string name = file.filename().string();

    auto chain = loadChain(file);
    if (!chain.ok()) {
      fail(name, std::string("chain: ") + codeName(chain.error.code) + ": " + chain.error.detail);
      continue;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      fail(name, std::string("flatten: ") + program.error.detail);
      continue;
    }
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) {
      fail(name, std::string("decode: ") + codeName(decoded.error.code) + ": " +
                     decoded.error.detail);
      continue;
    }

    const akao::Sequence& seq = decoded.value;
    std::size_t ended = 0;
    std::size_t loops = 0;
    std::size_t unresolved = 0;
    std::size_t events = 0;
    for (const auto& track : seq.tracks) {
      if (track.reachedEnd) ++ended;
      if (track.loops) ++loops;
      // Per track, not by sum. A track may legitimately BOTH loop and then reach an End - a
      // repeated phrase followed by a proper ending is ordinary AKAO - so `ended + loops` can
      // exceed the track count, and computing `tracks - ended - loops` then underflowed to
      // 18446744073709551612 and reported it as a failure. The real question is whether any single
      // track resolved by NEITHER route.
      if (!track.reachedEnd && !track.loops) ++unresolved;
      events += track.events.size();
    }

    allTracks += seq.tracks.size();
    allEvents += events;
    allNotes += seq.noteCount;
    allEnded += ended;
    allLoops += loops;

    // The M2 acceptance signal: every track must resolve, at EVENT_END or at a loop.
    if (unresolved != 0) {
      fail(name, std::to_string(unresolved) + " track(s) neither ended nor looped");
      continue;
    }

    ++passed;
    if (verbose) {
      std::printf("  [ ok ] %-46s tracks %2zu  events %5zu  notes %5zu  (%zu end, %zu loop)\n",
                  name.c_str(), seq.tracks.size(), events, seq.noteCount, ended, loops);
    }
  }

  std::printf("\n----------------------------------------\n");
  std::printf("files     : %zu decoded, %zu failed\n", passed, failed);
  std::printf("tracks    : %zu (%zu terminated at EVENT_END, %zu at a loop point)\n", allTracks,
              allEnded, allLoops);
  std::printf("events    : %zu\n", allEvents);
  std::printf("notes     : %zu\n", allNotes);
  if (failed == 0) std::printf("M2 DECODE GREEN\n");
  return failed == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Goldens and content digests (the M2 regression net)
//
// The full event stream is a transcription of the music, so it must never be committed
// (dossier D9). What *is* committable is a digest of it: 90 lines of hash and file name, no
// musical content. A digest change localises a decoding regression to one song, and the full
// dump can then be regenerated locally to diff.
// ---------------------------------------------------------------------------

namespace {

bool decodeOne(const fs::path& file, akao::Sequence& outSeq, std::string& outError) {
  auto chain = loadChain(file);
  if (!chain.ok()) {
    outError = std::string("chain: ") + codeName(chain.error.code) + ": " + chain.error.detail;
    return false;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    outError = "flatten: " + program.error.detail;
    return false;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    outError = std::string("decode: ") + codeName(decoded.error.code) + ": " + decoded.error.detail;
    return false;
  }
  outSeq = std::move(decoded.value);
  return true;
}

std::vector<fs::path> collectMiniPsf(const fs::path& dir) {
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    if (lowered(entry.path().extension().string()) == ".minipsf") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

}  // namespace

// How much of each sequence the decoded model actually determines.
//
// The decoder follows one arm of each conditional branch, so it does not reach code that only a
// conditional destination reaches (0xEF / 0xF0 / 0xF1). This measures the gap over the whole
// fixture set so it is a number we can act on, instead of a claim either way.
int coverage(const fs::path& dir, bool asGate) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    return 3;
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  std::size_t songs = 0;
  std::size_t totalTraced = 0;
  std::size_t totalReachable = 0;
  std::size_t totalStructural = 0;
  std::size_t totalUnknown = 0;
  std::size_t fullyModelled = 0;
  std::size_t worstGap = 0;
  std::string worstSong;

  std::printf("%-40s %8s %8s %8s %7s\n", "song", "traced", "reach", "gap", "cover");
  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program = flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) {
      std::printf("%-40s DECODE FAILED: %s\n", file.filename().string().c_str(),
                  decoded.error.detail.c_str());
      continue;
    }
    const auto report = akao::measureCoverage(program.value.image, decoded.value);

    ++songs;
    totalTraced += report.tracedBytes;
    totalReachable += report.reachableBytes;
    totalStructural += report.structuralBytes;
    totalUnknown += report.unknownReachable;
    if (report.unmodelledBytes() == 0) ++fullyModelled;
    if (report.unmodelledBytes() > worstGap) {
      worstGap = report.unmodelledBytes();
      worstSong = file.filename().string();
    }

    const double cover = report.reachableBytes == 0
                             ? 0.0
                             : 100.0 * static_cast<double>(report.tracedBytes) /
                                   static_cast<double>(report.reachableBytes);
    // Flushed per song: if a later song faults, we still know how far we got.
    std::printf("%-40s %8zu %8zu %8zu %6.1f%%\n", file.filename().string().c_str(),
                report.tracedBytes, report.reachableBytes, report.unmodelledBytes(), cover);
    std::fflush(stdout);
  }

  std::printf("\n--- totals over %zu song(s) ---\n", songs);
  std::printf("model-determined bytes : %zu\n", totalTraced);
  std::printf("reachable bytes        : %zu\n", totalReachable);
  std::printf("unmodelled (gap)       : %zu  (%.1f%% of reachable)\n",
              totalReachable - totalTraced,
              totalReachable == 0 ? 0.0
                                  : 100.0 * static_cast<double>(totalReachable - totalTraced) /
                                        static_cast<double>(totalReachable));
  std::printf("structural (index tbl) : %zu\n", totalStructural);
  std::printf("unknown reachable      : %zu\n", totalUnknown);
  std::printf("songs fully modelled   : %zu / %zu\n", fullyModelled, songs);
  if (!worstSong.empty()) {
    std::printf("largest gap            : %zu bytes (%s)\n", worstGap, worstSong.c_str());
  }

  if (!asGate) return 0;

  // As a gate this asserts the two properties that must hold, and one floor that catches a
  // regression in the walk. It deliberately does NOT assert the 21% gap is zero: the gap is a
  // known, measured limitation of the single-path walk, and pretending otherwise by weakening the
  // assertion is exactly what this project's verification plan forbids. When the decoder learns to
  // follow both arms, raise the floor to lock the improvement in.
  bool failed = false;
  if (songs == 0) {
    std::printf("FAIL: no song decoded\n");
    failed = true;
  }
  if (totalUnknown != 0) {
    std::printf("FAIL: %zu reachable byte(s) decode to an opcode with no established meaning\n",
                totalUnknown);
    failed = true;
  }
  if (totalReachable == 0) {
    std::printf("FAIL: no reachable bytes measured\n");
    failed = true;
  } else {
    const double tracedPercent =
        100.0 * static_cast<double>(totalTraced) / static_cast<double>(totalReachable);
    // Raised from 78% to 100% when the counted-loop walk was fixed. It can be exact now because
    // the model accounts for EVERY reachable byte of all 90 songs, with 0 unknown reachable
    // opcodes — so a floor below 100 would only hide a regression rather than tolerate a known
    // gap. The number is proof of the fix, not a hope: it was 21.2% unmodelled before.
    constexpr double kCoverageFloorPercent = 100.0;
    if (tracedPercent < kCoverageFloorPercent) {
      std::printf("FAIL: model coverage %.1f%% is below the %.1f%% floor\n", tracedPercent,
                  kCoverageFloorPercent);
      failed = true;
    } else {
      std::printf("PASS: coverage %.1f%% (floor %.1f%%), 0 unknown reachable opcode(s)\n",
                  tracedPercent, kCoverageFloorPercent);
    }
  }
  return failed ? 1 : 0;
}

int golden(const fs::path& dir, const fs::path& outDir) {
  if (!fs::is_directory(dir)) {
    return notADirectory(dir);
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  std::error_code ec;
  fs::create_directories(outDir, ec);
  if (ec) {
    std::printf("error: cannot create %s (%s)\n", outDir.string().c_str(), ec.message().c_str());
    return 2;
  }

  std::printf("writing event-stream goldens to %s\n\n", outDir.string().c_str());
  std::printf("NOTE: these files transcribe the music and must not be committed (dossier D9).\n"
              "      Commit the digest from --digest instead.\n\n");

  std::size_t written = 0;
  for (const auto& file : files) {
    akao::Sequence seq;
    std::string error;
    if (!decodeOne(file, seq, error)) {
      fail(file.filename().string(), error);
      continue;
    }
    std::string name = file.stem().string();
    for (char& c : name) {
      if (c == ':' || c == '/' || c == '\\' || c == '*') c = '_';
    }
    const fs::path out = outDir / (name + ".events.txt");
    std::ofstream stream(out, std::ios::binary | std::ios::trunc);
    if (!stream) {
      fail(file.filename().string(), "cannot write " + out.string());
      continue;
    }
    const std::string text = akao::toText(seq, true);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream.good()) {
      fail(file.filename().string(), "short write on " + out.string());
      continue;
    }
    ++written;
  }

  std::printf("\n----------------------------------------\n");
  std::printf("goldens : %zu written, %d failed\n", written, g_fail);
  return g_fail == 0 ? 0 : 1;
}

int digest(const fs::path& dir, const fs::path& reference) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    return 3;
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  // Compute a digest of the canonical event-stream text for every song.
  std::vector<std::pair<std::string, std::string>> computed;  // name -> hash
  std::size_t failed = 0;
  for (const auto& file : files) {
    akao::Sequence seq;
    std::string error;
    if (!decodeOne(file, seq, error)) {
      fail(file.filename().string(), error);
      ++failed;
      continue;
    }
    computed.emplace_back(file.filename().string(),
                          akseq::base::Sha256::hexOf(akao::toText(seq, true)));
  }

  if (reference.empty()) {
    std::printf("# AKAO decode digest - one SHA-256 per song over its canonical event stream.\n");
    std::printf("# Contains no musical content: hashes and file names only (dossier D9).\n");
    std::printf("# Regenerate against your own fixture set:\n");
    std::printf("#   psfinfo --digest <fixtureDir> tests/decode-digest.txt\n");
    for (const auto& [name, hash] : computed) {
      std::printf("%s  %s\n", hash.c_str(), name.c_str());
    }
    return failed == 0 ? 0 : 1;
  }

  // Bootstrap: if the reference does not exist, write it.
  if (!fs::exists(reference)) {
    std::ofstream out(reference, std::ios::binary | std::ios::trunc);
    if (!out) {
      std::printf("error: cannot create %s\n", reference.string().c_str());
      return 2;
    }
    out << "# AKAO decode digest - one SHA-256 per song over its canonical event stream.\n"
           "# Contains no musical content: hashes and file names only (dossier D9).\n"
           "# Regenerate:  psfinfo --digest <fixtureDir> tests/decode-digest.txt\n";
    for (const auto& [name, hash] : computed) out << hash << "  " << name << '\n';
    std::printf("created %s with %zu entries; re-run to verify\n", reference.string().c_str(),
                computed.size());
    return failed == 0 ? 0 : 1;
  }

  // Verify against the committed reference.
  std::map<std::string, std::string> expected;
  {
    std::ifstream in(reference);
    if (!in) {
      std::printf("error: cannot read %s\n", reference.string().c_str());
      return 2;
    }
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty() || line[0] == '#') continue;
      const std::size_t split = line.find("  ");
      if (split == std::string::npos) continue;
      expected[line.substr(split + 2)] = line.substr(0, split);
    }
  }

  std::printf("M2 digest check against %s\n\n", reference.string().c_str());
  for (const auto& [name, hash] : computed) {
    const auto it = expected.find(name);
    if (it == expected.end()) {
      fail(name, "not present in the reference digest");
    } else if (it->second != hash) {
      fail(name, "digest changed: " + it->second.substr(0, 16) + "... -> " + hash.substr(0, 16) +
                     "...  (regenerate the goldens locally and diff)");
    } else {
      pass(name + " " + hash.substr(0, 16) + "...");
    }
  }
  for (const auto& [name, hash] : expected) {
    bool present = false;
    for (const auto& [n, h] : computed) {
      if (n == name) {
        present = true;
        break;
      }
    }
    if (!present) fail(name, "in the reference digest but absent from the fixture set");
  }

  std::printf("\n----------------------------------------\n");
  std::printf("digest: %d matched, %d failed\n", g_pass, g_fail);
  if (g_fail == 0) std::printf("M2 GOLDEN DIGEST GREEN\n");
  return (g_fail == 0 && failed == 0) ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Reference emulator groundwork (milestone M3)
// ---------------------------------------------------------------------------

// Disassemble the driver from its entry point, and look for the idle self-branch the PSF spec
// documents. Both are cheap checks that the addresses the container gave us really hold code.
int mips(const fs::path& path, std::size_t count, std::uint32_t atAddress) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s: %s\n", codeName(program.error.code), program.error.detail.c_str());
    return 1;
  }

  // The entry point comes from the deepest library — the driver, not the song overlay.
  auto driver = parseExe(chain.value.front().exe);
  if (!driver.ok()) {
    std::printf("error: driver EXE: %s\n", driver.error.detail.c_str());
    return 1;
  }
  const std::uint32_t entryPc = (atAddress != 0) ? atAddress : driver.value.initialPc;

  std::printf("image       : %zu bytes at 0x%08X .. 0x%08X\n", program.value.image.size(),
              program.value.loadVma, program.value.endVma);
  std::printf("driver text : 0x%08X .. 0x%08X (%u bytes)\n", driver.value.textVma,
              driver.value.textVma + driver.value.textSize, driver.value.textSize);
  std::printf("initial PC  : 0x%08X\n", driver.value.initialPc);
  std::printf("disassembling from 0x%08X%s\n", entryPc,
              atAddress != 0 ? " (explicit address)" : "");

  if (entryPc < program.value.loadVma || entryPc >= program.value.endVma) {
    std::printf("error: entry PC is outside the flattened image\n");
    return 1;
  }

  const auto idleLoops = emu::findIdleLoops(program.value.image, program.value.loadVma);
  std::printf("idle loops  : %zu self-branch+nop pattern(s)%s\n", idleLoops.size(),
              idleLoops.empty() ? "" : "  (the pattern the PSF spec documents)");
  for (std::size_t i = 0; i < idleLoops.size() && i < 4; ++i) {
    std::printf("              0x%08X\n", idleLoops[i]);
  }
  // Reported separately from the idle loop, because the two are easy to confuse and the idle loop is
  // the one that carries meaning: it is the program PARKING and can never exit.
  //
  // This count is deliberately NOT called "wait loops". A short backward conditional branch is usually
  // just a small loop - FF7's driver has 125 of them - so most are ordinary code. What matters is that
  // they are distinguishable from the single idle loop, and that a reader who sees the PC stop at one
  // of these knows to look for the register it is waiting on rather than concluding the program ended.
  const auto backwardBranches = emu::findWaitLoops(program.value.image, program.value.loadVma);
  std::printf("short loops : %zu short backward conditional branch(es)  (ordinary loops, not the end)\n",
              backwardBranches.size());
  std::printf("              the IDLE loop above is the only one that means the program finished\n");

  std::printf("\ndisassembly:\n");
  const auto wordAt = [&program](std::uint32_t address) -> std::uint32_t {
    const std::size_t index = address - program.value.loadVma;
    const std::uint8_t* p = program.value.image.data() + index;
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
  };

  std::size_t biosCalls = 0;
  std::size_t syscalls = 0;
  std::size_t gteOps = 0;
  std::size_t illegal = 0;

  for (std::size_t i = 0; i < count; ++i) {
    const std::uint32_t address = entryPc + static_cast<std::uint32_t>(i * 4);
    if (address + 4 > program.value.endVma) break;
    const emu::Instruction insn = emu::decode(address, wordAt(address));

    std::printf("  0x%08X  %08X  %s", insn.address, insn.word, insn.text.c_str());
    if (insn.isBiosCall) {
      std::printf("        ; BIOS call");
      ++biosCalls;
    } else if (insn.isSyscall) {
      std::printf("        ; syscall");
      ++syscalls;
    } else if (insn.isGte) {
      std::printf("        ; GTE (out of scope)");
      ++gteOps;
    } else if (insn.isIllegal) {
      std::printf("        ; NOT a MIPS I instruction we expect here");
      ++illegal;
    } else if (insn.idle == emu::Idle::SelfBranch) {
      std::printf("        ; idle self-branch");
    }
    std::printf("\n");
  }

  std::printf("\nsummary over %zu instruction(s): %zu BIOS call(s), %zu syscall(s), %zu GTE, %zu unexpected\n",
              count, biosCalls, syscalls, gteOps, illegal);
  return 0;
}

// Enumerate the BIOS syscalls the driver depends on. This bounds the HLE BIOS surface: we do not
// need to emulate a PlayStation, only the kernel functions actually reached.
int bios(const fs::path& path) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s: %s\n", codeName(program.error.code), program.error.detail.c_str());
    return 1;
  }

  const auto stubs = emu::findBiosStubs(program.value.image, program.value.loadVma);
  std::map<std::pair<unsigned, unsigned>, unsigned> distinct;
  unsigned unknownFunctions = 0;
  for (const auto& stub : stubs) {
    if (!stub.functionKnown) ++unknownFunctions;
    ++distinct[{stub.vector, stub.function}];
  }

  std::printf("driver image : %zu bytes at 0x%08X\n", program.value.image.size(),
              program.value.loadVma);
  std::printf("BIOS stubs   : %zu found, %zu distinct vector/function pair(s)", stubs.size(),
              distinct.size());
  if (unknownFunctions != 0) std::printf(", %u with an unreadable function number",
                                         unknownFunctions);
  std::printf("\n\n");

  std::printf("  vector  function  thunks\n");
  std::printf("  ------  --------  ------\n");
  for (const auto& [key, count] : distinct) {
    std::printf("  0x%02X    0x%02X      %u\n", key.first, key.second, count);
  }

  std::printf("\nThese are the kernel calls the HLE BIOS must provide (dossier 2.6).\n");
  return 0;
}

// Run the driver on the reference machine. This is how we discover which kernel calls it really
// makes, as opposed to which ones the linker merely pulled in.
int runProgram(const fs::path& path, std::size_t maxInstructions, std::uint32_t peekAddress,
               std::uint32_t traceAddress, unsigned traceLimit) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s: %s\n", codeName(program.error.code), program.error.detail.c_str());
    return 1;
  }
  auto driver = parseExe(chain.value.front().exe);
  if (!driver.ok()) {
    std::printf("error: driver EXE: %s\n", driver.error.detail.c_str());
    return 1;
  }

  emu::Machine machine;
  machine.loadImage(program.value.image, program.value.loadVma);
  machine.setEntry(driver.value.initialPc, driver.value.initialSp);
  if (traceAddress != 0) machine.setTracePc(traceAddress, traceLimit);

  const emu::RunStats stats = machine.run(maxInstructions);

  std::printf("loaded      : %zu bytes at 0x%08X\n", program.value.image.size(),
              program.value.loadVma);
  std::printf("entry       : PC 0x%08X  SP 0x%08X\n", driver.value.initialPc,
              driver.value.initialSp);
  std::printf("executed    : %zu instructions, %zu cycles\n", stats.instructions, stats.cycles);
  std::printf("final PC    : 0x%08X\n", stats.finalPc);
  std::printf("stopped     : %s", stats.stopReason.c_str());
  if (stats.idleIterations != 0) std::printf(" (%zu idle iterations)", stats.idleIterations);
  std::printf("\n");
  std::printf("faults      : %zu unmapped read(s), %zu unmapped write(s), %zu unknown opcode(s)\n",
              stats.unmappedReads, stats.unmappedWrites, stats.unknownOpcodes);
  if (peekAddress != 0) {
    std::printf("peek 0x%08X : 0x%08X\n", peekAddress, machine.read32(peekAddress));
  }
  if (traceAddress != 0) {
    std::printf("trace 0x%08X (%zu hit(s), limit %u):\n", traceAddress, machine.traceLog().size(),
                traceLimit);
    for (const auto& line : machine.traceLog()) std::printf("  %s\n", line.c_str());
  }

  std::printf("syscalls    : %zu executed\n", machine.syscallCount());
  std::printf("DMA ch4     : %zu transfer(s), %zu halfword(s) into SPU RAM\n",
              machine.dmaTransfers(), machine.dmaWords());
  std::printf("VBlank      : %zu at %u Hz\n", machine.vblanks(), machine.refreshRate());
  std::printf("hot PCs     :\n");
  for (const auto& [address, count] : machine.hotPcs(8)) {
    std::printf("  0x%08X  %u sample(s)\n", address, count);
  }
  std::printf("interrupts  : %zu delivered, %zu callback delivery(s) skipped\n",
              machine.interruptDeliveries(), machine.callbackDeliveriesSkipped());
  if (machine.customExitStructure() != 0) {
    std::printf("exit struct : 0x%08X  (B0:0x19 SetCustomExitFromException)\n",
                machine.customExitStructure());
  }
  std::printf("I_STAT      : 0x%08X   I_MASK: 0x%08X\n", machine.iStat(), machine.iMask());
  std::printf("kernel events: %u live\n", machine.eventCount());
  for (unsigned i = 0; i < emu::Machine::kMaxEvents; ++i) {
    const std::uint32_t address = machine.eventAddress(i);
    if (address == 0) continue;
    std::printf("  EvCB 0x%08X  class=0x%08X status=0x%04X spec=0x%04X mode=0x%04X func=0x%08X\n",
                address, machine.read32(address), machine.read32(address + 4) & 0xFFFFu,
                machine.read32(address + 8) & 0xFFFFu, machine.read32(address + 12) & 0xFFFFu,
                machine.read32(address + 16));
  }

  // Which kernel calls were actually reached, and with what arguments? The arguments are how we
  // find out what the driver registered for rather than guessing.
  std::map<std::pair<unsigned, unsigned>, unsigned> hleHistogram;
  std::map<std::pair<unsigned, unsigned>, std::array<std::uint32_t, 4>> firstArgs;
  for (const auto& call : machine.hleCalls()) {
    const auto key = std::make_pair(static_cast<unsigned>(call.vector),
                                    static_cast<unsigned>(call.function));
    ++hleHistogram[key];
    if (firstArgs.find(key) == firstArgs.end()) {
      firstArgs[key] = {call.args[0], call.args[1], call.args[2], call.args[3]};
    }
  }
  std::printf("\nkernel calls : %zu total, %zu distinct\n", machine.hleCalls().size(),
              hleHistogram.size());
  if (!hleHistogram.empty()) {
    std::printf("  vector  func  calls   args on first call ($a0, $a1, $a2, $a3)\n");
    for (const auto& [key, count] : hleHistogram) {
      const auto& a = firstArgs[key];
      std::printf("  0x%02X    0x%02X  %5u   0x%08X 0x%08X 0x%08X 0x%08X\n", key.first, key.second,
                  count, a[0], a[1], a[2], a[3]);
    }
  }

  // SPU traffic: the raw material for the register-tap oracle (O-1).
  std::map<std::uint32_t, unsigned> spuWriteHistogram;
  std::map<std::uint32_t, unsigned> spuReadHistogram;
  for (const auto& access : machine.spuAccesses()) {
    if (access.isWrite) ++spuWriteHistogram[access.address];
    else ++spuReadHistogram[access.address];
  }
  std::printf("\nSPU reads   : %zu distinct register(s) polled\n", spuReadHistogram.size());
  unsigned readShown = 0;
  for (const auto& [address, count] : spuReadHistogram) {
    if (readShown++ >= 16) {
      std::printf("  ... %zu more\n", spuReadHistogram.size() - 16);
      break;
    }
    std::printf("  0x%08X  %u\n", address, count);
  }
  std::printf("\nSPU writes  : %zu total, %zu distinct register(s)\n",
              static_cast<std::size_t>(stats.spuWrites), spuWriteHistogram.size());
  // Did the driver install its own exception handler at the kernel vector? If nothing is there,
  // delivering an interrupt would vector into empty RAM, so this decides the approach.
  std::printf("\nexception vector 0x80000080 region:\n");
  unsigned nonZero = 0;
  for (unsigned i = 0; i < 32; ++i) {
    const std::uint32_t value = machine.read32(0x80000000u + i * 4);
    if (value != 0) ++nonZero;
  }
  if (nonZero == 0) {
    std::printf("  empty - the driver relies on the kernel's own handler (which we HLE)\n");
  } else {
    for (unsigned i = 0; i < 32; i += 4) {
      std::printf("  0x%08X: %08X %08X %08X %08X\n", 0x80000000u + i * 4,
                  machine.read32(0x80000000u + i * 4), machine.read32(0x80000000u + (i + 1) * 4),
                  machine.read32(0x80000000u + (i + 2) * 4), machine.read32(0x80000000u + (i + 3) * 4));
    }
  }

  // Non-SPU I/O traffic: DMA, timers, the interrupt controller. Tells us what hardware the driver
  // actually depends on, as opposed to what the linker pulled in.
  std::map<std::uint32_t, unsigned> ioWriteHistogram;
  std::map<std::uint32_t, unsigned> ioReadHistogram;
  for (const auto& access : machine.ioAccesses()) {
    if (access.isWrite) ++ioWriteHistogram[access.address];
    else ++ioReadHistogram[access.address];
  }
  std::printf("\nI/O reads   : %zu distinct register(s) polled\n", ioReadHistogram.size());
  unsigned ioReadShown = 0;
  for (const auto& [address, count] : ioReadHistogram) {
    if (ioReadShown++ >= 12) {
      std::printf("  ... %zu more\n", ioReadHistogram.size() - 12);
      break;
    }
    std::printf("  0x%08X  %u\n", address, count);
  }

  std::printf("\nI/O writes  : %zu total, %zu distinct register(s)\n",
              machine.ioAccesses().size(), ioWriteHistogram.size());
  unsigned ioShown = 0;
  for (const auto& [address, count] : ioWriteHistogram) {
    if (ioShown++ >= 20) {
      std::printf("  ... %zu more\n", ioWriteHistogram.size() - 20);
      break;
    }
    std::printf("  0x%08X  %u\n", address, count);
  }

  unsigned shown = 0;
  for (const auto& [address, count] : spuWriteHistogram) {
    if (shown++ >= 200) {
      std::printf("  ... %zu more\n", spuWriteHistogram.size() - 200);
      break;
    }
    std::printf("  0x%08X  %u\n", address, count);
  }
  return 0;
}

void usage() {
  // Every flag the tool accepts, grouped by what it is for. It listed nine of twenty-five, and the
  // README points users here to find the rest - so the gap was the difference between "the tool has
  // modes for this" and "nobody can discover them".
  std::printf(
      "psfinfo -- inspect PSF1 files, decode AKAO sequences, edit and export them\n"
      "\n"
      "INSPECT\n"
      "  psfinfo <file>                   header, PS-X EXE fields, tags, `_lib` chain, layout\n"
      "  psfinfo --disasm <file> [cap]    decode the AKAO sequence and dump the event stream; with no\n"
      "                                   `cap` every event is dumped. An explicit `cap` limits each\n"
      "                                   track and, if it bites, prints TRUNCATED and exits 4\n"
      "  psfinfo --pianoroll <file> [out] write an SVG piano roll for one song\n"
      "  psfinfo --histogram <dir>        opcode census over the whole collection\n"
      "  psfinfo --gaps <file>            bytes the decoder never reaches\n"
      "  psfinfo --vibrato <dir>          vibrato operand census (0xB4, 0xB5, 0xB6, 0xDD)\n"
      "  psfinfo --modulation <dir>       modulation spans: where vibrato/tremolo is on\n"
      "  psfinfo --bank <file>            every articulation: start, loop, size, key, ADSR\n"
      "  psfinfo --voice-trace <file> <fromSec> <toSec> [maxRows]\n"
      "                                   every note the PLAYER keys on in the window: track, tick,\n"
      "                                   seconds, frame, program, the articulation index it selects,\n"
      "                                   that articulation's spuStart/spuLoop, key and hold. This does\n"
      "                                   not identify anything by name - it reports what the player\n"
      "                                   plays, which is the question a name cannot answer.\n"
      "  psfinfo --drums <dir|file>       drum-kit census (0xEC); a single FILE prints every record of\n"
      "                                   every kit with the pitch the Player uses, a directory prints\n"
      "                                   the census\n"
      "  psfinfo --loops <dir>            counted-loop census (0xC9)\n"
      "  psfinfo --spu <file>             sample-bank and SPU state summary\n"
      "  psfinfo --tempo <dir>            the per-song tempo map\n"
      "  psfinfo --coverage <dir>         how much of each sequence the model explains\n"
      "  psfinfo --digest <dir> [ref]     content digest per song; verifies against [ref] if given\n"
      "  psfinfo --golden <dir> <out>     per-song event-stream dumps (do NOT commit these)\n"
      "\n"
      "GATES (exit 1 on failure)\n"
      "  psfinfo --verify <dir>           G1: container round-trip over every file\n"
      "  psfinfo --decode <dir>           M2: AKAO decode over every .minipsf\n"
      "  psfinfo --coverage-gate <dir>    decode coverage against the floor\n"
      "\n"
      "AUDIO\n"
      "  psfinfo --render <file> [out.wav] [maxSeconds] [noloop] [rateHz] [muteMaskHex]\n"
      "  psfinfo --psx-import <file>       PlayStation non-AKAO import report (FF5 PSX / FF1 Origins Sony\n"
      "                                   SEQ+VAB; FF6 PSX / Chrono Trigger PSX TOSE SNTp): family, game,\n"
      "                                   tracks/notes/programs/samples and the conversion diagnostics\n"
      "  psfinfo --psx-render <file> [out.wav] [seconds] [rateHz]\n"
      "                                   render a PlayStation non-AKAO song through the real Player and the\n"
      "                                   song's synthesized bank; prints peak/RMS and writes the WAV.\n"
      "  psfinfo --xg-import <file>       Xenogears SMD/WDS import report: tracks, notes, banks,\n"
      "                                   programs/samples, effects carried and what was dropped\n"
      "  psfinfo --xg-render <file> [out.wav] [seconds] [rateHz]\n"
      "                                   render a Xenogears song through the real Player and its own\n"
      "                                   WDS sample bank; prints peak/RMS and writes the WAV.\n"
      "  psfinfo --nds-import <file> [record]\n"
      "                                   Nintendo DS Nitro (2SF/.mini2sf) import report: game, SDAT\n"
      "                                   census, tracks/notes, bank articulations/samples, effects\n"
      "                                   carried and what was reported/dropped. <record> overrides the\n"
      "                                   .mini2sf overlay for a bare .2sflib library.\n"
      "  psfinfo --nds-tracks <file> [record]\n"
      "                                   the imported model's per-track event/note/end/loop table.\n"
      "  psfinfo --n64-import <dir|file> [seq]\n"
      "                                   Nintendo 64 product route: build the set image from an extracted\n"
      "                                   directory (sections 167.2.8/167.8.3), or accept a set image, or\n"
      "                                   recognise a raw ROM container; import the selected sequence through\n"
      "                                   the full decoder + bank + model mapper and print the sequence/bank\n"
      "                                   census, the model summary and every report line.\n"
      "                                   Exit 0 import, 1 named refusal, 2 usage/IO, 3 absent path; a\n"
      "                                   recognised raw ROM names the N5 locator gap instead of faking an\n"
      "                                   import (docs/168 N4b).\n"
      "  psfinfo --n64-tracks <file> [sm64|oot|mm]\n"
      "                                   decode ONE Nintendo 64 Audioseq / Music-Macro-Language blob\n"
      "                                   (a .m64 from SM64 or a .aseq from Zelda64) and print its channel,\n"
      "                                   layer, command, note and tempo census plus every decode\n"
      "                                   diagnostic (docs/165 section 6, docs/166 section 5, docs/168 N1).\n"
      "  psfinfo --n64-render <dir|file> [seq] [out.wav] [seconds] [rateHz]\n"
      "                                   render an N64 song through the real Player and the set's transcoded\n"
      "                                   bank (docs/168 section 168.6 item 1, the audible N3 check): prints\n"
      "                                   peak/RMS and a PCM checksum, writes the WAV when a path is given,\n"
      "  psfinfo --n64-sfx <dir|file> <row|index> [out.wav] [seconds]\n"
      "                                   decode ONE sound-effect catalogue row (id, display name or index)\n"
      "                                   through the ordinary importer, print its carried bend events and\n"
      "                                   the bank rows' stored rate / unity key, then fall into the same\n"
      "                                   render route as --n64-render (the 2026-11-10 audit's seam).\n"
      "                                   and exits 1 if the song is empty, the bank is EMPTY or the render\n"
      "                                   is silent.\n"
      "  psfinfo --nds-instruments <file> [record]\n"
      "                                   the source SBNK instruments the Instruments tab draws: one row\n"
      "                                   per instrument record with its key-map regions (range -> transcode\n"
      "                                   sample id) and drum records.\n"
      "  psfinfo --nds-render <file> [out.wav] [seconds] [rateHz]\n"
      "                                   render a DS song through the real Player and the song's own\n"
      "                                   transcoded PSX-ADPCM bank; prints peak/RMS, writes the WAV.\n"
      "  psfinfo --ff8-import <file>       FF8 (VERSION_3_1) import report: tracks/notes/programs/samples\n"
      "                                    --ff8-no-merge disables FF8 track consolidation\n"
      "  psfinfo --ff8-sample-map <file>   the import's source-sample identity table as TSV: the real FF8\n"
      "                                   driver's SSA/LSA addresses next to the synthesized bank's own, so a\n"
      "                                   PSF-SPU-Player register trace can be matched to samples\n"
      "  psfinfo --ff8-render <file> [out.wav] [seconds] [rateHz]\n"
      "                                   render an FF8 song through the real Player and the synthesized\n"
      "                                   FF8 bank; prints peak/RMS and writes the WAV. Exits 1 if silent.\n"
      "  psfinfo --ff9-import <file>       FF9 (VERSION_3_2) import report: tracks/notes/programs/samples\n"
      "                                    --ff9-no-merge disables FF9 track consolidation\n"
      "  psfinfo --ff9-sample-map <file>   the import's source-sample identity table as TSV: the real FF9\n"
      "                                   driver's SSA/LSA addresses next to the synthesized bank's own, so a\n"
      "                                   PSF-SPU-Player register trace can be matched to samples\n"
      "  psfinfo --ff9-render <file> [out.wav] [seconds] [rateHz]\n"
      "                                   render an FF9 song through the real Player and the synthesized\n"
      "                                   FF9 bank; prints peak/RMS and writes the WAV. Exits 1 if silent.\n"
      "  psfinfo --ff9-library <dir>      the FF9 sound-library census: arts, samples, unique sample\n"
      "                                   payloads/bytes after content dedupe (docs/75), one TSV line per\n"
      "                                   document plus the corpus totals on stderr.\n"
      "  psfinfo --ff9-extract-base <song.psf> <out.bin> [bytes]\n"
      "                                   write the FF9 driver text (default 0xF0000) from a real FF9\n"
      "                                   document, so the FF9 output driver can compose a self-contained\n"
      "                                   PSF from the user's own data (docs/83 section 6).\n"
  "                                   muteMaskHex solos: bit N set MUTES track N, and tracks are\n"
  "                                   1-based, so 3FFD silences every track except the first (e.g.\n"
  "                                   Tifa's Theme's program-46 flute) and FFFFFFFE silences all but\n"
  "                                   track 0. Used to compare one instrument against a single-track\n"
  "                                   reference recording instead of against the full mix.\n"
"  psfinfo --audition <file> <outdir> [secondsPerNote]\n"
"  psfinfo --audition-raw <file> <outdir>\n"
"                                   the same articulations as SAMPLES: each decoded ONE PASS and\n"
"                                   stopped at its end flag - no loop, no ADSR, no transposition, no\n"
"                                   rate conversion, 44100 Hz, first stored sample first. This is the\n"
"                                   one to compare an independent decoder against; manifest.tsv\n"
"                                   gains a sampleCount column.\n"
"                                   render every bank articulation to its own WAV + manifest.tsv\n"
      "                                   render to WAV, honouring the file's length and fade\n"
      "\n"
      "SAMPLE BANK REPLACE (SNES BRR -> PlayStation SPU ADPCM)\n"
      "  --ff4-bank <ff4-rom.sfc>         build the bank the modes below render through, from an FF4\n"
      "                                   ROM's instrument samples, and print every articulation with\n"
      "                                   its measured round-trip SNR in dB\n"
      "  --ff4-spc <song.spc>             restrict that bank to the samples the given SPC snapshot had\n"
      "                                   actually loaded (an SPC holds only what its song uploaded)\n"
      "  psfinfo --ff4-dump <outdir>      the bank itself: every instrument as _brr.wav (the SNES decode,\n"
      "                                   32000 Hz), _44k.wav (resampled), _spu.wav (the bank's own ADPCM\n"
      "                                   decoded back, 44100 Hz), and manifest.tsv with per-instrument\n"
      "                                   SNR, worst sample error and loop figures\n"
      "  psfinfo --render-bank <song.minipsf> [out.wav] [seconds] [rateHz]\n"
      "                                   render an FF7 song THROUGH that bank, so an FF7 sequence is\n"
      "                                   heard with FF4 samples. Reports peak/RMS/notes and writes the\n"
      "                                   WAV. ProgramChange N selects articulation N %% count, which is\n"
      "                                   the driver's own rule; it is printed rather than hidden.\n"
      "\n"
      "FF4 ECHO -> PSX REVERB\n"
      "  psfinfo --ff4-echo <song.spc> [delayMs]\n"
      "                                   read one FF4 song's echo TWO ways - the DSP registers the\n"
      "                                   snapshot carries and the D4/D5 commands in its sequence - and\n"
      "                                   print what reaches the PlayStation side as a two-column\n"
      "                                   table: volume -> 0xEA depth, delay -> nearest reverb preset,\n"
      "                                   feedback and the FIR set -> NOT CONVERTED, with the reason and\n"
      "                                   the millisecond error. The preset table it chooses from is\n"
      "                                   printed under it, so the choice can be checked rather than\n"
      "                                   trusted. The S-DSP echo is one FIR-filtered delay line; the PSX\n"
      "                                   reverb is a comb/all-pass network, so this is an approximation\n"
      "                                   and the table says which way it errs.\n"
      "\n"
      "EDIT (writes to <out>; put it beside the source, because a MiniPSF's `_lib` must sit next to\n"
      "      it and a file that cannot find its library does not load)\n"
      "  psfinfo --transpose <in> <semitones> <out>\n"
      "                                   move every track\n"
      "  psfinfo --set-meter <in> <numerator> <denominator> <out>\n"
      "                                   set the time signature\n"
      "  psfinfo --set-tempo <in> <bpm> <out>\n"
      "                                   set the tempo\n"
      "  psfinfo --edit-note <in> <track> <event> add <key> <out>\n"
      "  psfinfo --edit-note <in> <track> <event> del <out>\n"
      "  psfinfo --edit-note <in> <track> <event> key <newKey> <out>\n"
      "                                   insert or delete a note\n"
      "\n"
      "DRIVER GROUNDWORK (M3)\n"
      "  psfinfo --mips <file> [n] [at]   disassemble the driver\n"
      "  psfinfo --bios <file>            the BIOS syscalls the driver depends on\n"
      "  psfinfo --run <file> [n]         run the driver on the reference machine\n"
      "\n"
      "  --verbose                        more detail, where a mode has any\n"
      "  --help                           this text\n\n"
      "Exit codes: 0 pass, 1 gate failure, 2 usage/IO error, 3 fixtures absent (skipped),\n"
      "            4 --disasm truncated by an explicit event cap (see docs/20 20.10.1)\n");
}

}  // namespace

// Render one song as an SVG piano roll. This is the first output in the project a human can
// simply look at, and it needs no toolkit decision and no window: the dossier's Flutter-vs-JUCE
// question (OQ-1) is still open pending the Japanese IME test, and this deliberately does not
// pre-empt it.
//
// D9: the result is a rendering of the music. Never commit it; write it under out/ or build-*/.
int pianoRoll(const fs::path& path, const fs::path& outPath) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }

  akseq::view::PianoRollOptions options;
  options.title = path.filename().string();
  const std::string svg = akseq::view::renderPianoRollSvg(decoded.value, options);

  if (outPath.empty()) {
    std::fwrite(svg.data(), 1, svg.size(), stdout);
    return 0;
  }
  std::ofstream out(outPath, std::ios::binary);
  if (!out) {
    std::printf("error: cannot write %s\n", outPath.string().c_str());
    return 1;
  }
  out.write(svg.data(), static_cast<std::streamsize>(svg.size()));
  std::printf("wrote %s (%zu bytes) from %s\n", outPath.string().c_str(), svg.size(),
              path.filename().string().c_str());
  return 0;
}

// Render a song to a WAV file through the SPU engine, and report whether it actually contains
// audio. Written for verification: "it produced a file" is not evidence, so this measures peak and
// RMS and fails if the result is silent.
#ifndef AKSEQ_NO_CHIP
// `rate` exists because the app plays at 48000 and this tool rendered at 44100, so the two were never
// compared on the thing the user hears: PITCH. A bank path that ignored the output rate was therefore
// correct here and 147 cents sharp in the application, and no test or tool could see it. Rendering the
// same song at both rates and measuring the fundamental of the same passage is the check.
int renderSong(const fs::path& path, const fs::path& outPath, double maxSeconds, bool loop = true,
               unsigned rate = 44100, std::uint64_t mutedTracks = 0) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }

  akseq::play::PlayerOptions options;
  // Needed for the drum kits (0xEC), which live in the sequence overlay rather than the bank.
  options.image = program.value.image;
  // Use the real FF7 sample bank when the flatten chain produced one. This is the difference
  // between "the right notes at the right times" and "FF7".
  if (auto bank = akseq::play::AkaoBank::find(program.value.image)) {
    options.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*bank));
    std::printf("bank        : FF7  dest=0x%04X size=%u  %zu articulation(s)\n",
                options.bank->spuDest, options.bank->sampleSize,
                options.bank->articulationCount());
    for (std::size_t i = 0; i < std::min<std::size_t>(3, options.bank->articulationCount()); ++i) {
      const auto& a = options.bank->articulations[i];
      std::printf("              art %zu start=0x%05X loop=0x%05X unityKey=%d fine=%d\n", i,
                  a.spuStart, a.spuLoop, a.unityKey, a.fineTuneCents);
    }
  } else {
    std::printf("bank        : preview (no AKAO sample bank located)\n");
  }
  options.loop = loop;
  // THE RATE THE PLAYER RENDERS AT, and therefore the rate the pitch register is normalised against.
  // Left at the PlayerOptions default (44100) this tool cannot reproduce a 48000-only fault.
  options.sampleRate = rate;
  // The file's own playback window, so the tool renders what the app actually plays rather than a
  // different, longer song. All 90 FF7 songs declare a `length` and 80 declare a `fade`.
  if (auto tag = chain.value.back().tags.find("length"); tag) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.playbackSeconds = *parsed;
  }
  if (auto tag = chain.value.back().tags.find("fade"); tag) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.fadeSeconds = *parsed;
  }
  if (options.playbackSeconds > 0.0) {
    std::printf("window      : %.1f s + %.1f s fade = %.1f s\n", options.playbackSeconds,
                options.fadeSeconds, options.playbackSeconds + options.fadeSeconds);
  }
  akseq::play::Player player(decoded.value, options);
  // SOLO, so a measurement can be made against a single-instrument reference recording. The full mix
  // and a soloed track are different signals, and comparing them measures the mixer rather than the
  // instrument - which is exactly how a vibrato comparison ended up with a 440 Hz note against a
  // 233 Hz one. Muting every track but one is what the app's Solo button does.
  if (mutedTracks != 0) {
    player.setMutedTracks(mutedTracks);
    std::printf("solo        : track mask 0x%016llX muted (all other tracks audible)\n",
                static_cast<unsigned long long>(mutedTracks));
  }
  std::printf("loop        : %s", player.hasLoop() ? "yes" : "no counted loop");
  if (player.hasLoop()) {
    std::printf("  ticks %d..%d  (%s)", player.loopStartTick(), player.loopEndTick(),
                player.looping() ? "on" : "off");
  }
  std::printf("\n");
  const double ppqn = decoded.value.ppqn > 0 ? decoded.value.ppqn : 48.0;
  const double ticksPerSecond = player.effectiveBpm() * ppqn / 60.0;

  const double seconds = std::max(0.0, std::min(player.totalSeconds(), maxSeconds));
  const std::size_t total = static_cast<std::size_t>(seconds * static_cast<double>(rate));
  std::vector<std::int16_t> pcm(total * 2, 0);

  // Render a second at a time and print the cursor, so the timing is checkable rather than
  // asserted: after N seconds of audio the position must be N seconds and N * ticksPerSecond ticks.
  const std::size_t chunk = rate;
  std::size_t done = 0;
  std::printf("timing      : %.3f ticks/s  (%.1f bpm, ppqn %.0f, %.1f s total)\n", ticksPerSecond,
              player.effectiveBpm(), ppqn, player.totalSeconds());
  std::printf("  audio-pos   ticks     cues   notes      ms\n");
  while (done + chunk <= total) {
    const auto sliceStart = std::chrono::steady_clock::now();
    player.render(pcm.data() + done * 2, chunk);
    const auto sliceEnd = std::chrono::steady_clock::now();
    done += chunk;
    const double ticks = player.positionSeconds(rate) * ticksPerSecond;
    // The wall time for this one second of audio. A column that is flat and then spikes names the
    // moment an expensive operation happens, which reading the code did not.
    const double ms = std::chrono::duration<double, std::milli>(sliceEnd - sliceStart).count();
    std::printf("  %7.3fs  %8.1f  %6llu  %5llu  %7.1f\n", player.positionSeconds(rate), ticks,
                static_cast<unsigned long long>(player.cuesApplied()),
                static_cast<unsigned long long>(player.notesTriggered()), ms);
  }
  if (done < total) {
    player.render(pcm.data() + done * 2, total - done);
    done = total;
  }

  std::printf("notes       : %llu, of which drum kit : %llu  (%zu kit(s) parsed)\n",
              static_cast<unsigned long long>(player.notesTriggered()),
              static_cast<unsigned long long>(player.drumNotesTriggered()), player.drumKitsFound());
  std::printf("loop wraps  : %llu\n", static_cast<unsigned long long>(player.loopCount()));

  long long peak = 0;
  long long nonzero = 0;
  double sumSquares = 0.0;
  for (const std::int16_t sample : pcm) {
    const long long magnitude = sample < 0 ? -static_cast<long long>(sample) : sample;
    if (magnitude > peak) peak = magnitude;
    if (sample != 0) ++nonzero;
    sumSquares += static_cast<double>(sample) * static_cast<double>(sample);
  }
  const double rms = pcm.empty() ? 0.0 : std::sqrt(sumSquares / static_cast<double>(pcm.size()));
  const double rendered = static_cast<double>(pcm.size() / 2) / static_cast<double>(rate);

  std::printf("rendered    : %s\n", path.filename().string().c_str());
  std::printf("frames      : %zu stereo (%.2f s at %u Hz)\n", pcm.size() / 2, rendered, rate);
  std::printf("peak        : %lld / 32767\n", peak);
  std::printf("rms         : %.1f\n", rms);
  std::printf("non-zero    : %lld sample(s) (%.1f%%)\n", nonzero,
              pcm.empty() ? 0.0 : 100.0 * static_cast<double>(nonzero) / static_cast<double>(pcm.size()));

  if (!outPath.empty()) {
    if (!akseq::play::writeWav(outPath.string(), pcm, rate)) {
      std::printf("error: cannot write %s\n", outPath.string().c_str());
      return 1;
    }
    std::printf("wrote       : %s\n", outPath.string().c_str());
  }

  if (pcm.empty() || peak == 0) {
    std::printf("FAIL: rendered audio is silent\n");
    return 1;
  }
  std::printf("PASS: audio produced\n");
  return 0;
}

// =============================================================================
// FF4 ECHO -> PSX REVERB
// =============================================================================
//
// The user asked for the SNES echo to be converted "to the playstation equivalent ... if possible", and
// said plainly that he did not know how that would map. This mode is the answer as numbers rather than
// prose: it reads the echo out of a real FF4 snapshot TWO ways - the DSP registers the driver left behind
// and the D4/D5 commands in the song's own sequence - and prints, side by side, what reaches the PSX side
// and what cannot.
//
// It is a REPORT, not a converter: `codec::snes::psxReverbFromEchoDelay` is the one function that maps, and this
// calls it rather than restating its arithmetic, so a reader can check the table against the code.
//
// The snapshot is the authority for the registers (a .spc stores the 128 DSP registers at file offset
// 0x10100); the sequence commands are the authority for the per-song volume, which overrides whatever the
// driver left in EVOL. Both are printed, because they can disagree and the disagreement is information.
int ff4EchoReport(const fs::path& path, double delayOverrideMs) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::printf("error: cannot read %s\n", path.string().c_str());
    return 2;
  }
  auto spc = akseq::codec::snes::loadSpc(bytes);
  if (!spc.ok()) {
    std::printf("error: %s is not a usable .spc: %s\n", path.string().c_str(),
                spc.error.detail.c_str());
    return 2;
  }
  const auto& dsp = spc.value.dsp;

  // The S-DSP's register map, as the driver's own writes leave it, and EVERY OFFSET HERE IS THE ONE THE
  // HARDWARE USES rather than the one that looked plausible:
  //
  //   $0D EFB   echo feedback, 7-bit
  //   $2C EVOL  echo volume, left (signed 8-bit)   $3C right
  //   $6C FLG   bit 5 set means echo WRITE DISABLED, so echo is ON when the bit is CLEAR
  //   $6D ESA   echo buffer start page (208 = 0xD000 here)
  //   $7D EDL   echo delay, LOW NIBBLE ONLY, in 16 ms units
  //   $0F,$1F,...,$7F  the eight FIR coefficients
  //
  // $4D IS EON - the per-voice echo enable mask - and its low nibble is 15 in 37 of the 67 FF4
  // snapshots, which is very easy to mistake for "EDL 15 = 240 ms". It is not the delay, and reading it
  // as one is how a measurement said 240 ms when the answer is 80 ms in 67 of 67.
  const std::uint8_t flg = dsp[0x6C];
  const std::uint8_t edl = static_cast<std::uint8_t>(dsp[0x7D] & 0x0Fu);
  const std::uint8_t efb = static_cast<std::uint8_t>(dsp[0x0D] & 0x7Fu);
  const std::uint8_t evolL = dsp[0x2C];
  const std::uint8_t evolR = dsp[0x3C];
  const std::uint8_t esa = dsp[0x6D];
  const bool echoEnabled = (flg & 0x20u) == 0;  // bit 5 SET disables echo write
  const double delayMs = edl * 16.0;
  const double delay = delayOverrideMs > 0.0 ? delayOverrideMs : delayMs;

  std::printf("ff4 echo    : %s\n", path.filename().string().c_str());
  std::printf("  snapshot  : FLG 0x%02X echo %s, EDL %u = %.1f ms, EFB %u of 127 (%.1f%%), EVOL %u/%u, "
              "ESA %u, FIR", flg, echoEnabled ? "ENABLED" : "disabled", edl, delayMs, efb,
              100.0 * static_cast<double>(efb) / 127.0, evolL, evolR, esa);
  for (int i = 0; i < 8; ++i) std::printf(" %d", static_cast<int>(dsp[0x0F + i * 0x10]));
  std::printf("\n");

  // The per-song commands. D4 is the echo volume and D5 is (feedback, FIR coefficient-set index); the
  // same pair the comparison below is made from.
  auto song = akseq::codec::snes::decodeSpcSong(bytes);
  if (!song.ok()) {
    std::printf("error: cannot decode the song in %s: %s\n", path.string().c_str(),
                song.error.detail.c_str());
    return 2;
  }
  int lastVolume = -1;
  int lastFeedback = -1;
  int lastFir = -1;
  std::size_t d4Count = 0;
  std::size_t d5Count = 0;
  std::size_t echoOn = 0;
  std::size_t echoOff = 0;
  for (const auto& track : song.value.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xD4) {
        ++d4Count;
        lastVolume = event.raw[0];
      } else if (event.opcode == 0xD5) {
        ++d5Count;
        lastFeedback = event.raw[0];
        lastFir = event.raw[1];
      } else if (event.opcode == 0xEA) {
        ++echoOn;
      } else if (event.opcode == 0xEB) {
        ++echoOff;
      }
    }
  }
  std::printf("  sequence  : D4 x%zu, D5 x%zu, EA (echo on) x%zu, EB (echo off) x%zu\n", d4Count,
              d5Count, echoOn, echoOff);
  if (d4Count == 0 && d5Count == 0) {
    std::printf("              no D4/D5 in this song: the snapshot's registers are the whole story, so "
                "%.1f ms and EFB %u are what it plays with\n", delay, static_cast<unsigned>(efb));
  } else {
    std::printf("              last D4 volume %d, last D5 feedback %d, FIR set %d\n", lastVolume,
                lastFeedback, lastFir);
  }

  // THE TWO COLUMNS. Left is FF4, right is what the PSX side can hold. `psxReverbFromEchoDelay` is the function the
  // converter calls, so this table cannot drift from the conversion.
  const int volume = lastVolume >= 0 ? lastVolume : static_cast<int>(evolL);
  const akseq::chip::PsxReverbChoice mapping =
      akseq::chip::psxReverbFromEchoDelay(volume, delay);
  std::printf("\n  %-34s | %s\n", "FF4 (S-DSP echo)", "PSX (8Cetra reverb)");
  std::printf("  %-34s-+-%s\n", "----------------------------------",
              "---------------------------------------------------------------");
  std::printf("  %-34s | 0xEA ReverbDepth %u of %u (%.1f%% wet)\n",
              ("echo volume " + std::to_string(volume) + "/127 (EVOL)").c_str(),
              static_cast<unsigned>(mapping.depth),
              static_cast<unsigned>(akseq::chip::kPsxReverbDepthFullWet),
              100.0 * static_cast<double>(mapping.depth) /
                  static_cast<double>(akseq::chip::kPsxReverbDepthFullWet));
  std::printf("  %-34s | NOT CONVERTED - the PSX reverb has no feedback register; the\n",
              ("echo feedback " + std::to_string(lastFeedback >= 0 ? lastFeedback : efb) +
               "/127 (EFB)")
                  .c_str());
  std::printf("  %-34s |   chosen preset's own comb coefficients fix the decay instead\n", "");
  if (lastFir >= 0) {
    // THE FIR IS DROPPED BY TOPOLOGY, BUT HOW MUCH THAT COSTS DEPENDS ON THE SET, and the difference is
    // large enough to be worth printing rather than glossing. Measured over the 67 FF4 snapshots on this
    // machine: 65 of them leave [127,0,0,0,0,0,0,0] in the FIR registers, which is not a filter at all -
    // it is a 127/128 gain on the feedback tap - so for those songs dropping the FIR loses NOTHING. The
    // other 2 carry a real 8-tap set, and for those the loss is audible.
    const bool identityFir = dsp[0x0F] != 0 && dsp[0x1F] == 0 && dsp[0x2F] == 0 && dsp[0x3F] == 0 &&
                             dsp[0x4F] == 0 && dsp[0x5F] == 0 && dsp[0x6F] == 0 && dsp[0x7F] == 0;
    std::printf("  %-34s | NOT CONVERTED - the PSX reverb has no user filter at all\n",
                ("FIR set " + std::to_string(lastFir) + " (8 taps)").c_str());
    std::printf("  %-34s |   %s\n", "",
                identityFir
                    ? "this song's set is [N,0,0,0,0,0,0,0]: a gain, not a filter, so nothing is lost"
                    : "this song's set is a REAL 8-tap filter, so this loss is audible");
  }
  std::printf("  %-34s | reverbType %u '%s' - the FF4 conversion's HALL default\n",
              ("echo delay " + std::to_string(static_cast<int>(delay + 0.5)) + " ms (EDL " +
               std::to_string(edl) + ")")
                  .c_str(),
              mapping.reverbType, mapping.presetName);
  // THE TWO READINGS, BOTH PRINTED. Hall is emitted for every FF4 conversion (the user's request); the
  // nearest-extent rule is what the converter used before and is still computed, so a reader can see what
  // the choice used to be and how far Hall's own extent is from the single FF4 tap.
  const double hallClosest = akseq::chip::closestHallPathMs(delay);
  std::printf("  %-34s |   Hall's extent %.1f ms is %.1f ms past the tap; its CLOSEST path\n", "",
              mapping.presetLongestPathMs, std::fabs(mapping.delayErrorMs));
  std::printf("  %-34s |   to it is %.1f ms (%.1f ms %s)\n", "", hallClosest,
              std::fabs(hallClosest - delay), hallClosest < delay ? "short" : "past");
  std::printf("  %-34s |   the nearest-extent rule would pick type %u '%s' (extent %.1f ms, %+.1f ms)\n",
              "", mapping.nearestExtentType, mapping.nearestExtentName,
              mapping.nearestExtentErrorMs + delay, mapping.nearestExtentErrorMs);
  std::printf("  %-34s |   one FIR-filtered tap against a comb/all-pass network: a network\n", "");
  std::printf("  %-34s |   with a long diffuse tail is what the FF4 echo resembles, not a slap\n", "");
  std::printf("  %-34s | %s\n", "echo enable (FLG bit 5 / EA, EB)",
              echoEnabled ? "0xC2 ReverbOn (the snapshot has it on)" : "0xC3 ReverbOff");

  // The table the choice is made from, so a reader can see where the FF4 delay sits among the presets and
  // where the nearest-extent rule would have put it.
  std::printf("\n  the reachable PSX presets, by their own delay fields\n");
  std::printf("  %-4s %-14s %10s %10s %12s\n", "type", "name", "shortest", "longest", "vs FF4");
  for (const auto& preset : akseq::chip::psxPresets()) {
    std::printf("  %-4u %-14s %8.1f ms %8.1f ms %+10.1f ms%s%s\n", preset.type, preset.name,
                preset.shortestPathMs, preset.longestPathMs, preset.longestPathMs - delay,
                preset.type == mapping.reverbType ? "  <- chosen" : "",
                preset.type == mapping.nearestExtentType ? "  <- nearest extent" : "");
  }
  std::printf("\n  Type 0 (Room) is absent because reverbPresetForType(0) returns null: it is not\n"
              "  reachable in this project, so it is not a candidate.\n");
  return 0;
}

// =============================================================================
// THE FF4 SAMPLE BANK REPLACE PATH
// =============================================================================
//
// The user's question was whether an FF7 song can be heard through a different game's samples: "the
// sample bank replace method". The driver makes that a small job - a bank is a byte range of SPU RAM
// plus 0x40-byte articulation records, and `PlayerOptions::bank` is the only interface - and the work is
// producing those bytes from SNES BRR. `akseq::play::buildFf4Bank` does that; these are the two ways to
// see it from a shell:
//
//   --ff4-dump <outdir>       the bank itself: every instrument as WAV at all three stages (the BRR
//                             decode, the 44.1 kHz resample, and the bank's own ADPCM decoded back)
//                             plus a manifest carrying the measured SNR of each.
//   --render-bank <song> <out.wav> <seconds>
//                             the whole song through that bank - which is the thing that was asked for.
//
// Both take the ROM and the optional SPC from `--ff4-bank` / `--ff4-spc`. The SPC is worth passing when
// the song it came from is known: a snapshot holds only the samples that song's driver uploaded, so it
// narrows 22 instruments down to the handful the song actually used (docs/24 section 1.3).

// One row per instrument, with every figure the build measured. The columns are the ones a person
// checking the transcode needs: how many samples went in, how many came out, where the loop is, and how
// much the 4-bit encoder lost on the way.
void printFf4BankTable(const akseq::play::Ff4Bank& built) {
  const akseq::play::AkaoArticulation& first = built.bank.articulations.front();
  std::printf("ff4 bank    : %zu articulation(s), %u bytes of SPU ADPCM at SPU 0x%05X\n",
              built.rows.size(), built.bank.sampleSize, built.bank.spuDest);
  std::printf("ff4 adsr    : %02X %02X %02X %02X %02X %02X %02X %02X  -> release to -60 dB %.1f ms\n",
              first.adsrFields[0], first.adsrFields[1], first.adsrFields[2], first.adsrFields[3],
              first.adsrFields[4], first.adsrFields[5], first.adsrFields[6], first.adsrFields[7],
              akseq::play::ff4ReleaseToSilenceMs());
  std::printf("ff4 encoder : overall round-trip SNR %.2f dB over %zu coded samples\n", built.snrDb,
              built.bank.samples.size() / 16 * 28);
  std::printf("\n  id  name                    brrB  srcSmp  spuSmp   start     loop  loop  un  fine"
              "   snrDb  worst\n");
  for (const akseq::play::Ff4BankRow& row : built.rows) {
    std::printf("  %2d  %-22s %5zu %7zu %7zu  0x%05X 0x%05X  %3s %4d %+5d %7.2f %6.0f\n", row.sampleId,
                row.name.c_str(), row.brrBytes, row.sourceSamples, row.spuSamples, row.spuStart,
                row.spuLoop, row.looped ? "yes" : "no", row.unityKey, row.fineTuneCents, row.snrDb,
                row.worstError);
  }
  std::printf("\n");
  std::fflush(stdout);
}

// Build the bank the options asked for, or say why not. Null means the caller must stop.
std::shared_ptr<const akseq::play::AkaoBank> loadFf4BankFromOptions() {
  if (g_ff4RomPath.empty()) {
    std::printf("error: no sample bank supplied; add --ff4-bank <ff4-rom.sfc>"
                " (optionally with --ff4-spc <song.spc>)\n");
    return nullptr;
  }
  std::vector<std::uint8_t> rom;
  if (!akseq::play::readFileBytes(g_ff4RomPath.string(), rom)) {
    std::printf("error: cannot read %s\n", g_ff4RomPath.string().c_str());
    return nullptr;
  }
  std::vector<std::uint8_t> spc;
  if (!g_ff4SpcPath.empty() && !akseq::play::readFileBytes(g_ff4SpcPath.string(), spc)) {
    std::printf("error: cannot read %s\n", g_ff4SpcPath.string().c_str());
    return nullptr;
  }
  akseq::play::Ff4Bank built = akseq::play::buildFf4Bank(rom, spc);
  if (!built.ok()) {
    std::printf("error: %s\n", built.error.c_str());
    return nullptr;
  }
  std::printf("ff4 source  : %s%s\n", g_ff4RomPath.string().c_str(),
              g_ff4SpcPath.empty() ? "" : " (restricted to the SPC's loaded samples)");
  printFf4BankTable(built);
  return std::make_shared<const akseq::play::AkaoBank>(std::move(built.bank));
}

// A mono 16-bit WAV. `play::writeWav` writes interleaved STEREO, which is right for a song and wrong for
// one sample: a mono file is what a comparison against another decoder wants.
bool writeMonoWav(const fs::path& path, const std::span<const std::int16_t> pcm, unsigned rate) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(pcm.size() * sizeof(std::int16_t));
  const auto write32 = [&](std::uint32_t v) {
    const std::uint8_t b[4] = {static_cast<std::uint8_t>(v & 0xFF),
                               static_cast<std::uint8_t>((v >> 8) & 0xFF),
                               static_cast<std::uint8_t>((v >> 16) & 0xFF),
                               static_cast<std::uint8_t>((v >> 24) & 0xFF)};
    out.write(reinterpret_cast<const char*>(b), 4);
  };
  const auto write16 = [&](std::uint16_t v) {
    const std::uint8_t b[2] = {static_cast<std::uint8_t>(v & 0xFF),
                               static_cast<std::uint8_t>((v >> 8) & 0xFF)};
    out.write(reinterpret_cast<const char*>(b), 2);
  };
  out.write("RIFF", 4);
  write32(36u + dataBytes);
  out.write("WAVE", 4);
  out.write("fmt ", 4);
  write32(16);
  write16(1);  // PCM
  write16(1);  // mono, unlike play::writeWav
  write32(rate);
  write32(rate * 2u);
  write16(2);
  write16(16);
  out.write("data", 4);
  write32(dataBytes);
  out.write(reinterpret_cast<const char*>(pcm.data()),
            static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
  return static_cast<bool>(out);
}

// `--ff4-dump <outdir>`: the bank's every instrument at all three stages, so the transcode can be heard
// and checked from the shell rather than trusted.
int ff4Dump(const fs::path& outDir) {
  if (g_ff4RomPath.empty()) {
    std::printf("error: --ff4-dump needs --ff4-bank <ff4-rom.sfc> [--ff4-spc <song.spc>]\n");
    return 2;
  }
  std::vector<std::uint8_t> rom;
  std::vector<std::uint8_t> spc;
  if (!akseq::play::readFileBytes(g_ff4RomPath.string(), rom)) {
    std::printf("error: cannot read %s\n", g_ff4RomPath.string().c_str());
    return 2;
  }
  if (!g_ff4SpcPath.empty() && !akseq::play::readFileBytes(g_ff4SpcPath.string(), spc)) {
    std::printf("error: cannot read %s\n", g_ff4SpcPath.string().c_str());
    return 2;
  }
  const akseq::play::Ff4Bank built = akseq::play::buildFf4Bank(rom, spc);
  if (!built.ok()) {
    // Exit 2, the tool's "bad input" code, not 1: the ROM or the SPC is not what this mode needs, which
    // is a usage problem rather than a gate failure.
    std::printf("error: %s\n", built.error.c_str());
    return 2;
  }
  printFf4BankTable(built);

  std::error_code ec;
  fs::create_directories(outDir, ec);
  if (ec) {
    std::printf("error: cannot create %s: %s\n", outDir.string().c_str(), ec.message().c_str());
    return 2;
  }

  std::string manifest =
      "id\tname\tbrrBytes\tsourceSamples\tspuSamples\tspuStart\tspuLoop\tlooped\tunityKey\t"
      "fineCents\tsnrDb\tworstError\tloopLengthErrorCents\n";

  for (const akseq::play::Ff4BankRow& row : built.rows) {
    char stem[48];
    std::snprintf(stem, sizeof(stem), "%02d_%s", row.sampleId, row.name.c_str());
    for (char* p = stem; *p != '\0'; ++p) {
      if (*p == ' ' || *p == '/') *p = '_';
    }
    // 1. what the BRR decoder produced, at the SFC's own 32000 Hz.
    if (!writeMonoWav(outDir / (std::string(stem) + "_brr.wav"), row.brrPcm, 32000)) {
      std::printf("error: cannot write %s\n", (outDir / stem).string().c_str());
      return 2;
    }
    // 2. the 44100 Hz buffer that was handed to the encoder. Re-derived rather than stored: the build
    //    is deterministic, so this is the same buffer, and a difference here would be a bug.
    const std::vector<std::int16_t> resampled = akseq::play::resamplePcm(
        row.brrPcm, 32000.0, 44100.0,
        row.looped ? static_cast<std::int64_t>(row.sourceLoopSample) : -1, row.looped);
    if (!writeMonoWav(outDir / (std::string(stem) + "_44k.wav"), resampled, 44100)) return 2;

    // 3. the bank's OWN bytes, decoded back through the real SPU decoder: this is what the voice reads.
    const std::size_t offset = row.spuStart - built.bank.spuDest;
    const std::size_t bytes = row.spuSamples / 28u * 16u;
    if (offset + bytes > built.bank.samples.size()) {
      std::printf("error: articulation %d runs past the sample section\n", row.sampleId);
      return 1;
    }
    const std::vector<std::int16_t> decoded = akseq::play::decodeSpuAdpcm(
        std::span<const std::uint8_t>(built.bank.samples.data() + offset, bytes));
    if (!writeMonoWav(outDir / (std::string(stem) + "_spu.wav"), decoded, 44100)) return 2;

    char rowText[400];
    std::snprintf(rowText, sizeof(rowText),
                  "%d\t%s\t%zu\t%zu\t%zu\t0x%05X\t0x%05X\t%s\t%d\t%+d\t%.2f\t%.0f\t%.1f\n",
                  row.sampleId, row.name.c_str(), row.brrBytes, row.sourceSamples, row.spuSamples,
                  row.spuStart, row.spuLoop, row.looped ? "yes" : "no", row.unityKey,
                  row.fineTuneCents, row.snrDb, row.worstError,
                  row.looped ? row.loopLengthErrorCents : 0.0);
    manifest += rowText;
  }

  const fs::path manifestPath = outDir / "manifest.tsv";
  std::ofstream out(manifestPath);
  if (!out) {
    std::printf("error: cannot write %s\n", manifestPath.string().c_str());
    return 2;
  }
  out << manifest;
  out.close();

  std::printf("wrote       : %zu instrument(s) as _brr.wav (32000 Hz), _44k.wav and _spu.wav "
              "(44100 Hz)\n", built.rows.size());
  std::printf("manifest    : %s\n", manifestPath.string().c_str());
  return 0;
}

// `--render-bank <song.minipsf> <out.wav> <seconds>`: the whole song, through the FF4 bank.
//
// THE ONE THING TO KNOW BEFORE LISTENING. `Player::resolveProgram` is `program % articulationCount`, so
// an FF7 song's 93 programs all fold onto the 22 FF4 instruments (or fewer, if an SPC narrowed the
// bank). This is the driver's own rule, not a choice made here, and it is printed rather than left to be
// discovered: the point of this mode is to hear FF4's samples under FF7's driver, not to claim a curated
// instrument map. A curated map would be a change to the player, not to the bank.
//
// The sequence's own ADSR events still win: `PlayerOptions::honourSequenceAdsr` is on by default and this
// leaves it alone, so where a song writes sustain levels the FF4 envelope is overridden exactly as it
// would be for an FF7 instrument - which is what the driver does.
int renderBank(const fs::path& path, const fs::path& outPath, double maxSeconds, unsigned rate) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 2;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 2;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 2;
  }
  std::shared_ptr<const akseq::play::AkaoBank> bank = loadFf4BankFromOptions();
  if (!bank) return 2;

  akseq::play::PlayerOptions options;
  options.image = program.value.image;
  options.bank = std::move(bank);
  options.sampleRate = rate;
  if (auto tag = chain.value.back().tags.find("length"); tag) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.playbackSeconds = *parsed;
  }
  if (auto tag = chain.value.back().tags.find("fade"); tag) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.fadeSeconds = *parsed;
  }

  std::printf("song        : %s\n", path.filename().string().c_str());
  std::printf("program map : ProgramChange N -> articulation N %% %zu\n",
              options.bank->articulationCount());
  akseq::play::Player player(decoded.value, options);
  const double seconds = std::max(0.0, std::min(player.totalSeconds(), maxSeconds));
  const std::size_t frames =
      static_cast<std::size_t>(seconds * static_cast<double>(rate)) +
      static_cast<std::size_t>(rate) / 10;  // the same tail renderPcm adds
  std::vector<std::int16_t> pcm(frames * 2, 0);
  if (frames > 0) player.render(pcm.data(), frames);

  long long peak = 0;
  long long nonzero = 0;
  double sumSquares = 0.0;
  for (const std::int16_t sample : pcm) {
    const long long magnitude = sample < 0 ? -static_cast<long long>(sample) : sample;
    if (magnitude > peak) peak = magnitude;
    if (sample != 0) ++nonzero;
    sumSquares += static_cast<double>(sample) * static_cast<double>(sample);
  }
  const double rms = pcm.empty() ? 0.0 : std::sqrt(sumSquares / static_cast<double>(pcm.size()));
  std::printf("rendered    : %.2f s at %u Hz, %zu frame(s)\n", seconds, rate, frames);
  std::printf("notes       : %llu keyed on, %llu ended, %llu drum hit(s)\n",
              static_cast<unsigned long long>(player.notesTriggered()),
              static_cast<unsigned long long>(player.notesEnded()),
              static_cast<unsigned long long>(player.drumNotesTriggered()));
  std::printf("audio       : peak %lld (%.1f%% FS), RMS %.1f, non-zero %.1f%%\n", peak,
              100.0 * static_cast<double>(peak) / 32768.0, rms,
              pcm.empty() ? 0.0
                          : 100.0 * static_cast<double>(nonzero) / static_cast<double>(pcm.size()));

  if (!outPath.empty()) {
    if (!akseq::play::writeWav(outPath.string(), pcm, rate)) {
      std::printf("error: cannot write %s\n", outPath.string().c_str());
      return 2;
    }
    std::printf("wrote       : %s\n", outPath.string().c_str());
  }

  if (pcm.empty() || peak == 0) {
    std::printf("FAIL: rendered audio is silent\n");
    return 1;
  }
  std::printf("PASS: audio produced through the supplied bank\n");
  return 0;
}

// Render EVERY articulation in the bank to its own WAV, one note each, plus a manifest.
//
// Why this exists: the FF7 bank is ONE shared bank with 93 articulations, and naming them needs each
// one heard in isolation. A song render cannot do that - it is 93 instruments mixed together - so this
// builds a one-note sequence per articulation and renders that. The output is a directory of WAVs plus
// a manifest, which is what tools/sample_namer.py walks.
//
// The note is played AT THE ARTICULATION'S UNITY KEY, so the sample is heard at its natural rate
// rather than transposed by some arbitrary choice. A silent articulation is reported as SILENT rather
// than written quietly: 93 files where three are empty is a puzzle, and naming it is not.
int audition(const fs::path& path, const fs::path& outDir, double secondsPerNote) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto located = akseq::play::AkaoBank::find(program.value.image);
  if (!located) {
    std::printf("error: no AKAO sample bank in %s\n", path.string().c_str());
    return 1;
  }
  // Shared, because every Player below holds it for the life of its articulation.
  auto bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*located));

  std::error_code ec;
  fs::create_directories(outDir, ec);
  if (ec) {
    std::printf("error: cannot create %s: %s\n", outDir.string().c_str(), ec.message().c_str());
    return 1;
  }

  const std::size_t count = bank->articulationCount();
  std::printf("bank        : %zu articulation(s)\n", count);
  std::printf("out         : %s\n", outDir.string().c_str());
  std::printf("per note    : %.2f s\n\n", secondsPerNote);
  std::printf("  idx   peak  unityKey  fine  file\n");

  std::string manifest = "index\twav\tunityKey\tfineCents\tspuStart\tspuLoop\tadsr\n";
  std::size_t silent = 0;

  for (std::size_t i = 0; i < count; ++i) {
    const akseq::play::AkaoArticulation& art = bank->articulations[i];

    akao::Sequence seq;
    seq.ppqn = 48;
    seq.length = 4096;
    seq.size = static_cast<std::uint16_t>(4096 - 0x10);
    akao::Track track;
    track.offset = 0x20;

    akao::Event change;
    change.offset = 0x21;
    change.opcode = 0xA1;  // ProgramChange
    change.operandBytes = 1;
    change.category = akao::Category::Control;
    change.mnemonic = "ProgramChange";
    change.tick = 0;
    change.operand = static_cast<std::int32_t>(i);
    track.events.push_back(change);

    akao::Event note;
    note.offset = 0x22;  // distinct from the program change, for the reason the tests record
    note.opcode = 0x0B;  // a note byte
    note.operandBytes = 0;
    note.category = akao::Category::Note;
    note.mnemonic = "Note";
    note.tick = 6;
    note.duration = 4000;  // long enough that the window, not the note, decides the length
    note.deltaTime = 4000;
    note.key = art.unityKey;
    track.events.push_back(note);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::PlayerOptions options;
    options.bank = bank;
    options.image = program.value.image;
    options.loop = false;
    // The window comes from here. Left unset, the song's own end decides it, and a one-note sequence
    // ends almost immediately - the mistake that cost a round on 0xA4 (docs/11 11.17).
    options.playbackSeconds = secondsPerNote;
    options.fadeSeconds = 0.0;
    akseq::play::Player player(seq, options);

    const std::size_t frames = static_cast<std::size_t>(secondsPerNote * 44100.0);
    std::vector<std::int16_t> pcm(frames * 2, 0);
    player.render(pcm.data(), frames);

    long long peak = 0;
    for (const std::int16_t sample : pcm) {
      const long long magnitude = sample < 0 ? -static_cast<long long>(sample) : sample;
      if (magnitude > peak) peak = magnitude;
    }
    if (peak == 0) ++silent;

    char name[32];
    std::snprintf(name, sizeof(name), "%03zu.wav", i);
    if (!akseq::play::writeWav((outDir / name).string(), pcm, 44100)) {
      std::printf("error: cannot write %s\n", (outDir / name).string().c_str());
      return 1;
    }

    char row[320];
    std::snprintf(row, sizeof(row), "%zu\t%s\t%d\t%d\t0x%05X\t0x%05X\t%u %u %u %u %u %u %u %u\n", i,
                  name, art.unityKey, art.fineTuneCents, art.spuStart, art.spuLoop,
                  art.adsrFields[0], art.adsrFields[1], art.adsrFields[2], art.adsrFields[3],
                  art.adsrFields[4], art.adsrFields[5], art.adsrFields[6], art.adsrFields[7]);
    manifest += row;

    std::printf("  %3zu  %5lld  %8d  %+4d  %s%s\n", i, peak, art.unityKey, art.fineTuneCents, name,
                peak == 0 ? "   *** SILENT ***" : "");
  }

  const fs::path manifestPath = outDir / "manifest.tsv";
  std::ofstream out(manifestPath);
  if (!out) {
    std::printf("error: cannot write %s\n", manifestPath.string().c_str());
    return 1;
  }
  out << manifest;
  out.close();
  std::printf("\nmanifest    : %s\n", manifestPath.string().c_str());
  if (silent != 0) {
    std::printf("WARNING     : %zu articulation(s) rendered silent\n", silent);
  }
  return 0;
}
// --audition-raw: each articulation's SAMPLE, one pass, exactly as stored.
//
// WHY THIS MODE EXISTS. --audition renders through the whole Player, which is right for hearing an
// instrument and wrong for comparing a decoder against the format. The Player applies the record's
// ADSR, plays the note at the articulation's unityKey WITH its fineTuneCents correction, and honours
// the ADPCM loop flags. Measured on Tifa's Theme with a decoder written independently of this one:
//   * articulation 91 comes out at +41.0 cents - a rate of 1.0239x its stored samples, against
//     1.0240x = 2^(41/1200) predicted from its fineTuneCents, a ratio of 1.0000;
//   * articulation 17's render opens with 63.5 ms of digital silence (RMS -250 dB) before any audio,
//     which is the ADSR attack, and decays ~12 dB across the first 300 ms - the stored sample has no
//     such envelope;
//   * articulations 0 and 91 (loop-start flag 0x02, end flag 0x03) repeat their loop region for the
//     whole window, and 17 and 30 (end flag 0x01, End+Mute) play once and then go exactly silent.
// So a comparison against --audition measures the envelope, the tuning and the loop as much as the
// decode, which is why an independent ADPCM decoder could not get past a median correlation of 0.15.
//
// This mode decodes the blocks in address order and STOPS at the block whose end flag is set: no
// envelope, no pitch register, no loop, no rate conversion. What it writes is the sample.
int auditionRaw(const fs::path& path, const fs::path& outDir) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto located = akseq::play::AkaoBank::find(program.value.image);
  if (!located) {
    std::printf("error: no AKAO sample bank in %s\n", path.string().c_str());
    return 1;
  }
  auto bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*located));

  std::error_code ec;
  fs::create_directories(outDir, ec);
  if (ec) {
    std::printf("error: cannot create %s: %s\n", outDir.string().c_str(), ec.message().c_str());
    return 1;
  }

  // The bank uploads its sample section at spuDest, and AkaoBank::upload writes block spuDest/16, so an
  // SPU byte address is the RAM offset of the same number. Reading through the RAM the bank fills keeps
  // this honest: whatever the bank loads and the voice would read is what gets decoded.
  akseq::chip::spu::Ram ram;
  bank->upload(ram);

  const std::size_t count = bank->articulationCount();
  std::printf("bank        : %zu articulation(s)\n", count);
  std::printf("out         : %s\n", outDir.string().c_str());
  std::printf("mode        : SAMPLE - one pass, no loop, no ADSR, no transposition, 44100 Hz\n\n");
  std::printf("  idx   samples   peak  unity  fine  file\n");

  std::string manifest = "index\twav\tunityKey\tfineCents\tspuStart\tspuLoop\tadsr\tsampleCount\n";
  std::size_t silent = 0;
  std::size_t noEnd = 0;

  for (std::size_t i = 0; i < count; ++i) {
    const akseq::play::AkaoArticulation& art = bank->articulations[i];

    std::vector<std::int16_t> mono;
    akseq::chip::spu::History history{};
    akseq::chip::spu::Block block{};
    std::array<std::uint8_t, akseq::chip::spu::kBlockBytes> raw{};
    // One pass: stop AT the block that carries the end flag, and never honour the repeat flag. The cap
    // is the sample RAM size, so a bank whose last block is unreachable cannot spin here.
    const std::size_t maxBlocks = ram.size() / akseq::chip::spu::kBlockBytes;
    bool sawEnd = false;
    for (std::size_t b = 0; b < maxBlocks; ++b) {
      const std::size_t base =
          (static_cast<std::size_t>(art.spuStart) + b * akseq::chip::spu::kBlockBytes) % ram.size();
      for (std::size_t k = 0; k < akseq::chip::spu::kBlockBytes; ++k) {
        raw[k] = ram.bytes[(base + k) % ram.size()];
      }
      akseq::chip::spu::decodeBlock(raw.data(), block, history);
      for (const std::int16_t sample : block.samples) mono.push_back(sample);
      if (block.loopEnd) {
        sawEnd = true;
        break;
      }
    }
    if (!sawEnd) ++noEnd;

    long long peak = 0;
    for (const std::int16_t sample : mono) {
      const long long magnitude = sample < 0 ? -static_cast<long long>(sample) : sample;
      if (magnitude > peak) peak = magnitude;
    }
    if (peak == 0 || mono.empty()) ++silent;

    // Stereo, like --audition, so the same readers work; the two channels are identical because a
    // sample is mono.
    std::vector<std::int16_t> pcm(mono.size() * 2, 0);
    for (std::size_t f = 0; f < mono.size(); ++f) {
      pcm[f * 2] = mono[f];
      pcm[f * 2 + 1] = mono[f];
    }

    char name[32];
    std::snprintf(name, sizeof(name), "%03zu.wav", i);
    if (!akseq::play::writeWav((outDir / name).string(), pcm, 44100)) {
      std::printf("error: cannot write %s\n", (outDir / name).string().c_str());
      return 1;
    }

    char row[360];
    std::snprintf(row, sizeof(row), "%zu\t%s\t%d\t%d\t0x%05X\t0x%05X\t%u %u %u %u %u %u %u %u\t%zu\n", i,
                  name, art.unityKey, art.fineTuneCents, art.spuStart, art.spuLoop,
                  art.adsrFields[0], art.adsrFields[1], art.adsrFields[2], art.adsrFields[3],
                  art.adsrFields[4], art.adsrFields[5], art.adsrFields[6], art.adsrFields[7],
                  mono.size());
    manifest += row;

    std::printf("  %3zu  %8zu  %5lld  %5d  %+4d  %s%s\n", i, mono.size(), peak, art.unityKey,
                art.fineTuneCents, name, peak == 0 ? "   *** SILENT ***" : "");
  }

  const fs::path manifestPath = outDir / "manifest.tsv";
  std::ofstream out(manifestPath);
  if (!out) {
    std::printf("error: cannot write %s\n", manifestPath.string().c_str());
    return 1;
  }
  out << manifest;
  out.close();
  std::printf("\nmanifest    : %s\n", manifestPath.string().c_str());
  if (silent != 0) std::printf("WARNING     : %zu articulation(s) rendered silent\n", silent);
  if (noEnd != 0) {
    std::printf("WARNING     : %zu articulation(s) had no end flag; capped at the sample RAM size\n", noEnd);
  }
  return 0;
}
// ---------------------------------------------------------------------------------------------
// --voice-trace: WHICH ARTICULATION THE PLAYER ACTUALLY PLAYS, IN A TIME WINDOW.
//
// WHY THIS EXISTS, and it is the whole point. Nine attempts to find the One-Winged Angel choir all
// began by deciding WHICH ARTICULATION THE CHOIR IS - by size, by envelope shape, by
// cross-correlation against the lb2.sf2 recordings, by the names.json label at index 44. Every one
// of them was refuted, and the refutations are recorded in docs/12 section 11 and 16-19.
//
// This mode asks the other question, the one none of them asked: WHICH ARTICULATIONS DOES THE SONG
// PLAY AT 1:10, AND WHAT DO THEY SOUND LIKE? It reports, for every note keyed on in the window:
//
//   track, tick, seconds, program, the articulation index the player selects, that articulation's
//   spuStart and spuLoop, the key, the hold, and whether the note came through a drum kit.
//
// THE RESOLUTION IS THE PLAYER'S OWN, in priority order:
//   1. bank present  -> articulation = program % bank->articulationCount()
//                       (plays through the REAL sample bank)
//   2. no bank       -> articulation = program % 6   (the synthetic preview bank)
//   3. a drum kit in force and the key's record used -> that record's articulation
//
// WHAT THIS MODE DELIBERATELY DOES NOT DO: it does not identify anything by name. names.json is
// known to be wrong for this bank (docs/12 section 19), so a name here would be a label on top of a
// measurement rather than part of it.
//
// AND IT STATES THE LIMIT OF WHAT IT READS. The expansion below is this tool's own copy of the
// player's counted-loop walk (0xC8/0xC9/0xF0, four levels deep), because the walk lives in a private
// helper inside player.cpp and this tool must not modify the engine. The tempo map is NOT copied:
// it is read back from a real Player through frameAtTick/secondsAtTick/effectiveBpm, so the times
// printed are the times the player would use. If the expansion and the player's ever disagree, the
// TICKS are still the player's own cue ticks for everything outside a counted loop, and the tool
// says so here rather than implying a stronger guarantee than it has.
//
// NOTE ON THE GUARD: this function sits INSIDE the #ifndef AKSEQ_NO_CHIP region that opens above
// renderSong and closes after auditionRaw, because the Player and the tempo map are what it needs.
int voiceTrace(const fs::path& path, double fromSeconds, double toSeconds, std::size_t maxRows) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }
  const akao::Sequence& seq = decoded.value;

  akseq::play::PlayerOptions options;
  options.image = program.value.image;
  auto located = akseq::play::AkaoBank::find(program.value.image);
  if (located) {
    options.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*located));
  }
  const akseq::play::Player player(seq, options);

  const std::size_t articulationCount =
      options.bank ? options.bank->articulationCount() : 6u;
  const double ppqn = seq.ppqn > 0 ? static_cast<double>(seq.ppqn) : 48.0;
  const double spt = player.effectiveBpm() > 0.0 ? 60.0 / (player.effectiveBpm() * ppqn) : 0.0;

  std::printf("voice trace : %s\n", path.filename().string().c_str());
  std::printf("bank        : %s  %zu articulation(s)\n",
              options.bank ? "FF7 sample bank" : "preview (no bank located)", articulationCount);
  std::printf("channel     : %s\n",
              options.bank ? "articulation = program % articulationCount()  (real bank)"
                           : "articulation = program % 6  (preview bank)");
  std::printf("tempo       : %.3f BPM, %.4f ms/tick (ppqn %.0f)\n", player.effectiveBpm(), spt * 1000.0,
              ppqn);
  std::printf("window      : %.3f s .. %.3f s\n", fromSeconds, toSeconds);

  // The window in ticks, from the player's own tempo map, so the boundary is the player's too.
  const auto tickAtSeconds = [&](double seconds) -> std::int32_t {
    std::int32_t low = 0;
    std::int32_t high = 1 << 22;
    while (low < high) {
      const std::int32_t mid = low + (high - low + 1) / 2;
      if (player.secondsAtTick(mid) <= seconds) {
        low = mid;
      } else {
        high = mid - 1;
      }
    }
    return low;
  };
  const std::int32_t fromTick = tickAtSeconds(fromSeconds);
  const std::int32_t toTick = tickAtSeconds(toSeconds);
  std::printf("ticks       : %d .. %d\n", fromTick, toTick);

  // ---- the player's counted-loop walk, mirrored (see the note above) ----
  constexpr std::size_t kMaxUnrolledEvents = 400000;
  constexpr std::int32_t kMaxUnrolledTicks = 1000000;
  std::vector<std::vector<akao::Event>> expanded(seq.tracks.size());
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& events = seq.tracks[t].events;
    std::vector<akao::Event>& out = expanded[t];
    const auto matchingC9 = [&](std::size_t i, std::size_t limit) -> std::size_t {
      int nest = 0;
      for (std::size_t j = i + 1; j < limit; ++j) {
        if (events[j].opcode == 0xC8) {
          ++nest;
        } else if (events[j].opcode == 0xC9) {
          if (nest == 0) return j;
          --nest;
        }
      }
      return limit;
    };
    const auto countOf = [&](std::size_t c9) {
      return events[c9].operand == 0 ? 256 : events[c9].operand;
    };
    std::function<std::int64_t(std::int32_t, std::int32_t, std::size_t, std::size_t, std::size_t)>
        realSpan = [&](std::int32_t originTick, std::int32_t endTick, std::size_t begin,
                       std::size_t end, std::size_t depth) -> std::int64_t {
      std::int64_t total = static_cast<std::int64_t>(endTick) - originTick;
      std::size_t k = begin;
      while (k < end) {
        if (events[k].opcode == 0xC8 && depth < 4) {
          const std::size_t m = matchingC9(k, end);
          if (m < end) {
            const std::int64_t nestedDecoded =
                static_cast<std::int64_t>(events[m].tick - events[k].tick);
            total += static_cast<std::int64_t>(countOf(m)) *
                         realSpan(events[k].tick, events[m].tick, k + 1, m, depth + 1) -
                     nestedDecoded;
            k = m + 1;
            continue;
          }
        }
        ++k;
      }
      return total;
    };
    struct WalkEnd {
      std::int32_t shift = 0;
      std::size_t resumeAt = 0;
      bool jumped = false;
    };
    std::function<WalkEnd(std::size_t, std::size_t, std::int32_t, std::size_t, bool)> expand =
        [&](std::size_t begin, std::size_t end, std::int32_t shift, std::size_t depth,
            bool finalPass) -> WalkEnd {
      std::size_t i = begin;
      while (i < end && out.size() < kMaxUnrolledEvents) {
        const akao::Event& e = events[i];
        if (finalPass && e.opcode == 0xF0) {
          std::size_t destination = events.size();
          for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].offset == e.target) {
              destination = k;
              break;
            }
          }
          if (destination < events.size() && destination > i) {
            const std::int32_t jumpShift =
                shift - static_cast<std::int32_t>(events[destination].tick - e.tick);
            if (destination < end) {
              shift = jumpShift;
              i = destination;
              continue;
            }
            WalkEnd result;
            result.shift = jumpShift;
            result.resumeAt = destination;
            result.jumped = true;
            return result;
          }
        }
        if (e.opcode == 0xC8 && depth < 4) {
          const std::size_t j = matchingC9(i, end);
          if (j < end) {
            const std::int64_t bodyLength = realSpan(e.tick, events[j].tick, i + 1, j, depth + 1);
            const int count = countOf(j);
            const std::int64_t reach =
                static_cast<std::int64_t>(shift) + static_cast<std::int64_t>(count) * bodyLength;
            if (bodyLength > 0 && reach <= kMaxUnrolledTicks) {
              bool jumped = false;
              WalkEnd last;
              for (int k = 0; k < count && !jumped; ++k) {
                last = expand(i + 1, j, shift + static_cast<std::int32_t>(k * bodyLength), depth + 1,
                              k == count - 1);
                jumped = last.jumped;
              }
              if (jumped) {
                if (last.resumeAt < end) {
                  shift = last.shift;
                  i = last.resumeAt;
                  continue;
                }
                return last;
              }
              shift = last.shift;
              i = j + 1;
              continue;
            }
          }
        }
        akao::Event copy = e;
        copy.tick = e.tick + shift;
        out.push_back(copy);
        ++i;
      }
      WalkEnd result;
      result.shift = shift;
      return result;
    };
    expand(0, events.size(), 0, 0, false);
  }

  // ---- the drum kits, exactly as the player builds them (docs/12 section 8) ----
  struct DrumRec {
    std::uint8_t articulation = 0;
    std::uint8_t relUnityKey = 0;  // the record's own relative unity key, for the pitch column
    bool used = false;
  };
  struct DrumKit {
    std::uint32_t target = 0;
    std::array<DrumRec, 12> records{};
  };
  std::vector<DrumKit> kits;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xEC) continue;
      const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
      const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
      if (target < 0) continue;
      bool known = false;
      for (const auto& kit : kits) {
        if (kit.target == static_cast<std::uint32_t>(target)) known = true;
      }
      if (known) continue;
      const std::int64_t at = static_cast<std::int64_t>(seq.offset) + target;
      if (at < 0 || at + 60 > static_cast<std::int64_t>(program.value.image.size())) continue;
      DrumKit kit;
      kit.target = static_cast<std::uint32_t>(target);
      for (int k = 0; k < 12; ++k) {
        const std::size_t o = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * 5;
        kit.records[static_cast<std::size_t>(k)].articulation = program.value.image[o + 0];
        kit.records[static_cast<std::size_t>(k)].relUnityKey = program.value.image[o + 1];
        kit.records[static_cast<std::size_t>(k)].used =
            !(program.value.image[o + 0] == 0 && program.value.image[o + 1] == 0 &&
              program.value.image[o + 2] == 0 && program.value.image[o + 3] == 0 &&
              program.value.image[o + 4] == 0);
      }
      kits.push_back(kit);
    }
  }

  // ---- replay the tracks in the order they play, and report the note-ons in the window ----
  struct Row {
    std::size_t track = 0;
    std::int32_t tick = 0;
    std::int32_t program = -1;
    std::size_t articulation = 0;
    std::int32_t key = 0;
    std::int32_t hold = 0;
    bool drum = false;
    bool slur = false;
    bool noAttack = false;
    // THE PITCH REGISTER THE PLAYER WILL USE, in the SPU's own unit (0x1000 = unity at 44.1 kHz). This
    // is the column that makes "it plays an octave high" a checkable statement instead of a listening
    // impression: the emulated PSF SPU player's register writes are the reference, and a factor of two
    // in this column is an octave. See the header of the voice-trace mode.
    std::uint16_t pitch = 0;
  };
  std::vector<Row> rows;
  std::vector<int> programOfTrack(seq.tracks.size(), 0);
  std::vector<bool> noAttackOfTrack(seq.tracks.size(), false);
  std::vector<int> drumOfTrack(seq.tracks.size(), -1);
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    std::int32_t prevNoteEnd = -1;
    bool inSlur = false;
    for (const auto& e : expanded[t]) {
      // Slur is a per-track sticky bit in the player's build (see the note in player.cpp).
      if (e.opcode == 0xCC) { inSlur = true; continue; }
      if (e.opcode == 0xCD) { inSlur = false; continue; }
      switch (e.opcode) {
        case 0xA1: {
          const std::size_t p = static_cast<std::size_t>(e.operand);
          if (seq.id == 82 && p >= 53 && p <= 58 && articulationCount >= 99) {
            programOfTrack[t] = static_cast<int>(93 + (p - 53));
          } else {
            programOfTrack[t] = static_cast<int>(p % articulationCount);
          }
          noAttackOfTrack[t] = false;
          continue;
        }
        case 0xF2: {
          const std::size_t p = static_cast<std::size_t>(e.operand);
          if (seq.id == 82 && p >= 53 && p <= 58 && articulationCount >= 99) {
            programOfTrack[t] = static_cast<int>(93 + (p - 53));
          } else {
            programOfTrack[t] = static_cast<int>(p % articulationCount);
          }
          noAttackOfTrack[t] = true;
          continue;
        }
        case 0xF4: {  // OverlayVoiceOn: the primary program number is applied
          const std::size_t p = static_cast<std::size_t>(e.raw[0]);
          if (seq.id == 82 && p >= 53 && p <= 58 && articulationCount >= 99) {
            programOfTrack[t] = static_cast<int>(93 + (p - 53));
          } else {
            programOfTrack[t] = static_cast<int>(p % articulationCount);
          }
          continue;
        }
        case 0xEC: {
          const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
          const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
          int kitIndex = -1;
          for (std::size_t k = 0; k < kits.size(); ++k) {
            if (target >= 0 && kits[k].target == static_cast<std::uint32_t>(target)) kitIndex = static_cast<int>(k);
          }
          drumOfTrack[t] = kitIndex;
          continue;
        }
        case 0xED:
          drumOfTrack[t] = -1;
          continue;
        default:
          break;
      }
      const bool isNote = e.category == akao::Category::Note && e.key >= 0;
      if (!isNote) {
        if (e.category == akao::Category::Tie) {
          prevNoteEnd = e.tick + std::max(e.deltaTime, 0);
        }
        continue;
      }
      const std::int32_t hold = std::max(e.duration, 1);
      const bool slurred = inSlur && prevNoteEnd >= e.tick;
      prevNoteEnd = e.tick + hold;
      if (e.tick < fromTick || e.tick > toTick) continue;
      if (maxRows != 0 && rows.size() >= maxRows) continue;
      Row row;
      row.track = t;
      row.tick = e.tick;
      row.program = programOfTrack[t];
      row.articulation = static_cast<std::size_t>(programOfTrack[t]);
      row.key = e.key;
      row.hold = hold;
      row.slur = slurred;
      row.noAttack = noAttackOfTrack[t];
      const int kitIndex = drumOfTrack[t];
      if (kitIndex >= 0 && static_cast<std::size_t>(kitIndex) < kits.size()) {
        const int drumKey = ((e.key % 12) + 12) % 12;
        const DrumRec& rec = kits[static_cast<std::size_t>(kitIndex)].records[static_cast<std::size_t>(drumKey)];
        row.drum = true;
        if (rec.used) {
          row.articulation = rec.articulation;
          // The drum branch of Player::apply pitches by the RECORD's relative unity key, not by the
          // note; this is the same call, so the column below is what the audio actually uses.
          row.pitch = options.bank ? options.bank->pitchFor(rec.relUnityKey != 0 ? rec.relUnityKey : 60,
                                                            row.articulation, options.sampleRate)
                                   : 0;
        }
      } else if (options.bank) {
        row.pitch = options.bank->pitchFor(row.key, row.articulation, options.sampleRate);
      }
      rows.push_back(row);
    }
  }
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.track < b.track;
  });

  std::printf("\n  trk  tick    sec   frame  program  art  spuStart  spuLoop   pitch   key  hold  note\n");
  for (const Row& r : rows) {
    const double seconds = player.secondsAtTick(r.tick);
    const std::uint64_t frame = player.frameAtTick(r.tick);
    std::uint32_t start = 0;
    std::uint32_t loop = 0;
    if (options.bank && r.articulation < options.bank->articulationCount()) {
      const auto& art = options.bank->articulations[r.articulation];
      start = (r.noAttack && art.spuLoop >= art.spuStart) ? art.spuLoop : art.spuStart;
      loop = art.spuLoop;
    }
    std::printf("  %3zu %6d %7.3f %7llu %7d %4zu   0x%05X   0x%05X  0x%04X %5d %5d  %s%s%s\n", r.track + 1,
                r.tick, seconds, static_cast<unsigned long long>(frame), r.program, r.articulation,
                start, loop, r.pitch, r.key, r.hold, r.drum ? "DRUM" : "melodic",
                r.noAttack ? " (offset/no attack)" : "",
                r.slur ? "  (slur: retunes the sounding voice)" : "");
  }

  // ---- per-articulation totals in the window: what is actually SOUNDING ----
  std::map<std::size_t, std::pair<std::size_t, std::int64_t>> perArt;
  for (const Row& r : rows) {
    auto& entry = perArt[r.articulation];
    ++entry.first;
    entry.second += r.hold;
  }
  std::printf("\n=== articulation activity in the window (%zu note-on(s)) ===\n", rows.size());
  std::printf("  art  note-ons  held ticks  held seconds  spuStart  spuLoop  tracks\n");
  for (const auto& [art, counts] : perArt) {
    std::string tracks;
    for (const Row& r : rows) {
      if (r.articulation != art) continue;
      const std::string t = std::to_string(r.track + 1);
      if (tracks.find(t) == std::string::npos) tracks += (tracks.empty() ? "" : ",") + t;
    }
    std::uint32_t start = 0;
    std::uint32_t loop = 0;
    if (options.bank && art < options.bank->articulationCount()) {
      start = options.bank->articulations[art].spuStart;
      loop = options.bank->articulations[art].spuLoop;
    }
    std::printf("  %3zu %9zu %11lld %13.3f   0x%05X  0x%05X  %s\n", art, counts.first,
                static_cast<long long>(counts.second),
                static_cast<double>(counts.second) * spt, start, loop, tracks.c_str());
  }
  return 0;
}
#endif  // AKSEQ_NO_CHIP

// Edit a song and write it out as a PSF, then PROVE the export is surgical: reload the written file,
// decode it, and check that the only bytes that changed are the ones the edit was supposed to
// change. An exporter that quietly rewrites bytes it was not asked to touch is worse than one that
// fails, because the damage is silent.
int transposeSong(const fs::path& in, int semitones, const fs::path& out) {
  auto chain = loadChain(in);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }

  const auto before = decoded.value;  // a copy, to diff the edit against
  std::size_t skipped = 0;
  const std::size_t moved = akseq::edit::transposeAll(decoded.value, semitones, &skipped);

  // Every sequence byte the edit was allowed to change.
  std::vector<std::uint32_t> intendedOffsets;
  for (std::size_t t = 0; t < before.tracks.size(); ++t) {
    const auto& a = before.tracks[t].events;
    const auto& b = decoded.value.tracks[t].events;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
      if (a[i].opcode != b[i].opcode) intendedOffsets.push_back(a[i].offset);
    }
  }
  std::sort(intendedOffsets.begin(), intendedOffsets.end());

  std::printf("edit        : transpose %+d semitone(s)\n", semitones);
  std::printf("notes moved : %zu (skipped %zu that would cross an octave)\n", moved, skipped);

  auto report = akseq::edit::exportSong(in, decoded.value, program.value.image, out);
  if (!report.ok()) {
    std::printf("error: export: %s: %s\n", codeName(report.error.code), report.error.detail.c_str());
    return 1;
  }
  std::printf("exported    : %s (%zu bytes)\n", out.string().c_str(), report.value.bytesWritten);
  std::printf("sequence    : %zu bytes, %zu from the model, %zu preserved, coverage %d%%\n",
              report.value.sequenceBytes, report.value.eventBytesFromModel,
              report.value.preservedFromSource, report.value.eventCoveragePercent);

  // --- verification: reload what we wrote and diff it against the original -------------
  auto chain2 = loadChain(out);
  if (!chain2.ok()) {
    std::printf("FAIL: the exported file will not load: %s\n", chain2.error.detail.c_str());
    return 1;
  }
  auto program2 = flatten(chain2.value);
  if (!program2.ok()) {
    std::printf("FAIL: the exported file will not flatten: %s\n", program2.error.detail.c_str());
    return 1;
  }
  auto decoded2 = akao::decode(program2.value.image, program2.value.loadVma);
  if (!decoded2.ok()) {
    std::printf("FAIL: the exported file will not decode: %s\n", decoded2.error.detail.c_str());
    return 1;
  }

  if (decoded2.value.tracks.size() != before.tracks.size() ||
      decoded2.value.length != before.length) {
    std::printf("FAIL: the reloaded song has a different shape\n");
    return 1;
  }

  std::size_t changed = 0;
  std::size_t unexpected = 0;
  std::uint32_t firstUnexpected = 0;
  for (std::uint32_t i = 0; i < before.length; ++i) {
    const std::uint8_t was = program.value.image[before.offset + i];
    const std::uint8_t now = program2.value.image[decoded2.value.offset + i];
    if (was == now) continue;
    ++changed;
    if (!std::binary_search(intendedOffsets.begin(), intendedOffsets.end(), i)) {
      if (unexpected == 0) firstUnexpected = i;
      ++unexpected;
    }
  }

  // And the notes really did move.
  std::size_t keysShifted = 0;
  std::size_t keysWrong = 0;
  for (std::size_t t = 0; t < before.tracks.size(); ++t) {
    const auto& a = before.tracks[t].events;
    const auto& b = decoded2.value.tracks[t].events;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
      if (a[i].category != akseq::codec::akao::Category::Note) continue;
      if (b[i].key == a[i].key + semitones) {
        ++keysShifted;
      } else if (b[i].key != a[i].key) {
        ++keysWrong;
      }
    }
  }

  std::printf("verify      : %zu byte(s) changed, %zu of them intended\n", changed,
              changed - unexpected);
  std::printf("              %zu note(s) shifted by %+d, %zu shifted wrongly\n", keysShifted,
              semitones, keysWrong);
  if (unexpected != 0) {
    std::printf("FAIL: %zu byte(s) changed that the edit did not intend (first at 0x%X)\n",
                unexpected, firstUnexpected);
    return 1;
  }
  if (keysWrong != 0) {
    std::printf("FAIL: %zu note(s) did not land where the edit asked\n", keysWrong);
    return 1;
  }
  if (moved == 0 && semitones != 0) {
    std::printf("FAIL: no note moved\n");
    return 1;
  }
  std::printf("PASS: the export changed exactly the intended bytes, and it reloads\n");
  return 0;
}

// What values the control opcodes actually carry across the fixture set.
//
// This exists to settle interpretation questions with data instead of assumption: whether a
// ProgramChange operand indexes the sample bank directly or needs a base offset, and what ranges
// Volume, Expression and Pan really use. Guessing those wrong is audible and easy to miss.
int histogram(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    return notADirectory(dir);
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  std::map<std::uint8_t, std::size_t> opcodes;
  std::map<int, std::size_t> program;
  int programMin = 1 << 30;
  int programMax = -1;
  int volumeMin = 1 << 30, volumeMax = -1;
  int expressionMin = 1 << 30, expressionMax = -1;
  int panMin = 1 << 30, panMax = -1;
  std::map<int, std::size_t> panValues;
  std::size_t songs = 0;
  std::size_t tempoEvents = 0;
  std::map<int, std::size_t> tempos;
  int adsrRanges[6][2] = {{1 << 30, -1}, {1 << 30, -1}, {1 << 30, -1},
                          {1 << 30, -1}, {1 << 30, -1}, {1 << 30, -1}};
  const std::uint8_t adsrOpcodes[6] = {0xAD, 0xAE, 0xAF, 0xB1, 0xB2, 0xB7};

  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program_ = flatten(chain.value);
    if (!program_.ok()) continue;
    auto decoded = akao::decode(program_.value.image, program_.value.loadVma);
    if (!decoded.ok()) continue;
    ++songs;
    for (const auto& track : decoded.value.tracks) {
      for (const auto& e : track.events) {
        ++opcodes[e.opcode];
        switch (e.opcode) {
          case 0xA1:
          case 0xF2:
            ++program[e.operand];
            programMin = std::min(programMin, e.operand);
            programMax = std::max(programMax, e.operand);
            break;
          case 0xA3:
            volumeMin = std::min(volumeMin, e.operand);
            volumeMax = std::max(volumeMax, e.operand);
            break;
          case 0xA8:
            expressionMin = std::min(expressionMin, e.operand);
            expressionMax = std::max(expressionMax, e.operand);
            break;
          case 0xAA:
            ++panValues[e.operand];
            panMin = std::min(panMin, e.operand);
            panMax = std::max(panMax, e.operand);
            break;
          case 0xE8:
            ++tempoEvents;
            ++tempos[e.operand];
            break;
          default:
            for (int i = 0; i < 6; ++i) {
              if (e.opcode == adsrOpcodes[i]) {
                adsrRanges[i][0] = std::min(adsrRanges[i][0], e.operand);
                adsrRanges[i][1] = std::max(adsrRanges[i][1], e.operand);
              }
            }
            break;
        }
      }
    }
  }

  std::printf("songs       : %zu\n", songs);
  std::printf("opcodes used: %zu distinct\n", opcodes.size());

  std::printf("\nProgramChange (0xA1/0xF2) operand:\n");
  std::printf("  range     : %d .. %d   (%zu distinct value(s))\n", programMin, programMax,
              program.size());
  std::printf("  per value : ");
  for (const auto& [value, count] : program) std::printf("%d:%zu ", value, count);
  std::printf("\n");

  std::printf("\nVolume 0xA3 : %d .. %d\n", volumeMin, volumeMax);
  std::printf("Expression 0xA8 : %d .. %d\n", expressionMin, expressionMax);
  std::printf("Pan 0xAA    : %d .. %d   (%zu distinct value(s))\n", panMin, panMax,
              panValues.size());
  std::printf("  pan values: ");
  for (const auto& [value, count] : panValues) std::printf("%d(%zu) ", value, count);
  std::printf("\n");
  std::printf("Tempo 0xE8  : %zu event(s), values ", tempoEvents);
  for (const auto& [value, count] : tempos) std::printf("%d(%zu) ", value, count);
  std::printf("\n");
  const char* names[6] = {"AttackRate AD", "DecayRate AE", "SustainLevel AF",
                          "SustainRate B1", "ReleaseRate B2", "AttackMode B7"};
  std::printf("\nADSR operands:\n");
  for (int i = 0; i < 6; ++i) {
    std::printf("  %-16s : %d .. %d\n", names[i], adsrRanges[i][0], adsrRanges[i][1]);
  }

  std::printf("\nControl opcodes present (0xA0+), by opcode:\n");
  for (const auto& [op, count] : opcodes) {
    if (op < 0xA0) continue;
    std::printf("  0x%02X  %8zu\n", op, count);
  }

  std::printf("\nTimeSignature (0xFD) and Measure (0xFE):\n");
  {
    // These are read as operand PAIRS, so they need raw[0]/raw[1] rather than the one-byte operand.
    // The transport ribbon has to display a meter, so what the data actually contains matters.
    std::size_t sigEvents = 0;
    std::size_t measureEvents = 0;
    std::map<std::pair<int, int>, std::size_t> sigs;
    int measureMin = 1 << 30;
    int measureMax = -1;
    for (const auto& file : files) {
      auto chain = loadChain(file);
      if (!chain.ok()) continue;
      auto meterProgram = flatten(chain.value);
      if (!meterProgram.ok()) continue;
      auto decoded = akao::decode(meterProgram.value.image, meterProgram.value.loadVma);
      if (!decoded.ok()) continue;
      for (const auto& track : decoded.value.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xFD) {
            ++sigEvents;
            ++sigs[{static_cast<int>(e.raw[0]), static_cast<int>(e.raw[1])}];
          } else if (e.opcode == 0xFE) {
            ++measureEvents;
            const int value = static_cast<int>(e.raw[0] | (e.raw[1] << 8));
            measureMin = std::min(measureMin, value);
            measureMax = std::max(measureMax, value);
          }
        }
      }
    }
    std::printf("  TimeSignature events : %zu\n", sigEvents);
    std::printf("    distinct (ticksPerBeat, beatsPerMeasure): ");
    for (const auto& [pair, count] : sigs) {
      std::printf("%d/%d(x%zu) ", pair.first, pair.second, count);
    }
    std::printf("\n  Measure events       : %zu", measureEvents);
    if (measureEvents != 0) {
      std::printf("   value range %d..%d", measureMin, measureMax);
    }
    std::printf("\n");
  }

  std::printf("\nTop opcodes:\n");
  std::vector<std::pair<std::size_t, int>> sorted;
  for (const auto& [op, count] : opcodes) sorted.emplace_back(count, op);
  std::sort(sorted.rbegin(), sorted.rend());
  for (std::size_t i = 0; i < std::min<std::size_t>(sorted.size(), 16); ++i) {
    const int op = sorted[i].second;
    const char* name = "?";
    if (op <= 0x99) name = "note/tie/rest";
    else if (op >= 0xA0) name = akao::categoryName(akao::Category::Unknown);
    std::printf("  0x%02X  %8zu  %s\n", op, sorted[i].first, name);
  }
  return 0;
}

// Per-song tempo: the raw operand and the BPM it converts to, plus how long the song runs. Exists
// because the tempo conversion is easy to get wrong in a way that is invisible in the event dump —
// reading one byte of a two-byte operand produced a plausible-looking but completely wrong BPM.
#ifndef AKSEQ_NO_CHIP
int tempoReport(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    return 3;
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }
  std::size_t withTempo = 0;
  std::size_t total = 0;
  std::size_t songsThatChange = 0;
  std::size_t shown = 0;
  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program = flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) continue;

    // Count EVERY tempo event, not just the first. A song whose tempo changes mid-way is one the
    // player cannot currently render correctly, because it fixes the rate from the first event and
    // then schedules every cue at an absolute frame computed from it.
    std::uint16_t firstPeriod = 0;
    std::size_t tempoEvents = 0;
    std::vector<std::pair<std::int32_t, std::uint16_t>> points;  // tick, period
    for (const auto& track : decoded.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode != 0xE8) continue;
        const auto period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        if (period == 0) continue;
        ++tempoEvents;
        if (firstPeriod == 0) firstPeriod = period;
        points.emplace_back(e.tick, period);
      }
    }
    std::sort(points.begin(), points.end());
    bool varies = false;
    for (const auto& p : points) {
      if (p.second != firstPeriod) varies = true;
    }
    if (varies) ++songsThatChange;

    akseq::play::PlayerOptions options;
    akseq::play::Player player(decoded.value, options);
    ++total;
    if (firstPeriod != 0) ++withTempo;
    if (firstPeriod != 0 || total <= 6) {
      std::printf("%-42s period %6u -> %6.2f BPM   %7.2f s   %zu tempo event(s)%s\n",
                  file.filename().string().c_str(), firstPeriod, player.effectiveBpm(),
                  player.totalSeconds(), tempoEvents, varies ? "   <-- CHANGES MID-SONG" : "");
    }
    // A few of the changing ones in full, because the shape of the change is what matters.
    if (varies && shown < 6) {
      ++shown;
      std::printf("      tick -> period (BPM):");
      for (const auto& p : points) {
        const double bpm = 60.0 / (48.0 * (65536.0 / p.second) * (0x43D1 / (33868800.0 / 8.0)));
        std::printf("  %d->%u(%.1f)", p.first, p.second, bpm);
      }
      std::printf("\n");
    }
  }
  std::printf("\n%zu of %zu songs carry a Tempo event (the rest use the %.1f BPM default)\n",
              withTempo, total, akseq::play::PlayerOptions{}.defaultBpm);
  std::printf("%zu of %zu songs CHANGE TEMPO MID-SONG. All tempo events are honoured now, so the\n"
              "cues after a change land where the sequence asks for rather than where the opening\n"
              "tempo would have put them.\n",
              songsThatChange, total);
  return 0;
}
#endif  // AKSEQ_NO_CHIP

// Print the byte ranges of a sequence that no event determines.
//
// This is the decoder's blind spot made visible. Audio cannot play a note that is not in the model,
// and several songs decode at under 30% — so "a part is missing" and "these ranges are unclaimed"
// are the same statement, and the second one is actionable.
int gapReport(const fs::path& file) {
  auto chain = loadChain(file);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }
  auto ranges = akao::measure(decoded.value);
  if (!ranges.ok()) {
    std::printf("error: measure: %s\n", ranges.error.detail.c_str());
    return 1;
  }

  const auto& seq = decoded.value;
  std::size_t total = 0;
  for (const auto& r : ranges.value) total += r.end - r.begin;

  std::printf("%s\n", file.filename().string().c_str());
  std::printf("sequence    : %u bytes, %zu track(s), at image+%u (VMA 0x%08X)\n", seq.length,
              seq.tracks.size(), seq.offset, seq.vma);
  std::printf("unclaimed   : %zu byte(s) in %zu range(s)  = %.1f%% of the sequence\n", total,
              ranges.value.size(),
              seq.length ? 100.0 * static_cast<double>(total) / seq.length : 0.0);

  // Where does the first track start? Bytes before it are the pointer/index table, which is not an
  // event stream and is expected to be unclaimed.
  std::uint32_t firstTrack = 0xFFFFFFFFu;
  for (const auto& track : seq.tracks) firstTrack = std::min(firstTrack, track.offset);
  std::printf("first track : 0x%X  (bytes before it are table, not code)\n", firstTrack);

  std::vector<akao::ByteRange> sorted = ranges.value;
  std::sort(sorted.begin(), sorted.end(), [](const akao::ByteRange& a, const akao::ByteRange& b) {
    return (a.end - a.begin) > (b.end - b.begin);
  });
  std::size_t tableBytes = 0;
  std::size_t otherBytes = 0;
  for (const auto& r : sorted) {
    if (r.end <= firstTrack) {
      tableBytes += r.end - r.begin;
    } else {
      otherBytes += r.end - r.begin;
    }
  }
  std::printf("  before the first track (pointer/index table): %zu byte(s)\n", tableBytes);
  std::printf("  inside or after the tracks (code not walked): %zu byte(s)\n", otherBytes);

  std::printf("\nlargest unclaimed ranges after the first track:\n");
  std::size_t shown = 0;
  for (const auto& r : sorted) {
    if (r.end <= firstTrack) continue;
    if (shown++ >= 30) break;
    std::printf("  0x%06X .. 0x%06X  %6u byte(s)\n", r.begin, r.end, r.end - r.begin);
  }

  // Per-track: how far the walk got versus how much room the track occupies before the next one
  // starts. A track with a handful of events and a large span is a walk that STOPPED EARLY, which
  // is the difference between "the song has no more notes" and "we stopped reading".
  std::printf("\nper-track walk extent (end = next track's start, or the sequence end):\n");
  std::printf("   #   start     end    span   events   walked  unwalked\n");
  std::vector<std::pair<std::uint32_t, std::size_t>> order;
  for (std::size_t i = 0; i < seq.tracks.size(); ++i) order.emplace_back(seq.tracks[i].offset, i);
  std::sort(order.begin(), order.end());
  for (std::size_t k = 0; k < order.size(); ++k) {
    const std::size_t i = order[k].second;
    const auto& track = seq.tracks[i];
    const std::uint32_t begin = track.offset;
    const std::uint32_t end = (k + 1 < order.size()) ? order[k + 1].first : seq.length;
    std::uint32_t lastByte = begin;
    for (const auto& e : track.events) {
      lastByte = std::max(lastByte, e.offset + 1u + e.operandBytes);
    }
    const std::uint32_t span = end > begin ? end - begin : 0;
    const std::uint32_t walked = lastByte > begin ? lastByte - begin : 0;
    std::printf("  %2zu  0x%05X 0x%05X %6u %8zu %8u %9u%s\n", i, begin, end, span,
                track.events.size(), walked, span > walked ? span - walked : 0,
                (span > walked + 64) ? "   <-- stopped early" : "");
    // Why did it stop? The last event before the halt is the answer, so print it rather than guess.
    if (span > walked + 64 && !track.events.empty()) {
      const auto& last = track.events.back();
      auto j = order.begin();
      (void)j;
      std::printf("        last event: 0x%05X op=0x%02X %-20s target=0x%05X  next byte=0x%02X\n",
                  last.offset, last.opcode, last.mnemonic ? last.mnemonic : "?",
                  last.target,
                  static_cast<unsigned>(last.offset + 1 + last.operandBytes < seq.length
                                            ? program.value.image[seq.offset + last.offset + 1 +
                                                                  last.operandBytes]
                                            : 0));
    }
  }
  return 0;
}

// Drum kits: what 0xEC DrumOn actually points at.
//
// The opcode carries a 16-bit relative offset to a drum kit, computed from the byte after its two
// operands. For VERSION_1_0 a kit is twelve 5-byte records - articulation ID, relative unity key,
// 16-bit attenuation, pan - mapping drum keys 24..35 onto articulations. Nothing about that is
// guessable from the sequence alone, so this prints what is really there: if the offsets, the
// articulation IDs and the pans are all in range across the whole fixture set, the structure is
// confirmed and can be implemented; if they are noise, the interpretation is wrong.
// WHAT THE PLAYER WILL PLAY, which is the question a layout census cannot answer.
//
// The drum branch of `Player::apply` pitches a record's articulation by the RECORD's own relative unity
// key, not by the note that triggered it (a drum note ignores its octave), so this is that number: the
// SPU pitch register at 44.1 kHz and the same value in cents away from the sample's natural rate. A
// record that plays an octave high shows up here as +1200, not as a layout oddity.
void printDrumPitch(const akseq::play::AkaoBank& bank, std::uint8_t artId, std::uint8_t relKey) {
  if (artId >= bank.articulationCount()) {
    std::printf("  | art %u is past the bank's %zu articulations", artId, bank.articulationCount());
    return;
  }
  const auto& art = bank.articulations[artId];
  const int key = relKey != 0 ? relKey : 60;  // the Player's own fallback, reproduced here
  const std::uint16_t pitch = bank.pitchFor(key, artId, 44100);
  // 0x1000 is unity AT THE NATIVE RATE, which is the rate this call is made at, so this is the ratio to
  // the sample's natural rate and nothing else.
  constexpr double kUnity = 4096.0;
  const double cents = 1200.0 * std::log2(static_cast<double>(pitch) / kUnity);
  std::printf("  | art unity %3d fine %+3d  -> pitch 0x%04X  %+8.1f cents from natural", art.unityKey,
              art.fineTuneCents, pitch, cents);
}

int drumReport(const fs::path& source) {
  // A DIRECTORY IS THE CENSUS; A SINGLE FILE IS THE QUESTION ABOUT ONE SONG.
  //
  // The census prints the first eight kits and the records of the first two, because fifty kits are
  // unreadable otherwise. Those caps are also exactly what hides the kit a reader came for: `--drums
  // FF7PSF` never showed One-Winged Angel at all, and "the tool did not print it" reads far too easily
  // as "there is nothing there" (docs/13 section 5, rule 1). A file argument prints EVERY record.
  const bool singleSong = fs::is_regular_file(source);
  if (!singleSong && !fs::is_directory(source)) {
    std::printf("SKIP: no such file or directory: %s\n", source.string().c_str());
    return 3;
  }
  const std::vector<fs::path> files =
      singleSong ? std::vector<fs::path>{source} : collectMiniPsf(source);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", source.string().c_str());
    return 3;
  }
  const std::size_t kitCap = singleSong ? static_cast<std::size_t>(-1) : 8u;
  const std::size_t recordCap = singleSong ? static_cast<std::size_t>(-1) : 2u;

  std::size_t songsWithDrums = 0;
  std::size_t kits = 0;
  std::size_t records = 0;
  std::size_t artInRange = 0;
  std::size_t panInRange = 0;
  std::size_t zeroRecords = 0;
  int maxArt = -1;
  int minArt = 1 << 30;

  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program = flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) continue;
    const auto& seq = decoded.value;
    const auto& image = program.value.image;
    // The bank, so a record can be reported as the PITCH the Player will use and not only as a layout.
    const auto bank = akseq::play::AkaoBank::find(image);

    bool printedSong = false;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode != 0xEC) continue;
        const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
        const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
        ++kits;
        if (!printedSong) {
          ++songsWithDrums;
          printedSong = true;
        }
        const std::int64_t imageOffset = static_cast<std::int64_t>(seq.offset) + target;
        const bool inRange = target >= 0 && imageOffset >= 0 &&
                             imageOffset + 12 * 5 <= static_cast<std::int64_t>(image.size());
        if (kits <= kitCap) {
          std::printf("%-40s DrumOn at seq+0x%04X -> kit at seq+0x%04X (image+0x%06X) %s\n",
                      file.filename().string().c_str(), e.offset, static_cast<unsigned>(target),
                      static_cast<unsigned>(imageOffset), inRange ? "" : "OUT OF RANGE");
        }
        if (!inRange) continue;

        for (int k = 0; k < 12; ++k) {
          const std::size_t o = static_cast<std::size_t>(imageOffset) + static_cast<std::size_t>(k) * 5;
          const std::uint8_t artId = image[o + 0];
          const std::uint8_t relKey = image[o + 1];
          const std::uint16_t attenuation =
              static_cast<std::uint16_t>(image[o + 2] | (image[o + 3] << 8));
          const std::uint8_t pan = image[o + 4];
          const bool empty = (artId == 0 && relKey == 0 && attenuation == 0 && pan == 0);
          if (empty) {
            ++zeroRecords;
            continue;
          }
          ++records;
          if (artId < 93) {
            ++artInRange;
            maxArt = std::max(maxArt, static_cast<int>(artId));
            minArt = std::min(minArt, static_cast<int>(artId));
          }
          if (pan <= 127) ++panInRange;
          if (kits <= recordCap) {
            std::printf("      key %2d (midi %2d): art %3u  relUnity %3u  atten %5u  pan %3u",
                        k, 24 + k, artId, relKey, attenuation, pan);
            if (bank.has_value()) printDrumPitch(*bank, artId, relKey);
            std::printf("\n");
          }
        }
      }
    }
  }

  std::printf("\nsongs with a DrumOn     : %zu\n", songsWithDrums);
  std::printf("kits                    : %zu\n", kits);
  std::printf("non-empty drum records  : %zu  (empty: %zu)\n", records, zeroRecords);
  if (records != 0) {
    std::printf("articulation id in 0..92: %zu / %zu   (range %d..%d)\n", artInRange, records,
                minArt == 1 << 30 ? -1 : minArt, maxArt);
    std::printf("pan in 0..127           : %zu / %zu\n", panInRange, records);
  }
  const bool confirmed = records > 0 && artInRange * 100 >= records * 95;
  std::printf("\n%s: the 12x5-byte drum kit layout is %s by the data\n", confirmed ? "CONFIRMED" : "NOT CONFIRMED",
              confirmed ? "supported" : "NOT supported");
  return confirmed ? 0 : 1;
}

// Where each song loops, in ticks.
//
// The decoder records the loop as BYTE offsets. Playback schedules in ticks, so the conversion is
// the thing that matters - and how much of the song is inside the loop decides whether re-entering
// it needs full per-track state restored or is simply a restart.
int loopReport(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    return 3;
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  std::size_t songs = 0;
  std::size_t withLoop = 0;
  std::size_t startsAtZero = 0;
  std::size_t wholeSong = 0;
  std::size_t withUnreachable = 0;
  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program = flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) continue;
    ++songs;

    std::optional<std::int32_t> start;
    std::int32_t end = 0;
    std::int32_t last = 0;
    for (const auto& track : decoded.value.tracks) {
      for (const auto& e : track.events) {
        last = std::max(last, e.tick + std::max(e.duration, 1));
        if (!track.loops) continue;
        if (e.offset == track.loopPoint) start = start ? std::min(*start, e.tick) : e.tick;
        if (e.offset == track.loopEnd) end = std::max(end, e.tick);
      }
    }
    if (!start || end <= *start) {
      std::printf("%-44s no counted loop\n", file.filename().string().c_str());
      continue;
    }
    ++withLoop;
    if (*start == 0) ++startsAtZero;
    // The range reported is the one the PLAYER will use, not the raw LoopUntil tick. The player extends
    // the end to the song's end, because every looping track in this set carries music past its
    // LoopUntil and a loop closing there would discard it. Reporting the raw tick here would describe a
    // loop the engine does not take, which is how the truncation went unnoticed in the first place.
    end = std::max(end, last);
    if (end >= last - 1) ++wholeSong;
    // How many tracks loop, and how many still carry music past the loop end. The second number is the
    // invariant: it must be 0. Anything else means a loop is discarding music.
    std::size_t tracks = 0;
    std::size_t looping = 0;
    std::size_t continues = 0;
    for (const auto& track : decoded.value.tracks) {
      ++tracks;
      if (!track.loops) continue;
      ++looping;
      std::int32_t trackLast = 0;
      for (const auto& e : track.events) {
        trackLast = std::max(trackLast, e.tick + std::max(e.duration, 1));
      }
      if (trackLast > end) ++continues;
    }
    std::printf("%-44s loop %6d .. %6d of %6d ticks  (%2.0f%% of the song)  %s"
                "  [%zu/%zu loop, %zu past the loop end]\n",
                file.filename().string().c_str(), *start, end, last,
                last ? 100.0 * (end - *start) / last : 0.0, *start == 0 ? "from start  " : "            ",
                looping, tracks, continues);
    if (continues != 0) ++withUnreachable;
  }

  std::printf("\nsongs                 : %zu\n", songs);
  std::printf("with a counted loop   : %zu\n", withLoop);
  std::printf("  starting at tick 0  : %zu\n", startsAtZero);
  std::printf("  spanning to the end : %zu\n", wholeSong);
  // The invariant. Non-zero means a loop is discarding music, which is the bug this census was
  // extended to find: the player used to close the loop at the LoopUntil tick and every looping track
  // in the set carries music past that point.
  std::printf("  DISCARDS music past the loop end : %zu  (must be 0)\n", withUnreachable);
  return 0;
}

// Run the driver and report what it does to the SPU registers.
//
// `Machine` already records every SPU access with its value and instruction index - its own header
// calls this "the raw material for oracle O-1". This prints it. The point is to answer questions the
// FORMAT DOCUMENTATION does not: AKAO's vibrato rate has no stated unit, and the only honest way to
// learn it is to watch the driver move the pitch register.
int spuTrace(const fs::path& path, std::size_t maxInstructions, std::uint32_t focusAddress,
             std::size_t showCount) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto driver = parseExe(chain.value.front().exe);
  if (!driver.ok()) {
    std::printf("error: driver EXE: %s\n", driver.error.detail.c_str());
    return 1;
  }

  emu::Machine machine;
  machine.loadImage(program.value.image, program.value.loadVma);
  machine.setEntry(driver.value.initialPc, driver.value.initialSp);
  const emu::RunStats stats = machine.run(maxInstructions);

  const auto& accesses = machine.spuAccesses();
  std::printf("executed    : %zu instructions, %zu cycles, %zu VBlank(s)\n", stats.instructions,
              stats.cycles, machine.vblanks());
  std::printf("final PC    : 0x%08X   stopped: %s\n", stats.finalPc, stats.stopReason.c_str());
  std::printf("SPU accesses: %zu (%zu write(s))\n", accesses.size(),
              std::count_if(accesses.begin(), accesses.end(),
                            [](const emu::RegisterAccess& a) { return a.isWrite; }));

  // Group writes by register so the shape of the driver's behaviour is visible: which registers it
  // touches at all is as informative as the values.
  std::map<std::uint32_t, std::vector<std::pair<std::uint32_t, std::size_t>>> writes;
  for (const auto& a : accesses) {
    if (a.isWrite) writes[a.address].emplace_back(a.value, a.instruction);
  }
  std::printf("\nSPU registers written (%zu distinct):\n", writes.size());
  std::size_t shown = 0;
  for (const auto& [address, values] : writes) {
    if (shown++ >= 200) {
      std::printf("  ... %zu more\n", writes.size() - 200);
      break;
    }
    // THE VALUES, not just the count. Which registers the driver touches is the shape of its behaviour;
    // the VALUES are what the hardware actually used, which is what settles a question about where a
    // sample starts, loops and ends. Printing only "1 write(s)" left the one number that matters on
    // the floor.
    std::printf("  0x%08X  %5zu write(s)", address, values.size());
    if (!values.empty()) {
      std::printf("  first=0x%04X", values.front().first);
      if (values.size() > 1) std::printf(" last=0x%04X", values.back().first);
    }
    if (address >= 0x1F801C00u && address < 0x1F801D80u) {
      const std::uint32_t offset = (address - 0x1F801C00u) % 0x10u;
      // 0x0C is the voice's ADSR CURRENT VOLUME, not the repeat address - the repeat address is 0x0E.
      // Every voice register pair is 0x10 apart, so the eight are 0x0 volL, 0x2 volR, 0x4 pitch,
      // 0x6 startAddr, 0x8 adsr1, 0xA adsr2, 0xC adsrCurVol, 0xE repeatAddr.
      const char* what = offset == 0x0 ? "volL" : offset == 0x2 ? "volR"
                          : offset == 0x4 ? "pitch" : offset == 0x6 ? "startAddr"
                          : offset == 0x8 ? "adsr1" : offset == 0xA ? "adsr2"
                          : offset == 0xC ? "adsrCurVol" : offset == 0xE ? "repeatAddr" : "?";
      const std::uint32_t voice = (address - 0x1F801C00u) / 0x10u;
      std::printf("  voice %2u %s", voice, what);
    } else if (address >= 0x1F801D80u && address < 0x1F801E00u) {
      // THE CONTROL AND REVERB BLOCK, which is NOT more voice registers.
      //
      // Voice registers stop at 0x1F801D7E (voice 23); voices 24-31 live at 0x1F801E00. Everything
      // between is the SPU's control block, and naming it as voice 26 or 27 - which this did - is how
      // 0x1F801DA2, the reverb work-area base, came out labelled "voice 26 volR".
      switch (address) {
        case 0x1F801D80u: std::printf("  main volume left"); break;
        case 0x1F801D82u: std::printf("  main volume right"); break;
        case 0x1F801D84u: std::printf("  REVERB OUTPUT VOLUME left"); break;
        case 0x1F801D86u: std::printf("  REVERB OUTPUT VOLUME right"); break;
        case 0x1F801D88u: std::printf("  key on, voices 0-23"); break;
        case 0x1F801D8Cu: std::printf("  key on, voices 24-31"); break;
        case 0x1F801D90u: std::printf("  key off, voices 0-23"); break;
        case 0x1F801D94u: std::printf("  key off, voices 24-31"); break;
        case 0x1F801D98u: std::printf("  pitch modulation, voices 0-23"); break;
        case 0x1F801D9Cu: std::printf("  pitch modulation, voices 24-31"); break;
        case 0x1F801DA0u: std::printf("  noise on"); break;
        case 0x1F801DA2u: std::printf("  reverb work-area base"); break;
        case 0x1F801DA4u: std::printf("  reverb work-area end"); break;
        case 0x1F801DA6u: std::printf("  SPU transfer address"); break;
        case 0x1F801DA8u: std::printf("  SPU transfer data"); break;
        case 0x1F801DAAu: std::printf("  SPU control (reverb master enable, bit 7)"); break;
        case 0x1F801DACu: std::printf("  reverb volume / delay"); break;
        case 0x1F801DAEu: std::printf("  (0xDAE)"); break;
        case 0x1F801DB0u: std::printf("  CD volume left"); break;
        case 0x1F801DB2u: std::printf("  CD volume right"); break;
        case 0x1F801DB4u: std::printf("  external volume left"); break;
        case 0x1F801DB6u: std::printf("  external volume right"); break;
        case 0x1F801DB8u: std::printf("  current main volume left"); break;
        case 0x1F801DBAu: std::printf("  current main volume right"); break;
        default:
          if (address >= 0x1F801DC0u) {
            std::printf("  reverb coefficient %u", (address - 0x1F801DC0u) / 2u);
          } else {
            std::printf("  (control block)");
          }
          break;
      }
      // The VALUES, which is the whole reason this block is interesting: the reverb output volume is
      // the wet level, and until now only the number of writes was printed.
      std::printf("  values:");
      std::size_t shownValues = 0;
      for (const auto& [value, instruction] : values) {
        (void)instruction;
        if (shownValues++ >= 6) {
          std::printf(" ...");
          break;
        }
        std::printf(" 0x%04X", value & 0xFFFFu);
      }
    }
    std::printf("\n");
  }

  if (focusAddress != 0) {
    const auto it = writes.find(focusAddress);
    if (it == writes.end()) {
      std::printf("\n0x%08X was never written by the driver.\n", focusAddress);
      return 1;
    }
    std::printf("\n0x%08X - %zu write(s), in order (instruction, value):\n", focusAddress,
                it->second.size());
    for (std::size_t i = 0; i < std::min(showCount, it->second.size()); ++i) {
      std::printf("  %8zu  0x%04X\n", it->second[i].second, it->second[i].first);
    }
    std::set<std::uint32_t> distinct;
    for (const auto& [value, instruction] : it->second) distinct.insert(value);
    std::printf("  ... %zu distinct value(s) over %zu write(s)\n", distinct.size(), it->second.size());
  }
  return 0;
}

// ---------------------------------------------------------------------------
// --probe: run the driver and watch it DRIVE, not just boot
// ---------------------------------------------------------------------------
//
// `--spu` reports the shape of the driver's set-up (which registers it touches, once each).
// It cannot report the MUSIC, because it collapses every register to a count. The question
// "which sample does the driver actually play?" is a question about a SEQUENCE of writes over
// time, so this mode prints a timestamped transaction log plus a ring of recent PCs.
//
// The ring is the part that answers "why is it not playing": when the machine stops producing
// SPU traffic, the last few thousand PCs say exactly which poll it is sitting in, and
// together with the I_STAT/I_MASK values printed beside each entry that is enough to name
// the thing it is waiting for without guessing.

namespace {

const char* dataRegisterName(std::uint32_t address) {
  if (address >= 0x1F801C00u && address < 0x1F801D80u) {
    const std::uint32_t offset = (address - 0x1F801C00u) % 0x10u;
    const std::uint32_t voice = (address - 0x1F801C00u) / 0x10u;
    static thread_local char buffer[32];
    const char* what = offset == 0x0 ? "volL" : offset == 0x2 ? "volR"
                        : offset == 0x4 ? "pitch" : offset == 0x6 ? "startAddr"
                        : offset == 0x8 ? "adsr1" : offset == 0xA ? "adsr2"
                        : offset == 0xC ? "adsrCurVol" : offset == 0xE ? "repeatAddr" : "?";
    std::snprintf(buffer, sizeof(buffer), "voice %2u %s", voice, what);
    return buffer;
  }
  switch (address) {
    case 0x1F801D80u: return "main volL";
    case 0x1F801D82u: return "main volR";
    case 0x1F801D84u: return "reverb out L";
    case 0x1F801D86u: return "reverb out R";
    case 0x1F801D88u: return "key on 0-23";
    case 0x1F801D8Cu: return "key on 24-31";
    case 0x1F801D90u: return "key off 0-23";
    case 0x1F801D94u: return "key off 24-31";
    case 0x1F801D98u: return "pitch mod 0-23";
    case 0x1F801D9Cu: return "pitch mod 24-31";
    case 0x1F801DA0u: return "noise on";
    case 0x1F801DA2u: return "reverb base";
    case 0x1F801DA4u: return "reverb end";
    case 0x1F801DA6u: return "transfer addr";
    case 0x1F801DA8u: return "transfer data";
    case 0x1F801DAAu: return "SPUCNT";
    case 0x1F801DACu: return "transfer ctrl";
    case 0x1F801DAEu: return "SPUSTAT";
    case 0x1F801DB0u: return "CD volL";
    case 0x1F801DB2u: return "CD volR";
    default: return "(control)";
  }
}

int probe(const fs::path& path, std::size_t maxInstructions, std::size_t tailEntries,
          std::size_t spuLimit, std::size_t stride, std::uint32_t kickFlag) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto driver = parseExe(chain.value.front().exe);
  if (!driver.ok()) {
    std::printf("error: driver EXE: %s\n", driver.error.detail.c_str());
    return 1;
  }

  emu::Machine machine;
  machine.loadImage(program.value.image, program.value.loadVma);
  machine.setEntry(driver.value.initialPc, driver.value.initialSp);

  // --- the transaction log -------------------------------------------------
  struct Event {
    std::size_t instruction;
    std::uint32_t pc;
    std::uint32_t address;
    std::uint32_t value;
    unsigned width;
    const char* kind;   // "spu", "spuRead", "io", "ioRead"
  };
  std::vector<Event> events;

  // --- the PC ring ---------------------------------------------------------
  // One sample every `stride` instructions. A stride of 64 keeps the cost negligible and still
  // resolves a long tail; a stride of 1 turns the ring into a genuine instruction trace, which is
  // what is needed to see a jump the driver took 200 instructions before it parked.
  // Heap, not stack: a stride-1 ring is deliberately large, and a 1 MB local array overflows the
  // default 1 MB thread stack (it took the probe process down with 0xC00000FD before this moved).
  const std::size_t kRing = 1u << 18;   // 262,144 entries at stride 1
  const std::size_t kSample = stride != 0 ? stride : 64;
  std::vector<std::uint32_t> ring(kRing, 0);
  std::size_t ringAt = 0;
  std::size_t ringFilled = 0;

  std::size_t spuSeen = 0;
  std::size_t ioSeen = 0;
  std::uint32_t lastIStat = 1u;
  std::uint32_t lastIMask = 0u;
  std::size_t kicks = 0;
  std::uint32_t lastVblank = 0;

  std::size_t executed = 0;
  for (; executed < maxInstructions; ++executed) {
    if ((executed % kSample) == 0) {
      ring[ringAt] = machine.pc();
      ringAt = (ringAt + 1) % kRing;
      if (ringFilled < kRing) ++ringFilled;
    }

    const std::uint32_t pcBefore = machine.pc();
    machine.run(1);

    // THE VBLANK SUBSTITUTION.
    //
    // The driver parks at 0x800294A4, which spins while the halfword at $gp+0xC4 is non-zero. It
    // set that halfword itself one instruction earlier and calls a library routine that expects a
    // HARDWARE interrupt to clear it: 0x800293F4 sets the flag, 0x8002940C calls the library,
    // 0x800294AC waits. Nothing in the guest clears it, and the driver never installs the
    // exception vector at 0x80000080 - the real PS1 kernel owns that address and calls the
    // registered handler, and this machine HLEs the kernel without a callback path into guest
    // code.
    //
    // So on every VBlank the hardware raises, clear the flag once. This stands in for exactly one
    // missing mechanism - interrupt delivery into the guest - and changes nothing else. The kick
    // count is printed, so a trace that used it can never be mistaken for an unassisted run.
    const std::uint32_t vblanksNow = static_cast<std::uint32_t>(machine.vblanks());
    if (kickFlag != 0 && vblanksNow != lastVblank) {
      lastVblank = vblanksNow;
      machine.write32(kickFlag, 0);
      ++kicks;
    }

    const auto& spu = machine.spuAccesses();
    for (; spuSeen < spu.size(); ++spuSeen) {
      const auto& a = spu[spuSeen];
      if (events.size() < spuLimit) {
        events.push_back(Event{executed, pcBefore, a.address, a.value, 2,
                               a.isWrite ? "spu" : "spuRead"});
      }
    }
    const auto& io = machine.ioAccesses();
    for (; ioSeen < io.size(); ++ioSeen) {
      const auto& a = io[ioSeen];
      if (events.size() < spuLimit + 200) {
        events.push_back(Event{executed, pcBefore, a.address, a.value, 4,
                               a.isWrite ? "io" : "ioRead"});
      }
    }

    // Interrupt-controller state, reported only when it CHANGES: the acknowledgement from the
    // guest is the thing that proves an interrupt was actually serviced.
    const std::uint32_t iStat = machine.read32(0x1F801070u);
    const std::uint32_t iMask = machine.read32(0x1F801074u);
    if (iStat != lastIStat || iMask != lastIMask) {
      lastIStat = iStat;
      lastIMask = iMask;
      if (events.size() < spuLimit + 200) {
        events.push_back(Event{executed, pcBefore, 0x1F801070u, iStat, 0, "irq"});
      }
    }
  }

  std::printf("probe       : %s\n", path.filename().string().c_str());
  std::printf("executed    : %zu instructions, %zu VBlank(s)\n", executed, machine.vblanks());
  std::printf("final PC    : 0x%08X\n", machine.pc());
  std::printf("SPU writes  : %zu   SPU accesses: %zu\n",
              std::count_if(machine.spuAccesses().begin(), machine.spuAccesses().end(),
                            [](const emu::RegisterAccess& a) { return a.isWrite; }),
              machine.spuAccesses().size());
  std::printf("I_STAT      : 0x%08X   I_MASK: 0x%08X\n", machine.read32(0x1F801070u),
              machine.read32(0x1F801074u));
  std::printf("interrupts  : %zu delivered, %zu callback delivery(s) skipped\n",
              machine.interruptDeliveries(), machine.callbackDeliveriesSkipped());
  std::printf("DMA ch4     : %zu transfer(s), %zu halfword(s)\n", machine.dmaTransfers(),
              machine.dmaWords());

  std::printf("\ntransaction log (%zu event(s)):\n", events.size());
  std::size_t shown = 0;
  for (const auto& e : events) {
    if (shown++ >= spuLimit + 200) {
      std::printf("  ... %zu more\n", events.size() - (spuLimit + 200));
      break;
    }
    std::printf("  i=%-12zu pc=0x%08X  %-22s 0x%08X = 0x%04X\n", e.instruction, e.pc,
                e.kind, e.address, e.value & 0xFFFFu);
  }

  std::printf("\nlast %zu PC sample(s) (one every %zu instructions; oldest first):\n", tailEntries,
              kSample);
  const std::size_t available = std::min(tailEntries, ringFilled);
  for (std::size_t i = 0; i < available; ++i) {
    const std::size_t index = (ringAt + kRing - available + i) % kRing;
    const std::size_t sampleIndex = (executed / kSample) - (available - i);
    std::printf("  i=%-9zu 0x%08X\n", sampleIndex * kSample,
                static_cast<unsigned>(ring[index]));
  }
  return 0;
}

}  // namespace

// Change a song's time signature and write it out, then PROVE the edit is surgical.
//
// A meter change is two operand bytes inside one 0xFD event, so the strongest available check is the
// same one the note edit uses: reload the written file, compare the two sequence images byte for
// byte, and assert that exactly the bytes the edit intended are the ones that moved.
// An edit must not touch the tag section.
//
// It is stored as raw bytes and written back verbatim, so a difference here means the container was
// rebuilt wrongly. Worth checking on the user's own files rather than only reasoning about it: the tag
// section is where the title and the author live, and it is also where a code-page bug would show up
// last and worst, since a re-encode would mangle exactly the text nobody can read back.
bool verifyTagSection(const Psf& before, const Psf& after, const char* what) {
  if (before.tagSection == after.tagSection) return true;
  std::printf("FAIL: %s changed the tag section (%zu -> %zu bytes)\n", what,
              before.tagSection.size(), after.tagSection.size());
  return false;
}

int setMeter(const fs::path& in, int numerator, int denominator, const fs::path& out) {
  auto chain = loadChain(in);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }

  int wasPerBeat = 0, wasNum = 0, wasDen = 0;
  const bool had = akseq::edit::findTimeSignature(decoded.value, &wasPerBeat, &wasNum, &wasDen);
  if (had) {
    std::printf("meter before: %d/%d  (ticksPerBeat %d)\n", wasNum, wasDen, wasPerBeat);
  } else {
    std::printf("meter before: none declared\n");
  }

  auto change = akseq::edit::setTimeSignature(decoded.value, numerator, denominator);
  if (!change.ok()) {
    std::printf("error: %s: %s\n", codeName(change.error.code), change.error.detail.c_str());
    return 1;
  }
  std::printf("edit        : %d/%d -> %d/%d at sequence byte 0x%X (track %zu, event %zu)\n",
              change.value.numeratorBefore, change.value.denominatorBefore,
              change.value.numeratorAfter, change.value.denominatorAfter, change.value.offset,
              change.value.track, change.value.eventIndex);

  auto report = akseq::edit::exportSong(in, decoded.value, program.value.image, out);
  if (!report.ok()) {
    std::printf("error: export: %s: %s\n", codeName(report.error.code), report.error.detail.c_str());
    return 1;
  }
  std::printf("exported    : %s (%zu bytes)\n", out.string().c_str(), report.value.bytesWritten);

  // --- verification: reload and diff ---------------------------------------------------
  auto chain2 = loadChain(out);
  if (!chain2.ok()) {
    std::printf("FAIL: the exported file will not load: %s\n", chain2.error.detail.c_str());
    return 1;
  }
  auto program2 = flatten(chain2.value);
  if (!program2.ok()) {
    std::printf("FAIL: the exported file will not flatten: %s\n", program2.error.detail.c_str());
    return 1;
  }
  auto decoded2 = akao::decode(program2.value.image, program2.value.loadVma);
  if (!decoded2.ok()) {
    std::printf("FAIL: the exported file will not decode: %s\n", decoded2.error.detail.c_str());
    return 1;
  }

  if (!verifyTagSection(chain.value.back(), chain2.value.back(), "--set-meter")) return 1;

  std::size_t changed = 0;
  std::size_t unexpected = 0;
  std::uint32_t firstUnexpected = 0;
  for (std::uint32_t i = 0; i < decoded.value.length; ++i) {
    const std::uint8_t before = program.value.image[decoded.value.offset + i];    const std::uint8_t nowByte = program2.value.image[decoded2.value.offset + i];
    if (before == nowByte) continue;
    ++changed;
    // The event's own opcode byte is at `offset`; its two operands are the next two bytes.
    const bool intended = i == change.value.offset + 1 || i == change.value.offset + 2;
    if (!intended) {
      if (unexpected == 0) firstUnexpected = i;
      ++unexpected;
    }
  }
  int afterPerBeat = 0, afterNum = 0, afterDen = 0;
  const bool isNow = akseq::edit::findTimeSignature(decoded2.value, &afterPerBeat, &afterNum, &afterDen);
  std::printf("verify      : %zu byte(s) changed, %zu of them the two meter operands\n", changed,
              changed - unexpected);
  if (isNow) std::printf("              reloaded meter: %d/%d\n", afterNum, afterDen);
  (void)afterPerBeat;

  if (unexpected != 0) {
    std::printf("FAIL: %zu byte(s) changed that the edit did not intend (first at 0x%X)\n",
                unexpected, firstUnexpected);
    return 1;
  }
  if (!isNow || afterNum != numerator || afterDen != denominator) {
    std::printf("FAIL: the reloaded meter is not the one that was asked for\n");
    return 1;
  }
  std::printf("PASS: the meter edit changed exactly its two operand bytes, and it reloads\n");
  return 0;
}

// Insert or remove a note and prove the edit did not retime anything.
//
// A note byte carries its own duration, so the tick of every later event is the running sum of those
// durations. The operations in akseq::edit therefore subdivide and merge rather than splice, and this
// checks the property that makes that worth doing: after the edit, EVERY OTHER EVENT IS STILL AT THE
// SAME TICK. A note editor that moves the rest of the song when you add a note is not an editor.
int editNote(const fs::path& in, std::size_t track, std::size_t eventIndex, bool insert, int key,
             const fs::path& out) {
  auto chain = loadChain(in);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }
  if (track >= decoded.value.tracks.size()) {
    std::printf("error: no track %zu (the song has %zu)\n", track, decoded.value.tracks.size());
    return 1;
  }

  // Snapshot the timeline before the edit. This is the reference the check compares against.
  struct Snap {
    std::int32_t tick;
    int category;
    int key;
    std::int32_t duration;
  };
  std::vector<std::vector<Snap>> before;
  before.reserve(decoded.value.tracks.size());
  for (const auto& tr : decoded.value.tracks) {
    std::vector<Snap> row;
    row.reserve(tr.events.size());
    for (const auto& e : tr.events) {
      row.push_back(Snap{e.tick, static_cast<int>(e.category), e.key, e.duration});
    }
    before.push_back(std::move(row));
  }
  const std::uint32_t sizeBefore = decoded.value.size;

  std::vector<akseq::edit::Shift> shifts;
  const auto result = insert
                          ? akseq::edit::insertNote(decoded.value, track, eventIndex, key, &shifts)
                          : akseq::edit::deleteNote(decoded.value, track, eventIndex, &shifts);
  if (!result.ok()) {
    std::printf("error: %s: %s\n", codeName(result.error.code), result.error.detail.c_str());
    return 1;
  }
  const auto& edit = result.value;
  std::printf("%s  : track %zu event %zu, %+d byte at 0x%X\n", insert ? "insert" : "delete",
              edit.track, edit.eventIndex, edit.delta, edit.offset);
  std::printf("          predecessor %d -> %d ticks, note itself %d ticks, key %d\n",
              edit.predecessorTicksBefore, edit.predecessorTicksAfter, edit.insertedTicks, edit.key);
  std::printf("          sequence %u -> %u bytes\n", sizeBefore,
              static_cast<unsigned>(decoded.value.size));

  auto report =
      akseq::edit::exportSong(in, decoded.value, program.value.image, out, shifts);
  if (!report.ok()) {
    std::printf("error: export: %s: %s\n", codeName(report.error.code), report.error.detail.c_str());
    return 1;
  }
  std::printf("exported: %s (%zu bytes)\n", out.string().c_str(), report.value.bytesWritten);

  // --- reload and verify --------------------------------------------------------------
  auto chain2 = loadChain(out);
  if (!chain2.ok()) {
    std::printf("FAIL: the exported file will not load: %s\n", chain2.error.detail.c_str());
    return 1;
  }
  auto program2 = flatten(chain2.value);
  if (!program2.ok()) {
    std::printf("FAIL: the exported file will not flatten: %s\n", program2.error.detail.c_str());
    return 1;
  }
  auto decoded2 = akao::decode(program2.value.image, program2.value.loadVma);
  if (!decoded2.ok()) {
    std::printf("FAIL: the exported file will not decode: %s\n", decoded2.error.detail.c_str());
    return 1;
  }

  if (decoded2.value.tracks.size() != before.size()) {
    std::printf("FAIL: the reloaded song has %zu track(s), not %zu\n", decoded2.value.tracks.size(),
                before.size());
    return 1;
  }
  const int expectedDelta = insert ? 1 : -1;
  if (static_cast<int>(edit.delta) != expectedDelta) {
    std::printf("FAIL: the edit reported delta %d\n", edit.delta);
    return 1;
  }

  // Every track but the edited one must be untouched, and the edited one must differ by exactly the
  // one event - with every surviving event at the tick it had.
  std::size_t movedTicks = 0;
  for (std::size_t t = 0; t < before.size(); ++t) {
    const auto& nowRow = decoded2.value.tracks[t].events;
    if (t != track) {
      bool same = nowRow.size() == before[t].size();
      for (std::size_t i = 0; same && i < nowRow.size(); ++i) {
        same = nowRow[i].tick == before[t][i].tick && nowRow[i].key == before[t][i].key &&
               nowRow[i].duration == before[t][i].duration;
      }
      if (!same) {
        std::printf("FAIL: track %zu changed, and it was not the edited one\n", t);
        return 1;
      }
      continue;
    }

    // The edited track: the same events, plus or minus the one at `eventIndex`, all at their old
    // ticks. Compared by walking both lists rather than by index, because the inserted event shifts
    // every later index by one.
    std::vector<Snap> after;
    after.reserve(nowRow.size());
    for (const auto& e : nowRow) {
      after.push_back(Snap{e.tick, static_cast<int>(e.category), e.key, e.duration});
    }
    if (after.size() != before[t].size() + static_cast<std::size_t>(expectedDelta)) {
      std::printf("FAIL: the edited track has %zu event(s), expected %zu\n", after.size(),
                  before[t].size() + static_cast<std::size_t>(expectedDelta));
      return 1;
    }
    std::size_t a = 0;
    std::size_t b = 0;
    while (a < after.size() || b < before[t].size()) {
      if (insert && a < after.size() && b < before[t].size() && a == edit.eventIndex) {
        ++a;  // the inserted event
        continue;
      }
      if (!insert && b < before[t].size() && b == edit.eventIndex) {
        ++b;  // the removed event
        continue;
      }
      if (a >= after.size() || b >= before[t].size()) {
        std::printf("FAIL: the edited track's events do not line up\n");
        return 1;
      }
      if (after[a].tick != before[t][b].tick) {
        ++movedTicks;
      }
      ++a;
      ++b;
    }
  }

  if (movedTicks != 0) {
    std::printf("FAIL: %zu event(s) moved to a different tick; a note edit must not retime the "
                "song\n",
                movedTicks);
    return 1;
  }

  const int noteDelta = static_cast<int>(decoded2.value.noteCount) -
                        static_cast<int>(decoded.value.noteCount);
  std::printf("verify  : notes %zu -> %zu (%+d), every other event still at its original tick\n",
              decoded.value.noteCount, decoded2.value.noteCount, noteDelta);
  if (noteDelta != (insert ? 1 : -1)) {
    std::printf("FAIL: the reloaded song's note count moved by %d, not %d\n", noteDelta,
                insert ? 1 : -1);
    return 1;
  }
  std::printf("PASS: the note edit reloads, and nothing was retimed\n");
  return 0;
}

// Change a song's tempo and prove the edit is surgical AND that it means what it says.
//
// Two independent things are checked, because they can fail separately:
//   * the bytes: reload the written file and confirm exactly the two tempo operands moved;
//   * the meaning: build a Player over the reloaded file and confirm its `effectiveBpm` is the tempo
//     that was asked for. `setTempo` writes the period with `periodForBpm` and playback reads it back
//     with `bpmForPeriod`; if those two disagree, the edit writes one tempo and plays another, and
//     the byte diff above would still pass. That is the same shape of mistake as the tempo map that
//     rejected every event while reporting a period.
// A census of the vibrato opcodes.
//
// docs/08 has recorded vibrato as blocked on "an undocumented rate unit" for many rounds. That claim
// is worth testing rather than repeating: if the operands cluster into a small set of musical values,
// the unit can be inferred from the data, which is exactly how the meter and tempo were unblocked.
//
// 0xB4 Vibrato has THREE operand bytes and 0xB5 VibratoDepth has one, so the first question is which
// operand is which - a distribution that takes only a handful of distinct values per position says so.
// The sample bank: every articulation, as a table.
//
// Written because the user said they would map FF7's samples by hand. Everything needed for that is
// already in AkaoBank - where each articulation's sample starts, where it loops, the eight ADSR fields,
// and the key that plays it at its natural rate - but nothing printed it as a table, and the bank is
// not in the sequence: it is found structurally in the flattened driver image.
//
// The LENGTH printed is the distance to the next articulation's start. That is an upper bound rather
// than the sample's real length: articulations can share a sample, and the true end is in the ADPCM
// blocks' end flags. It is printed because a rough size is more useful than none, and labelled a bound.
int bankReport(const fs::path& path) {
  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("error: %s\n", chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto bank = akseq::play::AkaoBank::find(program.value.image);
  if (!bank.has_value()) {
    std::printf("%s\n  no sample bank found in the flattened image\n",
                path.filename().string().c_str());
    return 1;
  }
  const auto& b = bank.value();
  std::printf("%s\n", path.filename().string().c_str());
  std::printf("  SPU destination 0x%05X   sample section %zu bytes at image +0x%X\n", b.spuDest,
              b.samples.size(), b.sampleOffsetInImage);
  std::printf("  %zu articulation(s)\n\n", b.articulationCount());
  std::printf("  idx   SPU start   SPU loop    bound  unity  fine   ADSR fields (ar dr sl sr rr am sm rm)\n");
  for (std::size_t i = 0; i < b.articulations.size(); ++i) {
    const auto& a = b.articulations[i];
    // The next DISTINCT start, not simply the next record: several articulations sharing one sample
    // would otherwise all report a bound of zero.
    const auto* coll = b.collectionForArticulation(i);
    std::uint32_t next = coll ? (coll->spuDest + static_cast<std::uint32_t>(coll->samples.size()))
                              : (b.spuDest + static_cast<std::uint32_t>(b.samples.size()));
    for (const auto& other : b.articulations) {
      if (other.spuStart > a.spuStart && other.spuStart < next) next = other.spuStart;
    }
    const std::uint32_t bound = next > a.spuStart ? next - a.spuStart : 0;
    std::printf("  %4zu   0x%06X   0x%06X  %6u  %5d  %+4d   ", i, a.spuStart, a.spuLoop, bound,
                a.unityKey, a.fineTuneCents);
    for (std::uint8_t f : a.adsrFields) std::printf("%3u ", f);
    std::printf("\n");
  }
  return 0;
}

// Modulation SPANS over the whole collection: where each track's vibrato or tremolo is switched on and
// off, with the settings in force. This is what the track list's badges and the modal will read, so it
// is checked against the real songs before any of that is built - the data layer is the part that can
// be wrong in a way the UI would faithfully draw.
int modulationReport(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    return 3;
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  std::size_t songs = 0;
  std::size_t songsWithSpans = 0;
  std::size_t spans = 0;
  std::size_t vibrato = 0;
  std::size_t tremolo = 0;
  std::size_t stillOn = 0;
  std::map<int, std::size_t> shapes;
  std::map<int, std::size_t> rates;
  std::map<int, std::size_t> depths;
  std::size_t longestSpan = 0;
  std::string longestWhere;
  // A span that never had a depth modulate nothing, so counting them is a sanity check on both this
  // analysis and the operand reading: if 0xB5 is really the depth, they should be rare.
  std::size_t zeroDepth = 0;

  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program = flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) continue;
    ++songs;

    const auto found = akseq::edit::modulationSpans(decoded.value);
    if (!found.empty()) ++songsWithSpans;
    for (const auto& s : found) {
      ++spans;
      if (s.isTremolo) ++tremolo; else ++vibrato;
      if (s.stillOn) ++stillOn;
      ++shapes[s.shape];
      ++rates[s.rate];
      ++depths[s.depth];
      if (s.depth == 0) ++zeroDepth;
      const std::size_t length = static_cast<std::size_t>(std::max(s.endTick - s.startTick, 0));
      if (length > longestSpan) {
        longestSpan = length;
        longestWhere = file.filename().string() + " track " + std::to_string(s.track);
      }
    }
  }

  std::printf("modulation spans over %zu song(s), %zu with at least one span\n\n", songs,
              songsWithSpans);
  std::printf("spans        : %zu  (%zu vibrato, %zu tremolo)\n", spans, vibrato, tremolo);
  std::printf("still on at the end of their track : %zu\n", stillOn);
  std::printf("with no depth (modulate nothing)   : %zu\n", zeroDepth);
  std::printf("longest span : %zu ticks  (%s)\n", longestSpan, longestWhere.c_str());
  auto dump = [](const char* what, const std::map<int, std::size_t>& m) {
    std::printf("%s:", what);
    std::size_t shown = 0;
    for (const auto& [value, count] : m) {
      if (shown++ == 12) { std::printf(" ..."); break; }
      std::printf(" %d x%zu", value, count);
    }
    std::printf("\n");
  };
  dump("shapes used  ", shapes);
  dump("rates used   ", rates);
  dump("depths used  ", depths);
  return 0;
}

int vibratoReport(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    return 3;
  }
  const auto files = collectMiniPsf(dir);
  if (files.empty()) {
    std::printf("SKIP: no .minipsf fixtures in %s\n", dir.string().c_str());
    return 3;
  }

  struct Census {
    std::size_t events = 0;
    // Per operand position, how often each byte value occurs.
    std::array<std::map<int, std::size_t>, 3> values;
    std::size_t operandBytes = 0;
  };
  std::map<int, Census> byOpcode;  // opcode -> census
  std::size_t songs = 0;
  std::size_t songsWithVibrato = 0;

  for (const auto& file : files) {
    auto chain = loadChain(file);
    if (!chain.ok()) continue;
    auto program = flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) continue;
    ++songs;
    bool saw = false;
    for (const auto& track : decoded.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode != 0xB4 && e.opcode != 0xB5 && e.opcode != 0xB6 && e.opcode != 0xDD) continue;
        Census& c = byOpcode[e.opcode];
        ++c.events;
        c.operandBytes = e.operandBytes;
        for (std::uint8_t k = 0; k < e.operandBytes && k < 3; ++k) ++c.values[k][e.raw[k]];
        saw = true;
      }
    }
    if (saw) ++songsWithVibrato;
  }

  std::printf("vibrato census over %zu song(s), %zu with a vibrato opcode\n\n", songs,
              songsWithVibrato);
  for (const auto& [opcode, c] : byOpcode) {
    const char* name = opcode == 0xB4   ? "Vibrato (0xB4)"
                       : opcode == 0xB5 ? "VibratoDepth (0xB5)"
                       : opcode == 0xB6 ? "VibratoOff (0xB6)"
                                        : "VibratoDepthFade (0xDD)";
    std::printf("%-24s %6zu event(s), %u operand byte(s)\n", name, c.events,
                static_cast<unsigned>(c.operandBytes));
    for (std::size_t k = 0; k < c.operandBytes && k < 3; ++k) {
      const auto& m = c.values[k];
      if (m.empty()) continue;
      int lo = 255;
      int hi = 0;
      for (const auto& [value, count] : m) {
        lo = std::min(lo, value);
        hi = std::max(hi, value);
      }
      std::printf("    operand %zu: %zu distinct, range %d..%d", k, m.size(), lo, hi);
      // The most common few, so the shape is visible rather than only the extremes.
      std::vector<std::pair<std::size_t, int>> ranked;
      for (const auto& [value, count] : m) ranked.emplace_back(count, value);
      std::sort(ranked.rbegin(), ranked.rend());
      std::printf("   most common:");
      for (std::size_t i = 0; i < ranked.size() && i < 6; ++i) {
        std::printf(" %d(x%zu)", ranked[i].second, ranked[i].first);
      }
      std::printf("\n");
    }
  }
  return 0;
}

int setTempo(const fs::path& in, double bpm, const fs::path& out) {
  auto chain = loadChain(in);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }

  std::uint16_t wasPeriod = 0;
  double wasBpm = 0.0;
  const bool had = akseq::edit::findTempo(decoded.value, &wasPeriod, &wasBpm);
  std::printf("tempo before: %s\n",
              had ? (std::to_string(wasBpm) + " BPM (period " + std::to_string(wasPeriod) + ")")
                        .c_str()
                  : "none declared");

  akseq::play::PlayerOptions beforeOptions;
  akseq::play::Player before(decoded.value, beforeOptions);
  const double secondsBefore = before.totalSeconds();

  auto change = akseq::edit::setTempo(decoded.value, bpm);
  if (!change.ok()) {
    std::printf("error: %s: %s\n", codeName(change.error.code), change.error.detail.c_str());
    return 1;
  }
  std::printf("edit        : %.2f -> period %u = %.2f BPM at sequence byte 0x%X\n",
              change.value.bpmRequested, change.value.periodAfter, change.value.bpmAfter,
              change.value.offset);

  auto report = akseq::edit::exportSong(in, decoded.value, program.value.image, out);
  if (!report.ok()) {
    std::printf("error: export: %s: %s\n", codeName(report.error.code), report.error.detail.c_str());
    return 1;
  }
  std::printf("exported    : %s (%zu bytes)\n", out.string().c_str(), report.value.bytesWritten);

  // --- reload ---------------------------------------------------------------------------
  auto chain2 = loadChain(out);
  if (!chain2.ok()) {
    std::printf("FAIL: the exported file will not load: %s\n", chain2.error.detail.c_str());
    return 1;
  }
  auto program2 = flatten(chain2.value);
  if (!program2.ok()) {
    std::printf("FAIL: the exported file will not flatten: %s\n", program2.error.detail.c_str());
    return 1;
  }
  auto decoded2 = akao::decode(program2.value.image, program2.value.loadVma);
  if (!decoded2.ok()) {
    std::printf("FAIL: the exported file will not decode: %s\n", decoded2.error.detail.c_str());
    return 1;
  }

  if (!verifyTagSection(chain.value.back(), chain2.value.back(), "--set-tempo")) return 1;

  std::size_t changed = 0;
  std::size_t unexpected = 0;
  std::uint32_t firstUnexpected = 0;
  for (std::uint32_t i = 0; i < decoded.value.length; ++i) {
    const std::uint8_t a = program.value.image[decoded.value.offset + i];
    const std::uint8_t b = program2.value.image[decoded2.value.offset + i];
    if (a == b) continue;
    ++changed;
    const bool intended = i == change.value.offset + 1 || i == change.value.offset + 2;
    if (!intended) {
      if (unexpected == 0) firstUnexpected = i;
      ++unexpected;
    }
  }
  std::printf("verify bytes: %zu changed, %zu of them the two tempo operands\n", changed,
              changed - unexpected);
  if (unexpected != 0) {
    std::printf("FAIL: %zu byte(s) changed that the edit did not intend (first at 0x%X)\n",
                unexpected, firstUnexpected);
    return 1;
  }

  // --- does it MEAN what it says? ---------------------------------------------------------
  akseq::play::PlayerOptions afterOptions;
  akseq::play::Player after(decoded2.value, afterOptions);
  const double played = after.effectiveBpm();
  const double secondsAfter = after.totalSeconds();
  std::printf("verify play : the reloaded song plays at %.2f BPM over %.2f s (was %.2f BPM / "
              "%.2f s)\n",
              played, secondsAfter, wasBpm, secondsBefore);

  if (std::fabs(played - change.value.bpmAfter) > 0.01) {
    std::printf("FAIL: the player reads back %.4f BPM but the edit wrote %.4f - the writer and the "
                "reader disagree\n",
                played, change.value.bpmAfter);
    return 1;
  }
  if (!had || std::fabs(played - bpm) > std::max(0.05, bpm * 0.001)) {
    std::printf("FAIL: asked for %.2f BPM and got %.2f\n", bpm, played);
    return 1;
  }
  // Slower must mean longer, and faster shorter. A tempo edit that does not move the duration is
  // not being applied to playback at all.
  const bool slower = bpm < wasBpm;
  if ((slower && !(secondsAfter > secondsBefore)) || (!slower && !(secondsAfter < secondsBefore))) {
    std::printf("FAIL: %.2f BPM should have made the song %s, but it went from %.2f s to %.2f s\n",
                bpm, slower ? "longer" : "shorter", secondsBefore, secondsAfter);
    return 1;
  }
  std::printf("PASS: two operand bytes, and the reloaded song plays at the tempo that was set\n");
  return 0;
}

// Retune one note to any key, crossing octaves if it has to, and prove nothing else moved.
//
// Two things must hold and they fail independently:
//   * NO TICK MOVES. A note byte carries its own duration, so inserting anything into a track is
//     normally a timing edit. Control events carry no timing, so an octave event does not - and that
//     is the whole reason this is safe rather than a duration split that might not be expressible.
//   * NO OTHER NOTE CHANGES PITCH. The octave has to be set back afterwards or every later note in
//     the track moves with it. That is the failure this check exists for, and a tick comparison alone
//     would not catch it.
int retuneNote(const fs::path& in, std::size_t track, std::size_t eventIndex, int newKey,
               const fs::path& out) {
  auto chain = loadChain(in);
  if (!chain.ok()) {
    std::printf("error: %s: %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }
  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: %s: %s\n", codeName(decoded.error.code), decoded.error.detail.c_str());
    return 1;
  }
  if (track >= decoded.value.tracks.size() ||
      eventIndex >= decoded.value.tracks[track].events.size()) {
    std::printf("error: no such event\n");
    return 1;
  }

  struct Snap {
    std::int32_t tick;
    int key;
    int category;
  };
  std::vector<std::vector<Snap>> before;
  for (const auto& tr : decoded.value.tracks) {
    std::vector<Snap> row;
    for (const auto& e : tr.events) row.push_back(Snap{e.tick, e.key, static_cast<int>(e.category)});
    before.push_back(std::move(row));
  }
  const int keyBefore = decoded.value.tracks[track].events[eventIndex].key;
  const std::uint32_t sizeBefore = decoded.value.size;

  std::vector<akseq::edit::Shift> shifts;
  auto result = akseq::edit::setNoteKeyAcrossOctaves(decoded.value, track, eventIndex, newKey,
                                                    &shifts);
  if (!result.ok()) {
    std::printf("error: %s: %s\n", codeName(result.error.code), result.error.detail.c_str());
    return 1;
  }
  std::printf("retune : track %zu event %zu, key %d -> %d, %zu byte(s) inserted at 0x%X\n", track,
              result.value.eventIndex, result.value.keyBefore, result.value.keyAfter, shifts.size(),
              result.value.offset);
  std::printf("         sequence %u -> %u bytes\n", sizeBefore,
              static_cast<unsigned>(decoded.value.size));

  auto report = akseq::edit::exportSong(in, decoded.value, program.value.image, out, shifts);
  if (!report.ok()) {
    std::printf("error: export: %s: %s\n", codeName(report.error.code), report.error.detail.c_str());
    return 1;
  }
  auto chain2 = loadChain(out);
  if (!chain2.ok()) {
    std::printf("FAIL: the exported file will not load: %s\
", chain2.error.detail.c_str());
    return 1;
  }
  if (!verifyTagSection(chain.value.back(), chain2.value.back(), "--edit-note key")) return 1;
  auto program2 = flatten(chain2.value);
  if (!program2.ok()) {
    std::printf("FAIL: the exported file will not flatten: %s\n", program2.error.detail.c_str());
    return 1;
  }
  auto decoded2 = akao::decode(program2.value.image, program2.value.loadVma);
  if (!decoded2.ok()) {
    std::printf("FAIL: the exported file will not decode: %s\n", decoded2.error.detail.c_str());
    return 1;
  }

  // Compare track by track, allowing for the two control events that were inserted.
  std::size_t movedTicks = 0;
  std::size_t changedKeys = 0;
  for (std::size_t t = 0; t < before.size() && t < decoded2.value.tracks.size(); ++t) {
    // Walk both event lists by TICK, not by index: the inserted control events share a tick with the
    // note they bracket, so an index comparison would misalign every later event.
    std::vector<Snap> after;
    for (const auto& e : decoded2.value.tracks[t].events) {
      after.push_back(Snap{e.tick, e.key, static_cast<int>(e.category)});
    }
    // Every original event must still be present, at its tick, with its key - except the one retuned.
    std::size_t a = 0;
    for (std::size_t b = 0; b < before[t].size(); ++b) {
      const Snap& want = before[t][b];
      // Find the next event at or after this tick that has the wanted category.
      while (a < after.size() &&
             (after[a].tick < want.tick ||
              (after[a].tick == want.tick && after[a].category != want.category))) {
        ++a;
      }
      if (a >= after.size()) {
        std::printf("FAIL: track %zu lost an event at tick %d\n", t, want.tick);
        return 1;
      }
      if (after[a].tick != want.tick) {
        ++movedTicks;
      }
      const bool isTarget = (t == track && b == eventIndex);
      if (!isTarget && want.category == static_cast<int>(akseq::codec::akao::Category::Note) &&
          after[a].key != want.key) {
        ++changedKeys;
      }
      if (isTarget && after[a].key != newKey) {
        std::printf("FAIL: the note was moved to key %d, not %d\n", after[a].key, newKey);
        return 1;
      }
      ++a;
    }
  }

  if (movedTicks != 0) {
    std::printf("FAIL: %zu event(s) moved to a different tick\n", movedTicks);
    return 1;
  }
  if (changedKeys != 0) {
    std::printf("FAIL: %zu OTHER note(s) changed pitch - the octave was not restored\n", changedKeys);
    return 1;
  }
  if (decoded2.value.noteCount != decoded.value.noteCount) {
    std::printf("FAIL: the note count changed (%zu -> %zu)\n", decoded.value.noteCount,
                decoded2.value.noteCount);
    return 1;
  }
  std::printf("verify : key %d -> %d, every other note unchanged, no tick moved, %zu notes\n",
              keyBefore, newKey, decoded2.value.noteCount);
  std::printf("PASS: the note crosses octaves, and nothing else moved\n");
  return 0;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    usage();
    return 2;
  }

  // THE BANK OPTIONS ARE LIFTED OUT FIRST. `--ff4-bank` and `--ff4-spc` describe the BANK a mode renders
  // through, and every mode below is dispatched on `argv[1]` with fixed positional arguments after it -
  // so an option that could appear anywhere has to be removed before that dispatch rather than catered
  // for in each of the twenty modes. Removing the pair shifts the array left in place, which keeps every
  // positional argument where the mode expects it.
  for (int i = 1; i < argc;) {
    const std::string option = argv[i];
    if (option == "--ff8-no-merge") {
      g_ff8NoMerge = true;
      for (int j = i; j + 1 <= argc; ++j) argv[j] = argv[j + 1];
      --argc;
      continue;
    }
    if (option == "--ff9-no-merge") {
      g_ff9NoMerge = true;
      for (int j = i; j + 1 <= argc; ++j) argv[j] = argv[j + 1];
      --argc;
      continue;
    }
    if (option == "--ff4-bank" || option == "--ff4-spc") {
      if (i + 1 >= argc) {
        std::printf("error: %s needs a file\n", option.c_str());
        return 2;
      }
      (option == "--ff4-bank" ? g_ff4RomPath : g_ff4SpcPath) = fs::path(argv[i + 1]);
      for (int j = i; j + 2 <= argc; ++j) argv[j] = argv[j + 2];
      argc -= 2;
      continue;
    }
    ++i;
  }
  if (argc < 2) {
    std::printf("error: --ff4-bank/--ff4-spc need a mode to act on\n");
    return 2;
  }

  const std::string arg1 = argv[1];
  if (arg1 == "--help" || arg1 == "-h") {
    usage();
    return 0;
  }
  if (arg1 == "--verify") {
    if (argc < 3) {
      std::printf("error: --verify needs a directory\n");
      return 2;
    }
    return verify(fs::path(argv[2]));
  }
  if (arg1 == "--disasm") {
    if (argc < 3) {
      std::printf("error: --disasm needs a file\n");
      return 2;
    }
    const std::size_t maxEvents =
        (argc > 3) ? static_cast<std::size_t>(std::atoll(argv[3])) : kNoEventLimit;
    const int rc = disasm(fs::path(argv[2]), maxEvents);
    return rc;
  }
  // FF8 (AKAO VERSION_3_1) INPUT DRIVER: the headless half of the app's open path. `--ff8-import`
  // reports what the conversion produced, `--ff8-render` renders it through the real Player and the
  // synthesized bank, which is how "does it make sound" is checked without a GUI, and `--ff8-sample-map`
  // dumps the source-sample identity table the oracle audit compares a register trace against.
  if (arg1 == "--ff8-import" || arg1 == "--ff8-render" || arg1 == "--ff8-sample-map") {
    if (argc < 3) {
      std::printf("error: %s needs a .psf/.minipsf file [out.wav] [seconds] [rateHz]\n", arg1.c_str());
      return 2;
    }
    auto chain = loadChain(fs::path(argv[2]));
    if (!chain.ok()) {
      std::printf("error: chain: %s\n", akseq::base::codeName(chain.error.code));
      return 1;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      std::printf("error: flatten: %s\n", program.error.detail.c_str());
      return 1;
    }
    if (!akao::looksLikeFf8Image(program.value.image)) {
      std::printf("error: this is not an FF8 image (no FF8 PSF driver marker; a .psf without its "
                  "ff8.psflib is refused)\n");
      return 1;
    }
    akao::Ff8ImportOptions importOptions;
    importOptions.mergeEmptyTracks = !g_ff8NoMerge;
    auto imported = akao::importFf8(program.value.image, program.value.loadVma, importOptions);
    if (!imported.ok()) {
      std::printf("error: FF8 import: %s: %s\n", akseq::base::codeName(imported.error.code),
                  imported.error.detail.c_str());
      return 1;
    }
    const akao::Ff8Import& song = imported.value;
    std::printf("ff8        : %s\n", argv[2]);
    std::printf("sequence   : %d tracks, %zu notes, %.2f s at the file's tempo\n",
                song.stats.sourceTracks, song.sequence.noteCount, song.stats.sequenceSeconds);
    std::printf("converted  : %zu tracks kept, %d dropped (%d alias), %d program(s), %d sample(s), "
                "%d sample bytes\n",
                song.sequence.tracks.size(), song.stats.droppedTracks, song.stats.droppedAliasTracks,
                song.stats.programs, song.stats.samples, song.stats.sampleBytes);
    std::printf("tracks     : %d source; %d merged into %d channels; %d empty dropped; merge %s\n",
                song.stats.sourceTracks, song.stats.mergedTracks, song.stats.mergedLanes,
                song.stats.droppedEmptyTracks, song.stats.mergeFailed ? "FAILED (dense overlap)" : "ok");
    std::printf("notes      : %d region, %d direct-art, %d drum; %d baked program changes\n",
                song.stats.melodicRegionNotes, song.stats.directArtNotes, song.stats.drumNotes,
                song.stats.programSwitches);
    std::printf("bank       : spuDest 0x%X, %zu sample bytes, %zu articulations%s\n",
                song.bank.spuDest, song.bank.samples.size(), song.bank.articulations.size(),
                song.bank.empty() ? " (EMPTY - would not play)" : "");
    for (const auto& line : song.stats.diagnostics) std::printf("  %s\n", line.c_str());
    for (std::size_t i = 0; i < std::min<std::size_t>(song.programArtIds.size(), 6); ++i) {
      const auto& art = song.bank.articulations[i];
      std::printf("  program %zu: art %d, spuStart 0x%X, spuLoop 0x%X, unity %d, tune %d cents\n", i,
                  song.programArtIds[i], art.spuStart, art.spuLoop, art.unityKey, art.fineTuneCents);
    }
    if (arg1 == "--ff8-sample-map") {
      // THE AUDIT'S INPUT, machine-readable TSV on stdout. `spuStart`/`spuLoop` are the REAL FF8 driver's
      // SSA/LSA BYTE addresses (collection destination + art offset), which is exactly what the trace's
      // register values are in units of 8; `bankStart`/`bankLoop` are where the same bytes landed in the
      // synthesized FF7-style section. Programs follow so a trace ADSR can be compared with the program
      // the converted note would select.
      std::printf("#samples\tcollection\tcollectionSpuDest\tsourceOffset\tsourceLength\t"
                  "sourceLoopOffset\tspuStart\tspuLoop\tbankStart\tbankLoop\tart\tunityKey\t"
                  "pitchRaw\tadsr1\tadsr2\ttraceSsaReg\ttraceLsaReg\taliasArts\tartLoops\r\n");
      for (const auto& s : song.samples) {
        std::string aliases;
        for (std::size_t a = 0; a < s.arts.size(); ++a) {
          if (a != 0) aliases += ',';
          aliases += std::to_string(s.arts[a]);
        }
        std::string artLoops;
        for (std::size_t a = 0; a < s.artLoops.size(); ++a) {
          if (a != 0) artLoops += ',';
          artLoops += std::to_string(s.artLoops[a].first) + ":0x" +
                      [&] {
                        char buf[16];
                        std::snprintf(buf, sizeof(buf), "%X",
                                      static_cast<unsigned>(s.artLoops[a].second));
                        return std::string(buf);
                      }();
        }
        std::printf("sample\t%d\t0x%X\t0x%X\t%u\t0x%X\t0x%X\t0x%X\t0x%X\t0x%X\t%d\t%d\t%d\t0x%X\t0x%X\t"
                    "0x%X\t0x%X\t%s\t%s\r\n",
                    s.collection, s.collectionSpuDest, s.sourceOffset, s.sourceLength,
                    s.sourceLoopOffset, s.spuStart, s.spuLoop, s.bankStart, s.bankLoop, s.art,
                    s.unityKey, s.pitchMultiplierRaw, static_cast<unsigned>(s.adsr1),
                    static_cast<unsigned>(s.adsr2), static_cast<unsigned>(s.spuStart / 8),
                    static_cast<unsigned>(s.spuLoop / 8), aliases.c_str(), artLoops.c_str());
      }
      std::printf("#programs\tprogram\tart\trow\tadsr1\tadsr2\tf0\tf1\tf2\tf3\tf4\tf5\tf6\tf7\r\n");
      for (std::size_t p = 0; p < song.bank.articulations.size(); ++p) {
        const auto& art = song.bank.articulations[p];
        const int artId = p < song.programArtIds.size() ? song.programArtIds[p] : -1;
        const int row = p < song.programRow.size() ? song.programRow[p] : -1;
        const auto& f = art.adsrFields;
        // The inverse of `fieldsFromRegister`, the same packing the FF7 record uses (akao_bank.cpp).
        const std::uint16_t adsr1 = static_cast<std::uint16_t>(
            ((f[5] & 4u) ? 0x8000u : 0u) | (static_cast<std::uint16_t>(f[0] & 0x7Fu) << 8) |
            (static_cast<std::uint16_t>(f[1] & 0x0Fu) << 4) | static_cast<std::uint16_t>(f[2] & 0x0Fu));
        const std::uint16_t adsr2 = static_cast<std::uint16_t>(
            ((f[6] & 4u) ? 0x8000u : 0u) | ((f[6] & 2u) ? 0x4000u : 0u) |
            (static_cast<std::uint16_t>(f[3] & 0x7Fu) << 6) | ((f[7] & 4u) ? 0x20u : 0u) |
            static_cast<std::uint16_t>(f[4] & 0x1Fu));
        std::printf("program\t%zu\t%d\t%d\t0x%X\t0x%X", p, artId, row,
                    static_cast<unsigned>(adsr1), static_cast<unsigned>(adsr2));
        for (std::uint8_t field : art.adsrFields) std::printf("\t%u", static_cast<unsigned>(field));
        std::printf("\r\n");
      }
      // THE CONVERTED TIMELINE the trace is aligned against: the tempo map (FF7-rescaled periods) and every
      // note with the bank program whose articulation it will sound. `program` is the current `0xA1` value
      // in that track at the note's tick.
      // THE DRUM KIT, when the song has one: the audio-side records the oracle needs to explain drum
      // pitch (key index, art, relative unity key, attenuation/pan). Pitch for a drum voice depends on
      // these fields, which are not part of the FF7 articulation the converted bank carries.
      std::printf("#drums\tkey\tart\trelUnity\tattack\tsustainRate\tsustainMode\treleaseRate\t"
                  "attenuation\tpanReverb\r\n");
      for (std::size_t k = 0; k < song.drums.size(); ++k) {
        const akao::Ff8DrumVoice& d = song.drums[k];
        std::printf("drum\t%zu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\r\n", k, d.art, d.relUnity,
                    d.attack, d.sustainRate, d.sustainMode, d.releaseRate, d.attenuation, d.panReverb);
      }
      std::printf("#notes\troad\ttrack\ttick\tkey\tduration\tprogram\tart\ttuning\ttranspose\r\n");
      for (std::size_t t = 0; t < song.sequence.tracks.size(); ++t) {
        const auto& track = song.sequence.tracks[t];
        int currentProgram = -1;
        int currentTuning = 0;
        int currentTranspose = 0;
        for (const auto& e : track.events) {
          if (e.opcode == 0xE8 && e.operandBytes >= 2) {
            const std::uint16_t period =
                static_cast<std::uint16_t>(e.raw[0] | (static_cast<std::uint16_t>(e.raw[1]) << 8));
            std::printf("tempo\t%d\t%u\r\n", static_cast<int>(e.tick), static_cast<unsigned>(period));
          }
          if (e.opcode == 0xA1 && e.operandBytes >= 1) currentProgram = e.operand;
          // The pitch-affecting track state the FF7 Player applies at note-on: 0xD8 tuning (signed byte,
          // one octave span) and 0xC0 transpose (semitones). The oracle needs both to explain a traced PITCH.
          if (e.opcode == 0xD8 && e.operandBytes >= 1) {
            currentTuning = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          }
          if (e.opcode == 0xC0 && e.operandBytes >= 1) {
            currentTranspose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          }
          if (e.category == akao::Category::Note) {
            const int artId =
                currentProgram >= 0 && currentProgram < static_cast<int>(song.programArtIds.size())
                    ? song.programArtIds[static_cast<std::size_t>(currentProgram)]
                    : -1;
            std::printf("note\t%zu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\r\n", t, static_cast<int>(e.tick), e.key,
                        e.duration, currentProgram, artId, currentTuning, currentTranspose);
          }
        }
      }
      return 0;
    }
    if (arg1 == "--ff8-import") {
      // THE FULL PROGRAM -> SOURCE -> BANK TABLE, for independent cross-checking of the oracle audit and
      // of an exported image. `driverSsa`/`driverLsa` are the real FF8 driver's byte addresses (SSA/LSA
      // register values are these / 8); `bankStart`/`bankLoop` are the synthesized FF7-style addresses.
      std::printf("#programs\tprogram\tart\trow\tcollection\tdriverSsa\tdriverLsa\tbankStart\t"
                  "bankLoop\tunityKey\ttuneCents\tadsr1\tadsr2\r\n");
      for (std::size_t p = 0; p < song.bank.articulations.size(); ++p) {
        const auto& art = song.bank.articulations[p];
        const int artId = p < song.programArtIds.size() ? song.programArtIds[p] : -1;
        const int row = p < song.programRow.size() ? song.programRow[p] : -1;
        int collection = -1;
        std::uint32_t driverSsa = 0;
        std::uint32_t driverLsa = 0;
        for (const auto& origin : song.samples) {
          if (std::find(origin.arts.begin(), origin.arts.end(), artId) != origin.arts.end()) {
            collection = origin.collection;
            driverSsa = origin.spuStart;
            driverLsa = origin.spuLoop;
            break;
          }
        }
        std::printf("program\t%zu\t%d\t%d\t%d\t0x%X\t0x%X\t0x%X\t0x%X\t%d\t%d\t-\t-\r\n", p, artId, row,
                    collection, driverSsa, driverLsa, art.spuStart, art.spuLoop, art.unityKey,
                    art.fineTuneCents);
      }
      std::printf("#samples\tcollection\tcollectionSpuDest\tsourceOffset\tsourceLength\t"
                  "sourceLoopOffset\tspuStart\tspuLoop\tbankStart\tbankLoop\tart\tunityKey\t"
                  "pitchRaw\tadsr1\tadsr2\taliasArts\r\n");
      for (const auto& s : song.samples) {
        std::string aliases;
        for (std::size_t a = 0; a < s.arts.size(); ++a) {
          if (a != 0) aliases += ',';
          aliases += std::to_string(s.arts[a]);
        }
        std::printf("sample\t%d\t0x%X\t0x%X\t%u\t0x%X\t0x%X\t0x%X\t0x%X\t0x%X\t%d\t%d\t%d\t0x%X\t0x%X\t%s\r\n",
                    s.collection, s.collectionSpuDest, s.sourceOffset, s.sourceLength,
                    s.sourceLoopOffset, s.spuStart, s.spuLoop, s.bankStart, s.bankLoop, s.art,
                    s.unityKey, s.pitchMultiplierRaw, static_cast<unsigned>(s.adsr1),
                    static_cast<unsigned>(s.adsr2), aliases.c_str());
      }
      // THE PROGRAM SPAN THE EXPORT HAS TO SATISFY: a `0xA1` operand is one byte and the FF7 host's record
      // table holds 128 records, so the largest operand the converted sequence bakes must be < 128.
      int maxA1 = -1;
      int programCount = 0;
      for (const auto& track : song.sequence.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xA1 && e.operandBytes >= 1) maxA1 = std::max(maxA1, e.operand);
        }
      }
      programCount = maxA1 + 1;
      std::printf("a1         : max operand %d, program span %d, bank programs %zu, bank bytes %zu\n",
                  maxA1, programCount, song.bank.articulations.size(), song.bank.samples.size());
      return song.sequence.tracks.empty() ? 1 : 0;
    }
#ifndef AKSEQ_NO_CHIP
    if (song.sequence.tracks.empty() || song.bank.empty()) {
      std::printf("error: nothing to render (no tracks or empty bank)\n");
      return 1;
    }
    const fs::path outPath = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::atof(argv[4]) : 45.0;
    const unsigned rate = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 44100u;
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    std::vector<std::int16_t> stereo(frames * 2, 0);
    {
      akseq::play::PlayerOptions options;
      options.sampleRate = rate;
      options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      options.playbackSeconds = seconds;
      options.loop = false;
      akseq::play::Player player(song.sequence, options);
      constexpr std::size_t kChunk = 512;
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t n = std::min(kChunk, frames - done);
        player.render(stereo.data() + done * 2, n);
        done += n;
      }
    }
    std::int32_t peak = 0;
    double sum = 0.0;
    for (auto sample : stereo) {
      peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
      sum += static_cast<double>(sample) * static_cast<double>(sample);
    }
    const double rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
    std::printf("render     : %.2f s at %u Hz, peak %d, RMS %.1f\n", seconds, rate, peak, rms);
    if (!outPath.empty()) {
      if (!akseq::play::writeWav(outPath.string(), stereo, rate)) {
        std::printf("error: cannot write %s\n", outPath.string().c_str());
        return 1;
      }
      std::printf("wrote      : %s\n", outPath.string().c_str());
    }
    return rms > 1.0 ? 0 : 1;
#else
    std::printf("error: this build has no chip layer, so --ff8-render cannot run\n");
    return 1;
#endif
  }
  // THE PLAYSTATION NON-AKAO INPUT DRIVERS (2026-10-20, docs/100-105): Sony PSY-Q SEQ+VAB (FF5 PSX,
  // FF Origins FF1) and the TOSE "SNTp" engine (FF6 PSX, Chrono Trigger PSX). `--psx-import` is the
  // headless half of the app's open path for both families; `--psx-render` plays the converted model
  // through the real Player and the song's own synthesized bank, so "does it make sound" is checkable
  // without a GUI. Detection is structural; the family and game are named from the bytes.
  if (arg1 == "--psx-import" || arg1 == "--psx-render") {
    if (argc < 3) {
      std::printf("error: %s needs a .psf/.minipsf file [out.wav] [seconds] [rateHz]\n", arg1.c_str());
      return 2;
    }
    auto chain = loadChain(fs::path(argv[2]));
    if (!chain.ok()) {
      std::printf("error: chain: %s\n", akseq::base::codeName(chain.error.code));
      return 1;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      std::printf("error: flatten: %s\n", program.error.detail.c_str());
      return 1;
    }
    const bool sony = akseq::codec::psx::looksLikeSonySeqImage(program.value.image,
                                                               program.value.loadVma);
    const bool sntp = !sony && akseq::codec::psx::looksLikeSntpImage(program.value.image,
                                                                     program.value.loadVma);
    if (!sony && !sntp) {
      std::printf("error: this is neither a Sony SEQ+VAB image nor a TOSE SNTp image (a .psf whose "
                  "_lib did not resolve is refused)\n");
      return 1;
    }
    akseq::codec::psx::PsxImportOptions psxOptions;
    auto imported = sony ? akseq::codec::psx::importSonySeq(program.value.image,
                                                            program.value.loadVma, psxOptions)
                         : akseq::codec::psx::importSntp(program.value.image,
                                                         program.value.loadVma, psxOptions);
    if (!imported.ok()) {
      std::printf("error: PSX import: %s: %s\n", akseq::base::codeName(imported.error.code),
                  imported.error.detail.c_str());
      return 1;
    }
    const akseq::codec::psx::PsxImport& song = imported.value;
    std::printf("family     : %s\n", song.family.c_str());
    std::printf("game       : %s\n", song.game.c_str());
    std::printf("sequence   : %zu model tracks, %zu notes, %.2f s at the file's tempo\n",
                song.sequence.tracks.size(), song.sequence.noteCount, song.stats.sequenceSeconds);
    std::printf("census     : %d source events, %d notes, %d programs, %d samples, %d sample bytes\n",
                song.stats.sourceEvents, song.stats.notes, song.stats.programs, song.stats.samples,
                song.stats.sampleBytes);
    std::printf("tracks     : %d source, %d kept, %d merged into %d, %d dropped\n",
                song.stats.sourceTracks, song.stats.keptTracks, song.stats.mergedTracks,
                song.stats.mergedLanes, song.stats.droppedTracks);
    std::printf("bank       : spuDest 0x%X, %zu sample bytes, %zu articulations%s\n",
                song.bank.spuDest, song.bank.samples.size(), song.bank.articulations.size(),
                song.bank.empty() ? " (EMPTY - would not play)" : "");
    std::printf("reverb     : AKAO reverb template %u (%s)\n",
                static_cast<unsigned>(song.sequence.reverbType),
                akseq::codec::psx::psxReverbTypeName(song.sequence.reverbType));
    for (const auto& line : song.stats.diagnostics) std::printf("  %s\n", line.c_str());
    if (arg1 == "--psx-import") return song.sequence.tracks.empty() ? 1 : 0;
#ifndef AKSEQ_NO_CHIP
    if (song.sequence.tracks.empty() || song.bank.empty()) {
      std::printf("error: nothing to render (no tracks or empty bank)\n");
      return 1;
    }
    const fs::path outPath = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::atof(argv[4]) : 45.0;
    const unsigned rate = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 44100u;
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    std::vector<std::int16_t> stereo(frames * 2, 0);
    {
      akseq::play::PlayerOptions options;
      options.sampleRate = rate;
      options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      options.playbackSeconds = seconds;
      options.loop = false;
      akseq::play::Player player(song.sequence, options);
      constexpr std::size_t kChunk = 512;
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t n = std::min(kChunk, frames - done);
        player.render(stereo.data() + done * 2, n);
        done += n;
      }
    }
    std::int32_t peak = 0;
    double sum = 0.0;
    for (auto sample : stereo) {
      peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
      sum += static_cast<double>(sample) * static_cast<double>(sample);
    }
    const double rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
    std::printf("render     : %.2f s at %u Hz, peak %d, RMS %.1f\n", seconds, rate, peak, rms);
    if (!outPath.empty()) {
      if (!akseq::play::writeWav(outPath.string(), stereo, rate)) {
        std::printf("error: cannot write %s\n", outPath.string().c_str());
        return 1;
      }
      std::printf("wrote      : %s\n", outPath.string().c_str());
    }
    return rms > 1.0 ? 0 : 1;
#else
    std::printf("error: this build has no chip layer, so --psx-render cannot run\n");
    return 1;
#endif
  }
  // THE SQUARE SMD/WDS INPUT DRIVER (Xenogears; the engine VGMTrans calls "FFT", 2026-10-21). The
  // format reference is docs/118-smd-wds-fft-engine.md. `--xg-import` is the headless half of the app's
  // open path; `--xg-render` plays the converted model through the song's own WDS bank, so "does it make
  // sound" is checkable without a GUI. Detection is structural (an `smds` bank + a validated `wds ` bank).
  if (arg1 == "--xg-import" || arg1 == "--xg-render" || arg1 == "--xg-tracks") {
    if (argc < 3) {
      std::printf("error: %s needs a .psf/.minipsf file [out.wav] [seconds] [rateHz]\n", arg1.c_str());
      return 2;
    }
    auto chain = loadChain(fs::path(argv[2]));
    if (!chain.ok()) {
      std::printf("error: chain: %s\n", akseq::base::codeName(chain.error.code));
      return 1;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      std::printf("error: flatten: %s\n", program.error.detail.c_str());
      return 1;
    }
    if (!akseq::codec::smd::looksLikeXgImage(program.value.image, program.value.loadVma)) {
      std::printf("error: this is not a Xenogears SMD/WDS image (no valid `smds` + `wds ` bank pair)\n");
      return 1;
    }
    akseq::codec::smd::XgImportOptions xgOptions;
    auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma, xgOptions);
    if (!imported.ok()) {
      std::printf("error: XG import: %s: %s\n", akseq::base::codeName(imported.error.code),
                  imported.error.detail.c_str());
      return 1;
    }
    const akseq::codec::smd::XgImport& song = imported.value;
    std::printf("family     : %s\n", song.family.c_str());
    std::printf("game       : %s\n", song.game.c_str());
    std::printf("title      : %s\n",
                akseq::codec::smd::xgInternalTitle(program.value.image, program.value.loadVma).c_str());
    std::printf("sequence   : %zu model tracks, %zu notes, %.2f s at the source's tempo map\n",
                song.sequence.tracks.size(), song.sequence.noteCount, song.stats.sequenceSeconds);
    std::printf("census     : %d source tracks, %d source events, %d notes, %d rests, %d ties\n",
                song.stats.sourceTracks, song.stats.sourceEvents, song.stats.notes, song.stats.rests,
                song.stats.ties);
    std::printf("effects    : vol %d / slide %d, pan %d / slide %d, adsr %d, reverb %d, slur %d, "
                "pitch slide %d, bend %d, vibrato %d, tremolo %d, pan LFO %d, percussion %d\n",
                song.stats.volumeEvents, song.stats.volumeSlides, song.stats.panEvents,
                song.stats.panSlides, song.stats.adsrEvents, song.stats.reverbEvents,
                song.stats.slurEvents, song.stats.pitchSlides, song.stats.pitchBends,
                song.stats.vibratoCommands, song.stats.tremoloCommands, song.stats.panLfoCommands,
                song.stats.percussionNotes);
    std::printf("programs   : %d articulations, %d samples, %d sample bytes, %d baked A1, %d bank selections\n",
                song.stats.programs, song.stats.samples, song.stats.sampleBytes,
                song.stats.programSwitches, song.stats.bankSwitches);
    std::printf("bank       : %zu sample bytes, %zu articulations%s\n", song.bank.samples.size(),
                song.bank.articulations.size(),
                song.bank.articulations.empty() ? " (EMPTY - would not play)" : "");
    std::printf("loops      : %d infinite loop pair(s), %d unrolled repeats\n", song.stats.loops,
                song.stats.unrolledRepeats);
    std::printf("dropped    : %d event(s), %d unknown command(s)\n", song.stats.droppedEvents,
                song.stats.unknownCommands);
    for (const auto& line : song.stats.diagnostics) std::printf("  %s\n", line.c_str());
    if (arg1 == "--xg-import" || arg1 == "--xg-tracks") {
      for (std::size_t ti = 0; ti < song.sequence.tracks.size(); ++ti) {
        const auto& track = song.sequence.tracks[ti];
        std::size_t notes = 0;
        for (const auto& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Note) ++notes;
        }
        std::printf("track %2zu : %4zu events, %4zu notes, end %6d, loops %s\n", ti,
                    track.events.size(), notes, track.endTick, track.loops ? "yes" : "no");
      }
      return song.sequence.tracks.empty() ? 1 : 0;
    }
#ifndef AKSEQ_NO_CHIP
    if (song.sequence.tracks.empty() || song.bank.articulations.empty()) {
      std::printf("error: nothing to render (no tracks or empty bank)\n");
      return 1;
    }
    const fs::path outPath = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::atof(argv[4]) : 45.0;
    const unsigned rate = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 44100u;
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    std::vector<std::int16_t> stereo(frames * 2, 0);
    {
      akseq::play::PlayerOptions options;
      options.sampleRate = rate;
      options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      options.pitchRange = akseq::play::PitchRange::WrapPsx;
      options.playbackSeconds = seconds;
      options.loop = false;
      akseq::play::Player player(song.sequence, options);
      constexpr std::size_t kChunk = 512;
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t n = std::min(kChunk, frames - done);
        player.render(stereo.data() + done * 2, n);
        done += n;
      }
    }
    std::int32_t peak = 0;
    double sum = 0.0;
    for (auto sample : stereo) {
      peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
      sum += static_cast<double>(sample) * static_cast<double>(sample);
    }
    const double rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
    std::printf("render     : %.2f s at %u Hz, peak %d, RMS %.1f\n", seconds, rate, peak, rms);
    if (!outPath.empty()) {
      if (!akseq::play::writeWav(outPath.string(), stereo, rate)) {
        std::printf("error: cannot write %s\n", outPath.string().c_str());
        return 1;
      }
      std::printf("wrote      : %s\n", outPath.string().c_str());
    }
    return rms > 1.0 ? 0 : 1;
#else
    std::printf("error: this build has no chip layer, so --xg-render cannot run\n");
    return 1;
#endif
  }
  // NINTENDO 64 / AUDIOSEQ (Music Macro Language), 2026-11-08, docs/165-170. `--n64-tracks` is the N1
  // headless seam: decode one MML sequence blob (a `.m64` from SM64, a `.aseq` from Zelda64) with the
  // neutral walker and print the census the format docs pin. The blob length is the file length (the
  // format has no length field); the ABI is explicit or defaults to the SM64 row. Exit 0 when the stream
  // decodes (even with counted unknowns, which are printed), 1 on a named decode refusal, 2 on usage/IO.
  if (arg1 == "--n64-tracks") {
    using akseq::codec::n64::MmlAbiId;
    using akseq::codec::n64::MmlDecodeOptions;
    using akseq::codec::n64::MmlDecodeStats;
    if (argc < 3) {
      std::printf("error: --n64-tracks needs a sequence file [sm64|oot|mm]\n");
      return 2;
    }
    std::vector<std::uint8_t> bytes;
    if (!readAll(fs::path(argv[2]), bytes)) {
      std::printf("error: cannot read %s\n", argv[2]);
      return 2;
    }
    MmlAbiId abi = MmlAbiId::Sm64;
    if (argc > 3) {
      const std::string abiName = argv[3];
      if (abiName == "sm64") {
        abi = MmlAbiId::Sm64;
      } else if (abiName == "oot") {
        abi = MmlAbiId::Oot;
      } else if (abiName == "mm") {
        abi = MmlAbiId::Mm;
      } else {
        std::printf("error: unknown ABI '%s' (use sm64, oot or mm)\n", abiName.c_str());
        return 2;
      }
    }
    MmlDecodeOptions options;
    options.length = static_cast<std::uint32_t>(bytes.size());
    MmlDecodeStats stats;
    const auto decoded = akseq::codec::n64::decodeMmlSequence(bytes, abi, options, &stats);
    const akseq::codec::n64::MmlAbi* abiRow = akseq::codec::n64::mmlAbi(abi);
    std::printf("abi        : %s\n", abiRow != nullptr ? abiRow->name.data() : "unknown");
    if (!decoded.ok()) {
      std::printf("error: N64 MML decode: %s: %s (offset %llu)\n",
                  akseq::base::codeName(decoded.error.code), decoded.error.detail.c_str(),
                  static_cast<unsigned long long>(decoded.error.offset));
      return 1;
    }
    const auto& song = decoded.value;
    std::size_t channels = 0;
    std::size_t layers = 0;
    std::size_t loopLayers = 0;
    for (const auto& channel : song.channels) {
      if (!channel.present) continue;
      ++channels;
      for (const auto& layer : channel.layers) {
        ++layers;
        if (layer.unrollPasses > 0) ++loopLayers;
      }
    }
    std::printf("sequence   : %zu byte(s), %zu channel(s), %zu layer(s), %zu looped, end tick %d\n",
                bytes.size(), channels, layers, loopLayers, song.endTick);
    std::printf("census     : %d command(s), %d note(s), %d tempo point(s), %d call expansion(s), "
                "%d loop pass(es), %d jump(s)\n",
                stats.commands, stats.notes, static_cast<int>(song.tempo.size()), stats.callExpansions,
                stats.loopPasses, stats.jumpsFollowed);
    std::printf("totality   : unknown commands %d, truncated reads %d, depth refusals %d\n",
                stats.unknownCommands, stats.truncatedReads, stats.depthRefusals);
    for (const auto& tempo : song.tempo) {
      std::printf("tempo      : tick %6d -> %d BPM\n", tempo.tick, tempo.bpm);
    }
    for (std::size_t ci = 0; ci < song.channels.size(); ++ci) {
      const auto& channel = song.channels[ci];
      if (!channel.present) continue;
      std::printf("channel %2zu : program %d, soundfont %d, priority %d, end %d\n", ci, channel.program,
                  channel.soundfont, channel.priority, channel.endTick);
      for (const auto& layer : channel.layers) {
        std::size_t notes = 0;
        for (const auto& command : layer.commands) {
          if (command.key >= 0) ++notes;
        }
        std::printf("  layer %d : %4zu command(s), %4zu note(s), end %6d%s\n", layer.index,
                    layer.commands.size(), notes, layer.endTick, layer.truncated ? ", TRUNCATED" : "");
      }
    }
    for (const auto& line : song.diagnostics) std::printf("  %s\n", line.c_str());
    return channels == 0 ? 1 : 0;
  }
  // NINTENDO 64 / AUDIOSEQ (Music Macro Language), 2026-11-08, docs/165-170, docs/168 N4b. `--n64-import`
  // is the headless PRODUCT route for the N64 family: build the set image from an extracted directory
  // (docs/167 §167.8.3), accept an already-built set image, or recognise a raw ROM container; then run the
  // full decoder + bank + model import and print the same census shape as the other `--*-import` routes.
  // `--n64-tracks` above remains the single-blob decode seam (unchanged).
  //
  // Exit codes (tool-wide convention): 0 successful import, 1 named refusal (bad set, import refusal, a
  // recognised raw ROM whose audio locator is not wired yet), 2 usage/IO error, 3 path absent.
  if (arg1 == "--n64-import" || arg1 == "--n64-render" || arg1 == "--n64-sfx" ||
      arg1 == "--n64-notes") {
    using akseq::codec::n64::MmlAbiId;
    using akseq::codec::n64::N64BlobKind;
    using akseq::codec::n64::N64ImportOptions;
    using akseq::codec::n64::N64RomOrder;
    using akseq::codec::n64::N64SetImage;
    if (argc < 3) {
      std::printf("error: %s needs an extracted set directory, an N64 set image or an N64 ROM "
                  "[sequenceIndex]\n", arg1.c_str());
      return 2;
    }
    const fs::path path = fs::path(argv[2]);
    std::error_code pathEc;
    if (!fs::exists(path, pathEc)) {
      std::printf("error: %s does not exist\n", path.string().c_str());
      return 3;
    }
    int sequenceIndex = 0;
    const bool sfxRoute = arg1 == "--n64-sfx";      // argv[3] is a row selector there, not a sequence index
    const bool notesRoute [[maybe_unused]] = arg1 == "--n64-notes";  // argv[3] = seq, argv[4] = track
    if (!sfxRoute && argc > 3) {
      sequenceIndex = std::atoi(argv[3]);
      if (sequenceIndex < 0) {
        std::printf("error: sequenceIndex must be >= 0 (got %s)\n", argv[3]);
        return 2;
      }
    }
    const auto abiName = [](MmlAbiId abi) -> const char* {
      const akseq::codec::n64::MmlAbi* row = akseq::codec::n64::mmlAbi(abi);
      return row != nullptr ? row->name.data() : "unknown";
    };
    std::string loaderDetail;
    N64SetImage set;
    if (fs::is_directory(path, pathEc)) {
      auto built = akseq::codec::n64::buildSetFromExtractedFiles(path, MmlAbiId::Unknown, &loaderDetail);
      if (!built.ok()) {
        std::printf("error: N64 set: %s: %s\n", akseq::base::codeName(built.error.code),
                    built.error.detail.c_str());
        return built.error.code == akseq::base::Code::Io ? 2 : 1;
      }
      set = std::move(built.value);
      std::printf("file       : %s (extracted set directory)\n", path.string().c_str());
      std::size_t lineStart = 0;
      while (lineStart <= loaderDetail.size()) {
        const std::size_t lineEnd = loaderDetail.find('\n', lineStart);
        const std::size_t stop = lineEnd == std::string::npos ? loaderDetail.size() : lineEnd;
        const std::string line = loaderDetail.substr(lineStart, stop - lineStart);
        if (!line.empty()) std::printf("loader     : %s\n", line.c_str());
        if (lineEnd == std::string::npos) break;
        lineStart = lineEnd + 1;
      }
    } else if (fs::is_regular_file(path, pathEc)) {
      std::vector<std::uint8_t> bytes;
      if (!readAll(path, bytes)) {
        std::printf("error: cannot read %s\n", path.string().c_str());
        return 2;
      }
      const akseq::codec::n64::N64RomProbe probe = akseq::codec::n64::probeN64Rom(bytes);
      if (probe.order != N64RomOrder::Unknown) {
        const char* order = probe.order == N64RomOrder::Z64   ? "z64"
                            : probe.order == N64RomOrder::V64 ? "v64"
                                                              : "n64";
        std::printf("file       : %s (raw N64 ROM)\n", path.string().c_str());
        std::printf("rom        : order %s, game code '%s', version %d, title \"%s\"\n", order,
                    probe.gameCode.c_str(), static_cast<int>(probe.version), probe.title.c_str());
        // THE STRUCTURAL LOCATORS (docs/167 §167.8.2, docs/168 N5): a locator reads a NORMALISED new buffer;
        // the user's bytes stay the native anchor. Two routes: SM64's three-ALSeqFile chain, and the Zelda64
        // dmadata -> Yaz0 -> segment tiling -> AudioTable walk. A title neither route claims is named below.
        const std::vector<std::uint8_t> normalised =
            akseq::codec::n64::normaliseN64Rom(bytes, probe.order);
        std::string locatorDetail;
        N64SetImage locatedSet;
        bool haveLocatedSet = false;
        if (probe.gameCode == "NSME" || probe.gameCode == "NSMP" || probe.gameCode == "NSMJ" ||
            probe.title.find("SUPER MARIO 64") != std::string::npos) {
          auto located = akseq::codec::n64::locateSm64Set(normalised, {}, &locatorDetail);
          if (!located.ok()) {
            std::printf("error: N64 import: %s: %s\n", akseq::base::codeName(located.error.code),
                        located.error.detail.c_str());
            return 1;
          }
          locatedSet = std::move(located.value);
          haveLocatedSet = true;
        } else if (probe.gameCode == "CZLE" || probe.gameCode == "NZLE" || probe.gameCode == "CZME" ||
                   probe.gameCode == "NZME" || probe.title.find("ZELDA") != std::string::npos) {
          auto located = akseq::codec::n64::locateOotSet(normalised, {}, &locatorDetail);
          if (!located.ok()) {
            std::printf("error: N64 import: %s: %s\n", akseq::base::codeName(located.error.code),
                        located.error.detail.c_str());
            return 1;
          }
          locatedSet = std::move(located.value);
          haveLocatedSet = true;
        }
        if (!haveLocatedSet) {
          // Lead decision (2026-11-08): "container recognised, no audio locator for this title yet" is
          // NoSequence ("no sequence could be produced"), never UnsupportedVersion; the detail names the
          // increment. Usage/IO stays 2, absent path 3.
          std::printf("error: N64 import: %s: raw ROM container recognised (order %s, game code '%s'), but "
                      "no N64 audio locator claims this title (docs/168 N5 wires SM64 and the Zelda64 "
                      "dmadata route; other titles need their own locator); no sequence could be produced - "
                      "pass an extracted set directory instead\n",
                      akseq::base::codeName(akseq::base::Code::NoSequence), order,
                      probe.gameCode.c_str());
          return 1;
        }
        set = std::move(locatedSet);
        if (!locatorDetail.empty()) {
          std::size_t lineStart = 0;
          while (lineStart <= locatorDetail.size()) {
            const std::size_t lineEnd = locatorDetail.find('\n', lineStart);
            const std::size_t stop = lineEnd == std::string::npos ? locatorDetail.size() : lineEnd;
            const std::string line = locatorDetail.substr(lineStart, stop - lineStart);
            if (!line.empty()) std::printf("locator    : %s\n", line.c_str());
            if (lineEnd == std::string::npos) break;
            lineStart = lineEnd + 1;
          }
        }
      } else if (bytes.size() >= 4 && bytes[0] == 'N' && bytes[1] == '6' && bytes[2] == '4' && bytes[3] == 'S') {
        auto parsedSet = akseq::codec::n64::parseSetImage(bytes);
        if (!parsedSet.ok()) {
          std::printf("error: N64 set: %s: %s\n", akseq::base::codeName(parsedSet.error.code),
                      parsedSet.error.detail.c_str());
          return 1;
        }
        set = std::move(parsedSet.value);
        std::printf("file       : %s (N64 set image, %zu bytes)\n", path.string().c_str(), bytes.size());
      } else {
        std::printf("error: N64 import: %s: %s is neither an extracted N64 set directory, an N64 set "
                    "image, nor an N64 ROM (container probe: Unknown)\n",
                    akseq::base::codeName(akseq::base::Code::BadSignature), path.string().c_str());
        return 1;
      }
    } else {
      std::printf("error: %s is not a file or a directory\n", path.string().c_str());
      return 2;
    }
    std::printf("set        : %zu blob(s), %zu byte(s); AudioTables %zu, Sequence %zu, Soundfont %zu, "
                "SampleBank %zu, SfxTable %zu, EngineTable %zu; abi %s\n",
                set.blobs.size(), set.bytes.size(), set.blobCount(N64BlobKind::AudioTables),
                set.blobCount(N64BlobKind::Sequence), set.blobCount(N64BlobKind::Soundfont),
                set.blobCount(N64BlobKind::SampleBank), set.blobCount(N64BlobKind::SfxTable),
                set.blobCount(N64BlobKind::EngineTable), abiName(set.abiHint));
    if (!set.sourceName.empty()) std::printf("source     : %s\n", set.sourceName.c_str());
    std::string selectedName;
    {
      int seen = 0;
      for (const auto& blob : set.blobs) {
        if (blob.kind != N64BlobKind::Sequence) continue;
        if (seen == sequenceIndex) {
          selectedName = blob.name;
          break;
        }
        ++seen;
      }
    }
    // ---- --n64-sfx: ONE catalogue row through the ordinary importer (the 2026-11-10 audit's seam) -----
    // `argv[3]` is a row id, a display name or a catalogue index. The row's pitch facts print here - the
    // carried bend events and every bank row's stored rate / unity key - and the row then falls into the
    // SAME render route as --n64-render below (`[out.wav] [seconds]`), so a row can be heard, not inferred.
    std::optional<akseq::codec::n64::N64Import> importedSong;
    if (sfxRoute) {
      if (argc < 4) {
        std::printf("error: --n64-sfx needs a row id, display name or catalogue index\n");
        return 2;
      }
      akseq::codec::n64::N64SfxOptions listOptions;
      const std::vector<akseq::codec::n64::N64SfxRow> rows =
          akseq::codec::n64::listN64SoundEffects(set, listOptions);
      if (rows.empty()) {
        std::printf("error: the set enumerates no sound-effect rows\n");
        return 1;
      }
      const std::string selector = argv[3];
      const akseq::codec::n64::N64SfxRow* chosen = nullptr;
      int chosenIndex = -1;
      for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].id == selector || (!rows[i].displayName.empty() && rows[i].displayName == selector)) {
          chosen = &rows[i];
          chosenIndex = static_cast<int>(i);
          break;
        }
      }
      if (chosen == nullptr) {
        const long numeric = std::atol(selector.c_str());
        if (numeric >= 0 && numeric < static_cast<long>(rows.size())) {
          chosen = &rows[static_cast<std::size_t>(numeric)];
          chosenIndex = static_cast<int>(numeric);
        }
      }
      if (chosen == nullptr) {
        std::printf("error: no sound-effect row matches '%s' (the catalogue has %zu row(s))\n",
                    selector.c_str(), rows.size());
        return 1;
      }
      std::printf("sfx        : index %d of %zu, id %s, display \"%s\"\n", chosenIndex, rows.size(),
                  chosen->id.c_str(), chosen->displayName.c_str());
      akseq::codec::n64::N64SfxDecodeOptions sfxOptions;
      auto decoded = akseq::codec::n64::decodeN64SoundEffect(set, *chosen, sfxOptions);
      if (!decoded.ok()) {
        std::printf("error: sfx decode: %s: %s\n", akseq::base::codeName(decoded.error.code),
                    decoded.error.detail.c_str());
        return 1;
      }
      importedSong = std::move(decoded.value);
      const akseq::codec::n64::N64Import& row = importedSong.value();
      std::size_t c0Events = 0;
      std::size_t d8Events = 0;
      for (const auto& track : row.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category != akseq::codec::akao::Category::Control) continue;
          if (event.opcode == 0xC0) ++c0Events;
          if (event.opcode == 0xD8) ++d8Events;
        }
      }
      std::printf("sfxdecode  : notes %d, ties %d, events %d, tracks %zu, hasBank %s\n", row.stats.notes,
                  row.stats.ties, row.stats.emittedEvents, row.sequence.tracks.size(),
                  row.hasBank ? "yes" : "no");
      std::printf("sfxpitch   : %d bend site(s) carried as %d model event(s), %d clamped; model holds "
                  "%zu 0xC0 + %zu 0xD8\n",
                  row.stats.pitchBendEvents, row.stats.bendCarryEvents, row.stats.bendClampEvents,
                  c0Events, d8Events);
      for (std::size_t i = 0; i < row.bank.articulations.size() && i < 8; ++i) {
        const auto& art = row.bank.articulations[i];
        std::printf("bankrow    : art %zu stored %u Hz, unity key %d (%+d cents)\n", i, art.storedRateHz,
                    art.unityKey, art.fineTuneCents);
      }
      for (std::size_t i = 0; i < row.samples.size() && i < 8; ++i) {
        const auto& sampleRow = row.samples[i];
        std::printf("samplerow  : source %.1f Hz, %lld PCM frame(s), looped %s\n", sampleRow.sourceRateHz,
                    static_cast<long long>(sampleRow.pcmSamples), sampleRow.looped ? "yes" : "no");
      }
      for (const auto& line : row.stats.diagnostics) std::printf("  %s\n", line.c_str());
    } else {
      N64ImportOptions options;
      options.mergeEmptyTracks = true;
      options.bakeVelocity = true;
      // The landed task-17 option: `sequenceIndex` selects the set's Sequence blob in table order.
      // `options.sequenceIndex`; set the same index here). Do NOT guess a different route.
      options.sequenceIndex = sequenceIndex;
      auto imported = akseq::codec::n64::importN64Set(set, options);
      if (!imported.ok()) {
        std::printf("error: N64 import: %s: %s\n", akseq::base::codeName(imported.error.code),
                    imported.error.detail.c_str());
        return 1;
      }
      importedSong = std::move(imported.value);
    }
    const akseq::codec::n64::N64Import& song = importedSong.value();
    std::printf("game       : %s\n", song.gameName.empty() ? "unidentified" : song.gameName.c_str());
    std::printf("abi        : %s (%s)\n", abiName(song.abi),
                song.versionText.empty() ? "N64 MML" : song.versionText.c_str());
    // The decoded (neutral) census, exactly the quantities --n64-tracks reports for one blob.
    std::size_t channels = 0;
    std::size_t layers = 0;
    std::size_t loopedLayers = 0;
    for (const auto& channel : song.mml.channels) {
      if (!channel.present) continue;
      ++channels;
      for (const auto& layer : channel.layers) {
        ++layers;
        if (layer.unrollPasses > 0) ++loopedLayers;
      }
    }
    std::printf("sequence   : index %d '%s' -> %zu model track(s), %zu note(s), %.2f s\n", sequenceIndex,
                selectedName.c_str(), song.sequence.tracks.size(), song.sequence.noteCount,
                song.stats.sequenceSeconds);
    std::printf("census     : %zu channel(s), %zu layer(s), %d command(s), %d note(s), %zu tempo point(s), "
                "end tick %d, %zu looped layer(s)\n",
                channels, layers, song.stats.decode.commands, song.stats.decode.notes,
                song.mml.tempo.size(), song.mml.endTick, loopedLayers);
    std::printf("totality   : unknown commands %d, truncated reads %d, depth refusals %d, "
                "self-modifying %d, suppressed notes %d\n",
                song.stats.decode.unknownCommands, song.stats.decode.truncatedReads,
                song.stats.decode.depthRefusals, song.stats.decode.selfModifyingWrites,
                song.stats.decode.suppressedNotes);
    std::printf("bank       : %s (%s)\n", song.bankLabel.empty() ? "no label" : song.bankLabel.c_str(),
                song.hasBank ? "built" : "EMPTY - would not play");
    // The merged bank-side census uses the LANDED N1c fields (task-17 header); docs/167
    // §167.2.7's names are the design draft, these are the contract.
    // (docs/167 §167.2.7: programs/samples/sampleBytes/encodedSampleBytes/drumHits/keySplitRegions/
    // sfxInstruments/programSwitches). If a name differs in the landed header, use the landed name.
    // The bank census uses the LANDED N1c fields (task-17 header, verified 2026-11-08 22:39; docs/167
    // §167.2.7's names are the design draft, the landed stats are the contract).
    std::printf("bankcensus : %d bank record(s), %d program use(s) (%d resolved, %d unresolved), %d "
                "articulation(s), %d sample(s), %d source byte(s) -> %d PSX byte(s), %d looped, %d "
                "envelope-saturated, fits ARAM %s, worst SNR %.1f dB, worst loop %.1f cents\n",
                song.stats.bankRecords, song.stats.bankUses, song.stats.bankUsesResolved,
                song.stats.bankUsesUnresolved, song.stats.bankArticulations, song.stats.bankSamples,
                song.stats.bankSourceSampleBytes, song.stats.bankEncodedSampleBytes,
                song.stats.bankLoopedSamples, song.stats.bankEnvelopeSaturated,
                song.stats.bankFitsAram ? "yes" : "no", song.stats.bankWorstSnrDb,
                static_cast<double>(song.stats.bankWorstLoopCents));
    if (song.stats.zeldaFonts != 0 || song.stats.zeldaSamplesResolved != 0 ||
        song.stats.zeldaSamplesRefused != 0) {
      std::printf("bankzelda  : %d soundfont(s), %d sample span(s) resolved, %d refused\n",
                  song.stats.zeldaFonts, song.stats.zeldaSamplesResolved,
                  song.stats.zeldaSamplesRefused);
    }
    std::printf("stats      : tracks %d kept, %d dropped (%d note(s)), notes %d, ties %d, velocity-baked "
                "%d, events %d\n",
                song.stats.keptTracks, song.stats.droppedTracks, song.stats.droppedLayerNotes,
                song.stats.notes, song.stats.ties, song.stats.velocityBakedNotes,
                song.stats.emittedEvents);
    std::printf("loops      : %d loop pair(s), %d call expansion(s), %d jump(s) inlined, %d loop pass(es)\n",
                song.stats.loops, song.stats.callExpansions, song.stats.jumpsFollowed,
                song.stats.loopPasses);
    std::printf("dropped    : %d event(s), %d unknown command(s), %d approximation(s)\n",
                song.stats.droppedEvents, song.stats.unknownCommands, song.stats.volumeApproximations);
    // The model summary: track/note totals, the transcode row counts, and the 0xA1 program map.
    std::set<int> programOperands;
    std::size_t modelEvents = 0;
    int endTick = 0;
    for (const auto& track : song.sequence.tracks) {
      modelEvents += track.events.size();
      endTick = std::max(endTick, track.endTick);
      for (const auto& event : track.events) {
        if (event.opcode == 0xA1) {  // AKAO ProgramChange (the imported bank's baked program selection)
          programOperands.insert(event.operand);
        }
      }
    }
    std::printf("model      : %zu track(s), %zu note(s), %zu event(s), end tick %d, %zu sample row(s), "
                "%zu instrument row(s), program map %zu ->",
                song.sequence.tracks.size(), song.sequence.noteCount, modelEvents, endTick,
                song.samples.size(), song.instrumentRows.size(), song.programArtIds.size());
    std::size_t printed = 0;
    for (const int operand : programOperands) {
      std::printf("%s %d", printed == 0 ? " [" : ",", operand);
      if (++printed == 16) break;
    }
    std::printf("%s\n", printed == 0 ? " []" : "]");
    for (const auto& line : song.stats.diagnostics) std::printf("  %s\n", line.c_str());
    if (arg1 == "--n64-notes") {
      // THE AUDIT'S PER-NOTE DUMP (docs/174): every note the model carries, with the volume and
      // expression in force at its tick, plus a sounding-concurrency histogram. This is what "note
      // lengths are too short" and "volumes too sensitive" are measured against - the oracle's per-voice
      // windows are the ground truth (docs/173's method), and this dump is our side of that A/B.
      const int trackFilter = argc > 4 ? std::atoi(argv[4]) : -1;
      int maxEndTick = 0;
      for (const auto& track : song.sequence.tracks) maxEndTick = std::max(maxEndTick, track.endTick);
      std::vector<int> concurrency(static_cast<std::size_t>(maxEndTick) + 2, 0);
      double secondsPerTick = 0.0;
      if (!song.mml.tempo.empty()) {
        secondsPerTick = 60.0 / (static_cast<double>(song.mml.tempo.front().bpm) * 48.0);
      } else {
        secondsPerTick = 60.0 / (120.0 * 48.0);
      }
      int trackIndex = -1;
      for (const auto& track : song.sequence.tracks) {
        ++trackIndex;
        if (trackFilter >= 0 && trackIndex != trackFilter) continue;
        int volume = 127;
        int expression = 127;
        int notes = 0;
        std::printf("track %d:%zu event(s)\n", trackIndex, track.events.size());
        for (const auto& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Control) {
            if (event.opcode == 0xA3) volume = event.operand & 0xFF;
            if (event.opcode == 0xA8) expression = event.operand & 0xFF;
            continue;
          }
          if (event.category != akseq::codec::akao::Category::Note) continue;
          const int tick = static_cast<int>(event.tick);
          const int end = tick + static_cast<int>(event.duration);
          const int level = volume * expression;  // out of 127*127; the Player's per-note amplitude law
          for (int t = tick; t <= end && t < static_cast<int>(concurrency.size()); ++t) {
            ++concurrency[static_cast<std::size_t>(t)];
          }
          ++notes;
          if (notes <= 12 || notes % 64 == 0) {
            std::printf("  note %5d: tick %6d key %3d dur %5d (ends %6d) vel*xvol %5d/%d\n", notes, tick,
                        static_cast<int>(event.key), static_cast<int>(event.duration), end, level,
                        127 * 127);
          }
        }
        if (notes == 0) std::printf("  (no notes)\n");
      }
      if (trackFilter < 0 && !concurrency.empty()) {
        // Per-second max of sounding notes; this is the polyphony our Player must carry, against the
        // engine's note pool (the oracle's concurrency is measured per voice block in docs/174).
        const int ticksPerSecond = std::max(1, static_cast<int>(std::lround(1.0 / secondsPerTick)));
        int peak = 0;
        long long sum = 0;
        int buckets = 0;
        std::printf("concurrency per second (max sounding notes):\n");
        for (int tick = 0; tick < static_cast<int>(concurrency.size()); tick += ticksPerSecond) {
          int local = 0;
          for (int t = tick; t < tick + ticksPerSecond && t < static_cast<int>(concurrency.size()); ++t) {
            local = std::max(local, concurrency[static_cast<std::size_t>(t)]);
          }
          peak = std::max(peak, local);
          sum += local;
          ++buckets;
          if (buckets <= 24 || buckets % 10 == 0) std::printf("  %3ds: %d\n", buckets - 1, local);
        }
        std::printf("  peak %d, mean %.1f over %d s\n", peak,
                    buckets > 0 ? static_cast<double>(sum) / buckets : 0.0, buckets);
      }
      return song.sequence.tracks.empty() ? 1 : 0;
    }

    if (arg1 == "--n64-import") return song.sequence.tracks.empty() ? 1 : 0;
#ifndef AKSEQ_NO_CHIP
    // ---- AN AUDIBLE RENDER (docs/168 §168.6 item 1, increment N3) ------------------------------------
    // The first proof that the imported model + the set's transcoded bank make SOUND through the real
    // Player. Peak/RMS/checksum are printed and a WAV is written when a path is given, so "it decoded"
    // cannot stand in for "it plays". A song with no tracks, an EMPTY bank (a named degraded state, never
    // a silent success) or a silent render exits 1.
    if (song.sequence.tracks.empty()) {
      std::printf("error: nothing to render: the import produced no model tracks\n");
      return 1;
    }
    if (!song.hasBank || song.bank.empty()) {
      std::printf("error: nothing to render: the set's bank is EMPTY (%s)\n",
                  song.bankLabel.empty() ? "no label" : song.bankLabel.c_str());
      return 1;
    }
    const fs::path outPath = argc > 4 ? fs::path(argv[4]) : fs::path();
    const double seconds = argc > 5 ? std::atof(argv[5]) : 10.0;
    const unsigned rate = argc > 6 ? static_cast<unsigned>(std::atoi(argv[6])) : 44100u;
    if (seconds <= 0.0) {
      std::printf("error: seconds must be > 0\n");
      return 2;
    }
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
      std::uint64_t soloMask = 0;
    std::vector<std::int16_t> stereo(frames * 2, 0);
    {
      akseq::play::PlayerOptions playerOptions;
      playerOptions.sampleRate = rate;
      playerOptions.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      playerOptions.playbackSeconds = seconds;
      playerOptions.loop = false;
      // THE AUDIBLE ROUTE HEARS THE SOURCE ENGINE'S REVERB (docs/167 §167.5.9, docs/168 N3): the app
      // selects it through Playback::load's n64ReverbSystem, so the CLI must not audition a different
      // room. A set whose song carries no 0xC2 send produces no wet either way (the send bus is the
      // unit's input). The system is the ABI's: SM64's session presets vs Zelda64's sReverbSettings.
      playerOptions.useN64Reverb = true;
      playerOptions.n64ReverbSystem = std::string(abiName(song.abi)) == "sm64" ? 0 : 1;
      playerOptions.n64ReverbPreset = -1;
      // --n64-solo <track>: mute every OTHER track, so one model track's level can be measured against
      // the oracle's per-voice windows (the 2026-11-10 round-2 audit's seam).
      if (arg1 == "--n64-render" && argc > 7) {
        const int soloTrack = std::atoi(argv[7]);
        if (soloTrack >= 0) {
          std::uint64_t mask = 0;
          for (std::size_t t = 0; t < song.sequence.tracks.size(); ++t) {
            if (static_cast<int>(t) != soloTrack) mask |= std::uint64_t{1} << t;
          }
          soloMask = mask;
          std::printf("solo       : track %d of %zu\n", soloTrack, song.sequence.tracks.size());
        }
      }
      akseq::play::Player player(song.sequence, playerOptions);
      if (soloMask != 0) player.setMutedTracks(soloMask);
      constexpr std::size_t kChunk = 512;
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t n = std::min(kChunk, frames - done);
        player.render(stereo.data() + done * 2, n);
        done += n;
      }
    }
    std::int32_t peak = 0;
    double sum = 0.0;
    std::uint64_t checksum = 1469598103934665603ull;
    for (const std::int16_t sample : stereo) {
      peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
      sum += static_cast<double>(sample) * static_cast<double>(sample);
      checksum = (checksum ^ static_cast<std::uint64_t>(static_cast<std::uint16_t>(sample))) *
                 1099511628211ull;
    }
    const double rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
    const double peakDb = peak > 0 ? 20.0 * std::log10(static_cast<double>(peak) / 32768.0) : -1000.0;
    const double rmsDb = rms > 0.0 ? 20.0 * std::log10(rms / 32768.0) : -1000.0;
    std::printf(
        "render     : %.2f s at %u Hz, peak %d (%.1f dBFS), RMS %.1f (%.1f dBFS), checksum 0x%016llX\n",
        seconds, rate, peak, peakDb, rms, rmsDb, static_cast<unsigned long long>(checksum));
    if (!outPath.empty()) {
      if (!akseq::play::writeWav(outPath.string(), stereo, rate)) {
        std::printf("error: cannot write %s\n", outPath.string().c_str());
        return 1;
      }
      std::printf("wrote      : %s\n", outPath.string().c_str());
    }
    return rms > 1.0 ? 0 : 1;
#else
    std::printf("error: this build has no chip layer, so --n64-render cannot run\n");
    return 1;
#endif
  }
  // NINTENDO DS / NITRO (2SF + SDAT/SSEQ/SBNK), 2026-10-21, docs/121. `--nds-import` is the headless half
  // of the app's open path; `--nds-render` plays the converted model through the song's own transcoded
  // PlayStation bank, so "does it make sound" is checkable without a GUI. The song selection is the
  // `.mini2sf`'s own two-byte overlay (carried out of the container by `psf::flatten`); a bare `.2sflib`
  // library has no selection, and an explicit record number is accepted for corpus checks.
  if (arg1 == "--nds-import" || arg1 == "--nds-render" || arg1 == "--nds-tracks" ||
      arg1 == "--nds-instruments") {
    if (argc < 3) {
      std::printf("error: %s needs a .mini2sf/.2sf file [out.wav] [seconds] [rateHz]\n", arg1.c_str());
      return 2;
    }
    auto chain = loadChain(fs::path(argv[2]));
    if (!chain.ok()) {
      std::printf("error: chain: %s\n", akseq::base::codeName(chain.error.code));
      return 1;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      std::printf("error: flatten: %s\n", program.error.detail.c_str());
      return 1;
    }
    if (!akseq::codec::nds::looksLikeNdsImage(program.value.image)) {
      std::printf("error: this is not a Nintendo DS Nitro image (no valid SDAT archive; a .mini2sf "
                  "whose _lib did not resolve is refused)\n");
      return 1;
    }
    akseq::codec::nds::NdsSongSelection selection;
    selection.overlayVma = program.value.overlayVma;
    selection.overlay = program.value.overlay;
    // The optional record number: --nds-import <file> [record] and --nds-tracks <file> [record].
    if ((arg1 == "--nds-import" || arg1 == "--nds-tracks" || arg1 == "--nds-instruments") &&
        argc > 3) {
      const int record = std::atoi(argv[3]);
      if (record >= 0) selection.sequenceRecord = record;
    }
    akseq::codec::nds::NdsImportOptions ndsOptions;
    auto imported = akseq::codec::nds::importNds(program.value.image, program.value.loadVma, selection,
                                                 ndsOptions);
    if (!imported.ok()) {
      std::printf("error: NDS import: %s: %s\n", akseq::base::codeName(imported.error.code),
                  imported.error.detail.c_str());
      return 1;
    }
    const akseq::codec::nds::NdsImport& song = imported.value;
    std::printf("game       : %s\n", song.game.empty() ? "unidentified" : song.game.c_str());
    std::printf("sequence   : record %d '%s' -> %zu model tracks, %zu notes, %.2f s\n", song.sequenceRecord,
                song.sequenceName.c_str(), song.sequence.tracks.size(), song.sequence.noteCount,
                song.stats.sequenceSeconds);
    std::printf("census     : %d source tracks, %d source events, %d notes, %d ties\n",
                song.stats.sourceTracks, song.stats.sourceEvents, song.stats.notes, song.stats.ties);
    std::printf("effects    : vol %d, expr %d, pan %d, transpose/bend %d, modulation %d, adsr %d, "
                "tie %d, programs %d\n",
                song.stats.volumeEvents, song.stats.expressionEvents, song.stats.panEvents,
                song.stats.pitchBendEvents, song.stats.modulationEvents, song.stats.adsrEvents,
                song.stats.tieEvents, song.stats.programSwitches);
    std::printf("bank       : %d articulation(s), %d sample(s), %d source bytes -> %d PSX bytes, "
                "%d PSG, %d drum hit(s)%s\n",
                song.stats.programs, song.stats.samples, song.stats.sampleBytes,
                song.stats.encodedSampleBytes, song.stats.psgInstruments, song.stats.drumHits,
                song.hasBank ? "" : " (EMPTY - would not play)");
    std::printf("loops      : %d loop pair(s), %d call expansion(s), %d jump(s) inlined\n", song.stats.loops,
                song.stats.callExpansions, song.stats.jumpsInlined);
    std::printf("dropped    : %d event(s), %d undefined command(s)\n", song.stats.droppedEvents,
                song.stats.undefinedCommands);
    for (const auto& line : song.stats.diagnostics) std::printf("  %s\n", line.c_str());
    if (arg1 == "--nds-import") return song.sequence.tracks.empty() ? 1 : 0;
    if (arg1 == "--nds-instruments") {
      // THE SOURCE INSTRUMENT SET the app's Instruments tab draws: one row per SBNK instrument record,
      // with its key-map regions (range -> transcode sample id) and its drum records. `sample` is the
      // synthesized bank's program the region's articulation became, i.e. the id the Samples tab lists.
      const auto& source = song.sourceInstruments;
      std::printf("instruments: %zu (%s), drum records: %zu\n", source.instruments.size(),
                  source.hasInstrumentSet ? "set present" : "EMPTY", source.drums.size());
      for (const auto& instrument : source.instruments) {
        std::printf("  row %d program %d%s label=\"%s\" regions=%zu\n", instrument.row,
                    instrument.program, instrument.drumKit ? " (drum kit)" : "", instrument.label.c_str(),
                    instrument.regions.size());
        for (const auto& region : instrument.regions) {
          const int bankProgram =
              akseq::codec::akao::sourceBankProgramForArt(song.programArtIds, region.art);
          const akseq::codec::nds::NdsTranscodedSample* sample =
              (region.art >= 0 && static_cast<std::size_t>(region.art) < song.samples.size())
                  ? &song.samples[static_cast<std::size_t>(region.art)]
                  : nullptr;
          std::printf("    keys %3d..%-3d art %d -> bank program %d", region.keyLow, region.keyHigh,
                      region.art, bankProgram);
          if (sample != nullptr) {
            std::printf("  [wave type %d, WAR record %d, wave %d, played key %d, %d Hz]", sample->sourceType,
                        sample->waveArchiveId, sample->waveIndex, sample->key, sample->sourceRateHz);
          }
          if (region.keyLow > region.keyHigh) std::printf("  (inverted: answers no key)");
          std::printf("\n");
        }
      }
      for (const auto& drum : source.drums) {
        const int bankProgram = akseq::codec::akao::sourceBankProgramForArt(song.programArtIds, drum.art);
        std::printf("  drum key %3d art %d -> bank program %d\n", drum.key, drum.art, bankProgram);
      }
      return source.instruments.empty() ? 1 : 0;
    }
    if (arg1 == "--nds-tracks") {
      for (std::size_t ti = 0; ti < song.sequence.tracks.size(); ++ti) {
        const auto& track = song.sequence.tracks[ti];
        std::size_t notes = 0;
        for (const auto& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Note) ++notes;
        }
        std::printf("track %2zu : %4zu events, %4zu notes, end %6d, loops %s\n", ti, track.events.size(),
                    notes, track.endTick, track.loops ? "yes" : "no");
      }
      return 0;
    }
#ifndef AKSEQ_NO_CHIP
    if (song.sequence.tracks.empty() || song.bank.articulations.empty()) {
      std::printf("error: nothing to render (no tracks or empty bank)\n");
      return 1;
    }
    const fs::path outPath = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::atof(argv[4]) : 45.0;
    const unsigned rate = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 44100u;
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    std::vector<std::int16_t> stereo(frames * 2, 0);
    {
      akseq::play::PlayerOptions options;
      options.sampleRate = rate;
      options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      options.playbackSeconds = seconds;
      options.loop = false;
      akseq::play::Player player(song.sequence, options);
      constexpr std::size_t kChunk = 512;
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t n = std::min(kChunk, frames - done);
        player.render(stereo.data() + done * 2, n);
        done += n;
      }
    }
    std::int32_t peak = 0;
    double sum = 0.0;
    for (auto sample : stereo) {
      peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
      sum += static_cast<double>(sample) * static_cast<double>(sample);
    }
    const double rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
    std::printf("render     : %.2f s at %u Hz, peak %d, RMS %.1f\n", seconds, rate, peak, rms);
    if (!outPath.empty()) {
      if (!akseq::play::writeWav(outPath.string(), stereo, rate)) {
        std::printf("error: cannot write %s\n", outPath.string().c_str());
        return 1;
      }
      std::printf("wrote      : %s\n", outPath.string().c_str());
    }
    return rms > 1.0 ? 0 : 1;
#else
    std::printf("error: this build has no chip layer, so --nds-render cannot run\n");
    return 1;
#endif
  }
  // FF9 (AKAO VERSION_3_2) INPUT DRIVER: the same modes, with the FF9 importer. Detection is
  // structural (docs/69 §8) - there is no string marker in an FF9 image.
  // FF9 DRIVER-BASE EXTRACTION — the user's own data stays the driver. docs/83 §6: the FF9 output
  // driver composes a self-contained image by prefixing the song's data blocks with the driver text from
  // a real FF9 document (text 0..0xF0000, docs/69 §4). This command writes that prefix; it does not ship,
  // copy or re-encode any game data by itself.
  if (arg1 == "--ff9-extract-base") {
    if (argc < 4) {
      std::printf("error: --ff9-extract-base needs <song.psf> <out.bin> [bytes, default 0xF0000]\n");
      return 2;
    }
    auto chain = loadChain(fs::path(argv[2]));
    if (!chain.ok()) {
      std::printf("error: chain: %s\n", akseq::base::codeName(chain.error.code));
      return 1;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      std::printf("error: flatten: %s\n", program.error.detail.c_str());
      return 1;
    }
    if (!akao::looksLikeFf9Image(program.value.image)) {
      std::printf("error: this is not an FF9 image; extract the base from a document whose psflib "
                  "resolved\n");
      return 1;
    }
    std::size_t bytes = 0xF0000;
    if (argc >= 5) {
      bytes = static_cast<std::size_t>(std::strtoull(argv[4], nullptr, 0));
    }
    if (bytes > program.value.image.size()) bytes = program.value.image.size();
    std::ofstream out(fs::path(argv[3]), std::ios::binary | std::ios::trunc);
    if (!out) {
      std::printf("error: cannot write %s\n", argv[3]);
      return 1;
    }
    out.write(reinterpret_cast<const char*>(program.value.image.data()),
              static_cast<std::streamsize>(bytes));
    if (!out) {
      std::printf("error: write failed for %s\n", argv[3]);
      return 1;
    }
    std::printf("ff9 base  : %s -> %s, %zu byte(s) (driver + boot patch; the exporter appends the "
                "song's own data blocks at 0xF0000/0x110000)\n",
                argv[2], argv[3], bytes);
    return 0;
  }

  if (arg1 == "--ff9-import" || arg1 == "--ff9-render" || arg1 == "--ff9-sample-map") {
    if (argc < 3) {
      std::printf("error: %s needs a .psf/.minipsf file [out.wav] [seconds] [rateHz]\n", arg1.c_str());
      return 2;
    }
    auto chain = loadChain(fs::path(argv[2]));
    if (!chain.ok()) {
      std::printf("error: chain: %s\n", akseq::base::codeName(chain.error.code));
      return 1;
    }
    auto program = flatten(chain.value);
    if (!program.ok()) {
      std::printf("error: flatten: %s\n", program.error.detail.c_str());
      return 1;
    }
    if (!akao::looksLikeFf9Image(program.value.image)) {
      std::printf("error: this is not an FF9 image (no AKAO sequence at 0x80100000 / collection at "
                  "0x80120000; a .minipsf whose psflib did not resolve is refused)\n");
      return 1;
    }
    akao::Ff9ImportOptions importOptions;
    importOptions.mergeEmptyTracks = !g_ff9NoMerge;
    // The container's own playback window (docs/76 §5): FF9 sequences repeat counted sections far past
    // the tag, so the tag is what the set intends a listener to hear and the conversion is clamped to it.
    if (auto tag = chain.value.back().tags.find("length")) {
      if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) importOptions.maxSeconds = *parsed;
    }
    auto imported = akao::importFf9(program.value.image, program.value.loadVma, importOptions);
    if (!imported.ok()) {
      std::printf("error: FF9 import: %s: %s\n", akseq::base::codeName(imported.error.code),
                  imported.error.detail.c_str());
      return 1;
    }
    const akao::Ff9Import& song = imported.value;
    std::printf("ff9        : %s\n", argv[2]);
    std::printf("sequence   : %d tracks, %zu notes, %.2f s at the file's tempo, reverb type %d\n",
                song.stats.sourceTracks, song.sequence.noteCount, song.stats.sequenceSeconds,
                song.stats.reverbType);
    std::printf("converted  : %zu tracks kept, %d dropped (%d alias), %d program(s), %d sample(s), "
                "%d sample bytes\n",
                song.sequence.tracks.size(), song.stats.droppedTracks, song.stats.droppedAliasTracks,
                song.stats.programs, song.stats.samples, song.stats.sampleBytes);
    std::printf("tracks     : %d source; %d merged into %d channels; %d empty dropped; merge %s\n",
                song.stats.sourceTracks, song.stats.mergedTracks, song.stats.mergedLanes,
                song.stats.droppedEmptyTracks, song.stats.mergeFailed ? "FAILED (dense overlap)" : "ok");
    std::printf("notes      : %d region, %d direct-art, %d drum; %d baked program changes\n",
                song.stats.melodicRegionNotes, song.stats.directArtNotes, song.stats.drumNotes,
                song.stats.programSwitches);
    std::printf("collection : %d art(s) at absolute id %d..%d; %d dropped command(s), %d conditional jump(s)\n",
                song.stats.artCount, song.stats.artStart,
                song.stats.artStart + song.stats.artCount - 1, song.stats.droppedCommandEvents,
                song.stats.conditionalJumps);
    std::printf("bank       : spuDest 0x%X, %zu sample bytes, %zu articulations%s\n",
                song.bank.spuDest, song.bank.samples.size(), song.bank.articulations.size(),
                song.bank.empty() ? " (EMPTY - would not play)" : "");
    for (const auto& line : song.stats.diagnostics) std::printf("  %s\n", line.c_str());
    for (std::size_t i = 0; i < std::min<std::size_t>(song.programArtIds.size(), 6); ++i) {
      const auto& art = song.bank.articulations[i];
      std::printf("  program %zu: art %d, spuStart 0x%X, spuLoop 0x%X, unity %d, tune %d cents\n", i,
                  song.programArtIds[i], art.spuStart, art.spuLoop, art.unityKey, art.fineTuneCents);
    }
    if (arg1 == "--ff9-sample-map") {
      // THE FF9 AUDIT'S INPUT, the `--ff8-sample-map` twin: machine-readable TSV on stdout.
      // `spuStart`/`spuLoop` are the REAL FF9 driver's SSA/LSA BYTE addresses (collection destination +
      // art offset), which is exactly what the trace's register values are in units of 8;
      // `bankStart`/`bankLoop` are where the same bytes landed in the synthesized FF7-style section.
      // `collection` is always 0: FF9 has one collection per song (docs/72 §6). Programs, the drum kit
      // and the converted timeline (tempo/notes with the track state that affects pitch) follow, so a
      // trace can be compared against the exact bank record and note the conversion will use.
      std::printf("#samples\tcollection\tcollectionSpuDest\tsourceOffset\tsourceLength\t"
                  "sourceLoopOffset\tspuStart\tspuLoop\tbankStart\tbankLoop\tart\tunityKey\t"
                  "pitchRaw\tadsr1\tadsr2\ttraceSsaReg\ttraceLsaReg\taliasArts\tartLoops\r\n");
      for (const auto& s : song.samples) {
        std::string aliases;
        for (std::size_t a = 0; a < s.arts.size(); ++a) {
          if (a != 0) aliases += ',';
          aliases += std::to_string(s.arts[a]);
        }
        std::string artLoops;
        for (std::size_t a = 0; a < s.artLoops.size(); ++a) {
          if (a != 0) artLoops += ',';
          artLoops += std::to_string(s.artLoops[a].first) + ":0x" +
                      [&] {
                        char buf[16];
                        std::snprintf(buf, sizeof(buf), "%X",
                                      static_cast<unsigned>(s.artLoops[a].second));
                        return std::string(buf);
                      }();
        }
        std::printf("sample\t%d\t0x%X\t0x%X\t%u\t0x%X\t0x%X\t0x%X\t0x%X\t0x%X\t%d\t%d\t%d\t0x%X\t0x%X\t"
                    "0x%X\t0x%X\t%s\t%s\r\n",
                    s.collection, s.collectionSpuDest, s.sourceOffset, s.sourceLength,
                    s.sourceLoopOffset, s.spuStart, s.spuLoop, s.bankStart, s.bankLoop, s.art,
                    s.unityKey, s.pitchMultiplierRaw, static_cast<unsigned>(s.adsr1),
                    static_cast<unsigned>(s.adsr2), static_cast<unsigned>(s.spuStart / 8),
                    static_cast<unsigned>(s.spuLoop / 8), aliases.c_str(), artLoops.c_str());
      }
      std::printf("#programs\tprogram\tart\trow\tadsr1\tadsr2\tf0\tf1\tf2\tf3\tf4\tf5\tf6\tf7\r\n");
      for (std::size_t p = 0; p < song.bank.articulations.size(); ++p) {
        const auto& art = song.bank.articulations[p];
        const int artId = p < song.programArtIds.size() ? song.programArtIds[p] : -1;
        const int row = p < song.programRow.size() ? song.programRow[p] : -1;
        const auto& f = art.adsrFields;
        // The inverse of `fieldsFromRegister`, the same packing the FF7 record uses (akao_bank.cpp).
        const std::uint16_t adsr1 = static_cast<std::uint16_t>(
            ((f[5] & 4u) ? 0x8000u : 0u) | (static_cast<std::uint16_t>(f[0] & 0x7Fu) << 8) |
            (static_cast<std::uint16_t>(f[1] & 0x0Fu) << 4) | static_cast<std::uint16_t>(f[2] & 0x0Fu));
        const std::uint16_t adsr2 = static_cast<std::uint16_t>(
            ((f[6] & 4u) ? 0x8000u : 0u) | ((f[6] & 2u) ? 0x4000u : 0u) |
            (static_cast<std::uint16_t>(f[3] & 0x7Fu) << 6) | ((f[7] & 4u) ? 0x20u : 0u) |
            static_cast<std::uint16_t>(f[4] & 0x1Fu));
        std::printf("program\t%zu\t%d\t%d\t0x%X\t0x%X", p, artId, row,
                    static_cast<unsigned>(adsr1), static_cast<unsigned>(adsr2));
        for (std::uint8_t field : art.adsrFields) std::printf("\t%u", static_cast<unsigned>(field));
        std::printf("\r\n");
      }
      // THE DRUM KIT: the audio-side records the oracle needs to explain drum pitch (key index, art,
      // relative unity key, attenuation/pan). FF9's kit index is the note's absolute key (no transpose).
      std::printf("#drums\tkey\tart\trelUnity\tattack\tsustainRate\tsustainMode\treleaseRate\t"
                  "attenuation\tpanReverb\r\n");
      for (std::size_t k = 0; k < song.drums.size(); ++k) {
        const akao::Ff9DrumVoice& d = song.drums[k];
        std::printf("drum\t%zu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\r\n", k, d.art, d.relUnity,
                    d.attack, d.sustainRate, d.sustainMode, d.releaseRate, d.attenuation, d.panReverb);
      }
      std::printf("#notes\troad\ttrack\ttick\tkey\tduration\tprogram\tart\ttuning\ttranspose\r\n");
      for (std::size_t t = 0; t < song.sequence.tracks.size(); ++t) {
        const auto& track = song.sequence.tracks[t];
        int currentProgram = -1;
        int currentTuning = 0;
        int currentTranspose = 0;
        for (const auto& e : track.events) {
          if (e.opcode == 0xE8 && e.operandBytes >= 2) {
            const std::uint16_t period =
                static_cast<std::uint16_t>(e.raw[0] | (static_cast<std::uint16_t>(e.raw[1]) << 8));
            std::printf("tempo\t%d\t%u\r\n", static_cast<int>(e.tick), static_cast<unsigned>(period));
          }
          if (e.opcode == 0xA1 && e.operandBytes >= 1) currentProgram = e.operand;
          if (e.opcode == 0xD8 && e.operandBytes >= 1) {
            currentTuning = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          }
          if (e.opcode == 0xC0 && e.operandBytes >= 1) {
            currentTranspose = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          }
          if (e.category == akao::Category::Note) {
            const int artId =
                currentProgram >= 0 && currentProgram < static_cast<int>(song.programArtIds.size())
                    ? song.programArtIds[static_cast<std::size_t>(currentProgram)]
                    : -1;
            std::printf("note\t%zu\t%d\t%d\t%d\t%d\t%d\t%d\t%d\r\n", t, static_cast<int>(e.tick), e.key,
                        e.duration, currentProgram, artId, currentTuning, currentTranspose);
          }
        }
      }
      return 0;
    }
    if (arg1 == "--ff9-import") return song.sequence.tracks.empty() ? 1 : 0;
#ifndef AKSEQ_NO_CHIP
    if (song.sequence.tracks.empty() || song.bank.empty()) {
      std::printf("error: nothing to render (no tracks or empty bank)\n");
      return 1;
    }
    const fs::path outPath = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::atof(argv[4]) : 45.0;
    const unsigned rate = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 44100u;
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    std::vector<std::int16_t> stereo(frames * 2, 0);
    {
      akseq::play::PlayerOptions options;
      options.sampleRate = rate;
      options.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
      options.playbackSeconds = seconds;
      options.loop = false;
      akseq::play::Player player(song.sequence, options);
      constexpr std::size_t kChunk = 512;
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t n = std::min(kChunk, frames - done);
        player.render(stereo.data() + done * 2, n);
        done += n;
      }
    }
    std::int32_t peak = 0;
    double sum = 0.0;
    for (auto sample : stereo) {
      peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
      sum += static_cast<double>(sample) * static_cast<double>(sample);
    }
    const double rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
    std::printf("render     : %.2f s at %u Hz, peak %d, RMS %.1f\n", seconds, rate, peak, rms);
    if (!outPath.empty()) {
      if (!akseq::play::writeWav(outPath.string(), stereo, rate)) {
        std::printf("error: cannot write %s\n", outPath.string().c_str());
        return 1;
      }
      std::printf("wrote      : %s\n", outPath.string().c_str());
    }
    return rms > 1.0 ? 0 : 1;
#else
    std::printf("error: this build has no chip layer, so --ff9-render cannot run\n");
    return 1;
#endif
  }
  // FF9 SOUND-LIBRARY CENSUS (docs/75): every document's collection, hashed by content so the corpus
  // dedupe is reproducible. One TSV row per document on stdout, the corpus totals on stderr.
  if (arg1 == "--ff9-library") {
    if (argc < 3) {
      std::printf("error: --ff9-library needs a directory of .psf files\n");
      return 2;
    }
    const fs::path dir(argv[2]);
    if (!fs::is_directory(dir)) {
      std::printf("error: %s is not a directory\n", dir.string().c_str());
      return 2;
    }
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(dir)) {
      if (!entry.is_regular_file()) continue;
      if (entry.path().extension() != ".psf" && entry.path().extension() != ".minipsf") continue;
      files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
      std::printf("error: no .psf files in %s\n", dir.string().c_str());
      return 2;
    }
    std::map<std::uint64_t, std::uint32_t> unique;  // content hash -> payload bytes
    std::uint64_t perSongBytes = 0;
    int docCount = 0;
    int totalArts = 0;
    int totalRegions = 0;
    int totalDrums = 0;
    int totalStarts = 0;
    int failures = 0;
    std::printf("document\tartStart\tartCount\tregions\tdrums\tsampleStarts\tsampleBytes\n");
    for (const fs::path& file : files) {
      auto chain = loadChain(file);
      if (!chain.ok()) {
        std::fprintf(stderr, "skip %s: chain %s\n", file.filename().string().c_str(),
                     akseq::base::codeName(chain.error.code));
        ++failures;
        continue;
      }
      auto program = flatten(chain.value);
      if (!program.ok()) {
        std::fprintf(stderr, "skip %s: flatten %s\n", file.filename().string().c_str(),
                     program.error.detail.c_str());
        ++failures;
        continue;
      }
      auto census = akao::censusFf9Document(program.value.image, program.value.loadVma);
      if (!census.ok()) {
        std::fprintf(stderr, "skip %s: %s\n", file.filename().string().c_str(),
                     census.error.detail.c_str());
        ++failures;
        continue;
      }
      const akao::Ff9SampleCensus& c = census.value;
      ++docCount;
      totalArts += c.artCount;
      totalRegions += c.regions;
      totalDrums += c.drumRecords;
      totalStarts += c.sampleStarts;
      perSongBytes += c.sampleBytes;
      for (const auto& [hash, bytes] : c.samples) unique.emplace(hash, bytes);
      std::printf("%s\t%d\t%d\t%d\t%d\t%d\t%llu\n", file.filename().string().c_str(), c.artStart,
                  c.artCount, c.regions, c.drumRecords, c.sampleStarts,
                  static_cast<unsigned long long>(c.sampleBytes));
    }
    std::uint64_t uniqueBytes = 0;
    for (const auto& [hash, bytes] : unique) uniqueBytes += bytes;
    std::fprintf(stderr,
                 "ff9 library: %d document(s), %d failed; %d art(s), %d region(s), %d drum record(s)\n"
                 "  sample payloads: %d per-document starts, %zu unique by content\n"
                 "  sample bytes   : %llu per-song total (%.2f MiB), %llu unique (%.2f MiB), "
                 "dedupe saving %.1f%%\n",
                 docCount, failures, totalArts, totalRegions, totalDrums, totalStarts, unique.size(),
                 static_cast<unsigned long long>(perSongBytes),
                 static_cast<double>(perSongBytes) / 1048576.0,
                 static_cast<unsigned long long>(uniqueBytes),
                 static_cast<double>(uniqueBytes) / 1048576.0,
                 perSongBytes == 0 ? 0.0
                                   : 100.0 * (1.0 - static_cast<double>(uniqueBytes) /
                                                       static_cast<double>(perSongBytes)));
    return failures == 0 ? 0 : 1;
  }
  if (arg1 == "--probe") {
    if (argc < 3) {
      std::printf(
          "error: --probe needs a .minipsf file [instructions] [tailPcs] [eventLimit] [stride] "
          "[kickAddress]\n");
      return 2;
    }
    const std::size_t count = argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 60000000;
    const std::size_t tail = argc > 4 ? std::strtoull(argv[4], nullptr, 0) : 64;
    const std::size_t limit = argc > 5 ? std::strtoull(argv[5], nullptr, 0) : 200;
    const std::size_t stride = argc > 6 ? std::strtoull(argv[6], nullptr, 0) : 64;
    // THE VBLANK SUBSTITUTION'S ADDRESS, and 0 means "do not substitute".
    //
    // It is the guest address of the halfword the driver parks on ($gp+0xC4). Passing nothing keeps the
    // run unassisted, which is the honest default: the substitution stands in for interrupt delivery,
    // so a trace that used it is not the same trace as one that did not, and the kick count is printed
    // either way so the two can never be confused.
    const std::uint32_t kick =
        argc > 7 ? static_cast<std::uint32_t>(std::strtoul(argv[7], nullptr, 0)) : 0;
    return probe(fs::path(argv[2]), count, tail, limit, stride, kick);
  }
  if (arg1 == "--spu") {
    if (argc < 3) {
      std::printf("error: --spu needs a .minipsf file [instructions] [focusAddress] [show]\n");
      return 2;
    }
    const std::size_t count = argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 2000000;
    const std::uint32_t focus =
        argc > 4 ? static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 0)) : 0;
    const std::size_t show = argc > 5 ? std::strtoull(argv[5], nullptr, 0) : 40;
    return spuTrace(fs::path(argv[2]), count, focus, show);
  }
  if (arg1 == "--loops") {
    if (argc < 3) {
      std::printf("error: --loops needs a directory\n");
      return 2;
    }
    return loopReport(fs::path(argv[2]));
  }
  if (arg1 == "--drums") {
    if (argc < 3) {
      std::printf("error: --drums needs a directory\n");
      return 2;
    }
    return drumReport(fs::path(argv[2]));
  }
  if (arg1 == "--gaps") {
    if (argc < 3) {
      std::printf("error: --gaps needs a .minipsf file\n");
      return 2;
    }
    return gapReport(fs::path(argv[2]));
  }
  if (arg1 == "--tempo") {
    if (argc < 3) {
      std::printf("error: --tempo needs a directory\n");
      return 2;
    }
#ifdef AKSEQ_NO_CHIP
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so the player (and with "
                "it the tempo report) was not compiled in\n");
    return 2;
#else
    return tempoReport(fs::path(argv[2]));
#endif
  }
  if (arg1 == "--histogram") {
    if (argc < 3) {
      std::printf("error: --histogram needs a directory\n");
      return 2;
    }
    return histogram(fs::path(argv[2]));
  }
  if (arg1 == "--edit-note") {
    // --edit-note <in> <track> <event> add <key> <out>
    // --edit-note <in> <track> <event> del <out>
    // argv[1] is the mode, so the input is argv[2].
    if (argc < 7) {
      std::printf("error: --edit-note needs <in> <track> <event> add <key> <out> "
                  "or <in> <track> <event> del <out>\n");
      return 2;
    }
    const fs::path input(argv[2]);
    const auto track = static_cast<std::size_t>(std::atoi(argv[3]));
    const auto event = static_cast<std::size_t>(std::atoi(argv[4]));
    const std::string verb(argv[5]);
    if (verb == "add") {
      if (argc < 8) {
        std::printf("error: --edit-note add needs a key and an output path\n");
        return 2;
      }
      return editNote(input, track, event, true, std::atoi(argv[6]), fs::path(argv[7]));
    }
    if (verb == "key") {
      if (argc < 8) {
        std::printf("error: --edit-note key needs a new key and an output path\n");
        return 2;
      }
      return retuneNote(input, track, event, std::atoi(argv[6]), fs::path(argv[7]));
    }
    if (verb == "del") {
      return editNote(input, track, event, false, 0, fs::path(argv[6]));
    }
    std::printf("error: --edit-note expects 'add', 'key' or 'del', not '%s'\n", verb.c_str());
    return 2;
  }
  if (arg1 == "--vibrato") {
    if (argc < 3) {
      std::printf("error: --vibrato needs a fixture directory\n");
      return 2;
    }
    return vibratoReport(fs::path(argv[2]));
  }
  if (arg1 == "--bank") {
    if (argc < 3) {
      std::printf("error: --bank needs a .minipsf\n");
      return 2;
    }
    return bankReport(fs::path(argv[2]));
  }
  if (arg1 == "--voice-trace") {
    if (argc < 5) {
      std::printf("error: --voice-trace needs <file.minipsf> <fromSeconds> <toSeconds> [maxRows]\n");
      return 2;
    }
    const double from = std::strtod(argv[3], nullptr);
    const double to = std::strtod(argv[4], nullptr);
    const std::size_t maxRows =
        argc > 5 ? static_cast<std::size_t>(std::strtoull(argv[5], nullptr, 10)) : 0;
#ifdef AKSEQ_NO_CHIP
    (void)from;
    (void)to;
    (void)maxRows;
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so the player and its\n"
                "tempo map were not compiled in and there is no voice to trace\n");
    return 2;
#else
    return voiceTrace(fs::path(argv[2]), from, to, maxRows);
#endif
  }

  if (arg1 == "--modulation") {

    if (argc < 3) {
      std::printf("error: --modulation needs a fixture directory\n");
      return 2;
    }
    return modulationReport(fs::path(argv[2]));
  }
  if (arg1 == "--set-tempo") {
    if (argc < 5) {
      std::printf("error: --set-tempo needs <in.minipsf> <bpm> <out.minipsf>\n");
      return 2;
    }
    return setTempo(fs::path(argv[2]), std::atof(argv[3]), fs::path(argv[4]));
  }
  if (arg1 == "--set-meter") {
    if (argc < 6) {
      std::printf("error: --set-meter needs <in.minipsf> <numerator> <denominator> <out.minipsf>\n");
      return 2;
    }
    return setMeter(fs::path(argv[2]), std::atoi(argv[3]), std::atoi(argv[4]), fs::path(argv[5]));
  }
  if (arg1 == "--transpose") {
    if (argc < 5) {
      std::printf("error: --transpose needs <in.minipsf> <semitones> <out.minipsf>\n");
      return 2;
    }
    return transposeSong(fs::path(argv[2]), std::atoi(argv[3]), fs::path(argv[4]));
  }
  if (arg1 == "--render") {
    if (argc < 3) {
      std::printf("error: --render needs a .minipsf file [out.wav] [maxSeconds]\n");
      return 2;
    }
    const fs::path out = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::strtod(argv[4], nullptr) : 1.0e9;
    const bool loop = !(argc > 5 && std::string(argv[5]) == "noloop");
    // The 6th argument is the OUTPUT RATE. 44100 is the chip's own clock and was this tool's only mode;
    // the application renders at 48000, and a rate-dependent pitch bug lives in exactly that gap.
    unsigned rate = 44100;
    if (argc > 6) {
      const long parsed = std::strtol(argv[6], nullptr, 10);
      if (parsed >= 8000 && parsed <= 192000) {
        rate = static_cast<unsigned>(parsed);
      } else {
        std::printf("error: rate %s is out of range (8000..192000)\n", argv[6]);
        return 2;
      }
    }
    // The 7th argument is a MUTE MASK in hex: bit N set silences track N, so a single-track reference
    // recording can be compared against the same instrument in our render rather than against the mix.
    std::uint64_t mutedTracks = 0;
    if (argc > 7) {
      mutedTracks = static_cast<std::uint64_t>(std::strtoull(argv[7], nullptr, 16));
      if (mutedTracks == 0) {
        std::printf("error: mute mask %s is zero or not hex (e.g. FFFFFFFE talks about track 0)\n",
                    argv[7]);
        return 2;
      }
    }
#ifdef AKSEQ_NO_CHIP
    (void)out;
    (void)seconds;
    (void)loop;
    (void)mutedTracks;
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so the player was not "
                "compiled in and there is nothing to render with\n");
    return 2;
#else
    return renderSong(fs::path(argv[2]), out, seconds, loop, rate, mutedTracks);
#endif
  }
  if (arg1 == "--audition") {
    if (argc < 4) {
      std::printf("error: --audition needs <file.minipsf> <outdir> [secondsPerNote]\n");
      return 2;
    }
    const fs::path outDir(argv[3]);
    const double seconds = argc > 4 ? std::strtod(argv[4], nullptr) : 1.6;
#ifdef AKSEQ_NO_CHIP
    (void)outDir;
    (void)seconds;
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so there is nothing to "
                "render the articulations with\n");
    return 2;
#else
    return audition(fs::path(argv[2]), outDir, seconds);
#endif
  }
  if (arg1 == "--audition-raw") {
    if (argc < 4) {
      std::printf("error: --audition-raw needs <file.minipsf> <outdir>\n");
      return 2;
    }
    const fs::path outDir(argv[3]);
#ifdef AKSEQ_NO_CHIP
    (void)outDir;
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so there is nothing to "
                "decode the articulations with\n");
    return 2;
#else
    return auditionRaw(fs::path(argv[2]), outDir);
#endif
  }
  if (arg1 == "--pianoroll") {
    if (argc < 3) {
      std::printf("error: --pianoroll needs a .minipsf file [output.svg]\n");
      return 2;
    }
    return pianoRoll(fs::path(argv[2]), argc > 3 ? fs::path(argv[3]) : fs::path());
  }
  if (arg1 == "--ff4-echo") {
    if (argc < 3) {
      std::printf("error: --ff4-echo needs a .spc snapshot [delayMilliseconds]\n");
      return 2;
    }
    const double delayOverride = argc > 3 ? std::strtod(argv[3], nullptr) : 0.0;
    return ff4EchoReport(fs::path(argv[2]), delayOverride);
  }
  if (arg1 == "--ff4-dump") {
    if (argc < 3) {
      std::printf("error: --ff4-dump needs <outdir> and a bank from --ff4-bank <rom.sfc>\n");
      return 2;
    }
#ifdef AKSEQ_NO_CHIP
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so the sample bank layer\n"
                "and its transcoder were not compiled in\n");
    return 2;
#else
    return ff4Dump(fs::path(argv[2]));
#endif
  }
  if (arg1 == "--render-bank") {
    if (argc < 3) {
      std::printf("error: --render-bank needs <song.minipsf> [out.wav] [seconds], plus a bank from\n"
                  "         --ff4-bank <ff4-rom.sfc> [--ff4-spc <song.spc>]\n");
      return 2;
    }
    const fs::path out = argc > 3 ? fs::path(argv[3]) : fs::path();
    const double seconds = argc > 4 ? std::strtod(argv[4], nullptr) : 1.0e9;
    unsigned rate = 44100;
    if (argc > 5) {
      const long parsed = std::strtol(argv[5], nullptr, 10);
      if (parsed >= 8000 && parsed <= 192000) {
        rate = static_cast<unsigned>(parsed);
      } else {
        std::printf("error: rate %s is out of range (8000..192000)\n", argv[5]);
        return 2;
      }
    }
#ifdef AKSEQ_NO_CHIP
    (void)out;
    (void)seconds;
    (void)rate;
    std::printf("unavailable: this build was configured with AKSEQ_NO_CHIP, so there is no player to\n"
                "render the song with\n");
    return 2;
#else
    return renderBank(fs::path(argv[2]), out, seconds, rate);
#endif
  }
  if (arg1 == "--coverage" || arg1 == "--coverage-gate") {
    if (argc < 3) {
      std::printf("error: %s needs a directory\n", arg1.c_str());
      return 2;
    }
    return coverage(fs::path(argv[2]), arg1 == "--coverage-gate");
  }
  if (arg1 == "--decode") {
    if (argc < 3) {
      std::printf("error: --decode needs a directory\n");
      return 2;
    }
    const bool verbose = (argc > 3 && std::string(argv[3]) == "--verbose");
    return decodeDir(fs::path(argv[2]), verbose);
  }
  if (arg1 == "--digest") {
    if (argc < 3) {
      std::printf("error: --digest needs a directory\n");
      return 2;
    }
    return digest(fs::path(argv[2]), argc > 3 ? fs::path(argv[3]) : fs::path{});
  }
  if (arg1 == "--golden") {
    if (argc < 4) {
      std::printf("error: --golden needs a fixture directory and an output directory\n");
      return 2;
    }
    return golden(fs::path(argv[2]), fs::path(argv[3]));
  }
  if (arg1 == "--mips") {
    if (argc < 3) {
      std::printf("error: --mips needs a file\n");
      return 2;
    }
    const std::size_t count = (argc > 3) ? static_cast<std::size_t>(std::atoll(argv[3])) : 48;
    const std::uint32_t at = (argc > 4) ? static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 0)) : 0;
    return mips(fs::path(argv[2]), count, at);
  }
  if (arg1 == "--bios") {
    if (argc < 3) {
      std::printf("error: --bios needs a file\n");
      return 2;
    }
    return bios(fs::path(argv[2]));
  }
  if (arg1 == "--run") {
    if (argc < 3) {
      std::printf("error: --run needs a file\n");
      return 2;
    }
    const std::size_t count =
        (argc > 3) ? static_cast<std::size_t>(std::atoll(argv[3])) : 2000000;
    const std::uint32_t peek =
        (argc > 4) ? static_cast<std::uint32_t>(std::strtoul(argv[4], nullptr, 0)) : 0;
    const std::uint32_t trace =
        (argc > 5) ? static_cast<std::uint32_t>(std::strtoul(argv[5], nullptr, 0)) : 0;
    const unsigned traceLimit = (argc > 6) ? static_cast<unsigned>(std::atoi(argv[6])) : 12;
    return runProgram(fs::path(argv[2]), count, peek, trace, traceLimit);
  }
  return info(fs::path(arg1));
}
