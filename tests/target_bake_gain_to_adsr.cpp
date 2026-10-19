// Akao Sequencer -- THE ENVELOPE DIRECTION CONVERSIONS: ADSR <-> GAIN.
//
// THE USER'S REQUIREMENT, verbatim (2026-10-19): "remember to convert the ADSR to GAIN when converting from FF5
// or higher to FF4. Also remember to convert from GAIN to ADSR when converting from FF4 to other drivers".
//
// The ADSR -> GAIN direction is the FF4 TARGET bake (`target_bake_ff4.cpp`): FF4 has no ADSR command, so the
// model's ADSR fields are folded into the bank's GAIN envelopes and the only envelope field a sequence may
// still carry is the release (`$DD GainRelease`). This file asserts that direction is NAMED in the report.
//
// The GAIN -> ADSR direction did not exist and is what this file gates: an FF4 source carries NO ADSR command
// at all (its instruments' shape is the hardware GAIN envelope plus the `$DC` level program), so before the
// fix a bake for FF5/FF6 reported "adsr=0 releaseKept=0" and the exported file used the TARGET driver's own
// per-instrument table. The bake now writes the SOURCE BANK's measured GAIN -> ADSR approximation (the
// articulation fields the FF4 bank builder calibrates from docs/45) into the target's own ADSR field commands
// immediately after every program change, so the target's handler overrides its table with FF4's shape.
//
// WHAT IS GATED HERE
//   1. FF4 -> FF6 and FF4 -> FF5 bake: `gainToAdsrEvents`/`gainToAdsrInstruments` are non-zero, the report
//      names the direction, and the notes are unchanged.
//   2. THE COMMANDS ARE THE BANK'S ENVELOPE: every ProgramChange is followed by attack/decay/sustain-level/
//      sustain-rate commands whose operands equal the source articulation's fields.
//   3. A MUTATION CONTROL: changing one bank field changes exactly that command by the same amount -- a bake
//      that ignored the bank (or hard-coded a table) fails.
//   4. THE EXPORTED FILE CARRIES THEM: FF4 -> FF6 and FF4 -> FF5 through the driver registry, then the file is
//      re-imported through the target's own decoder and its ADSR events are counted.
//   5. The reverse direction is named too ("ADSR -> GAIN" on an FF6 -> FF4 bake).
//
// Fixture-gated on the FF4/FF5/FF6 cartridges; exits 3 (CTest SKIP) when they are absent.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/target_bake.h"

#ifndef AKSEQ_FF4_DIR
#error "AKSEQ_FF4_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF5_DIR
#error "AKSEQ_FF5_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF6_DIR
#error "AKSEQ_FF6_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace {

namespace snes = akseq::codec::snes;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what) {
  ++checks;
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

std::string dec(std::size_t value) { return std::to_string(value); }

bool readFile(const std::string& path, std::vector<std::uint8_t>* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size <= 0) return false;
  in.seekg(0, std::ios::beg);
  out->assign(static_cast<std::size_t>(size), 0);
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out->data()), size));
}

bool contains(const std::vector<std::string>& lines, const std::string& needle) {
  for (const std::string& line : lines) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

std::string join(const std::vector<std::string>& lines) {
  std::string text;
  for (const std::string& line : lines) text += line + "\n";
  return text;
}

// One track's notes as (tick, key) in file order, for the "the bake changed no note" assertion.
std::vector<std::pair<int, int>> notesOf(const Sequence& sequence, std::size_t track) {
  std::vector<std::pair<int, int>> notes;
  if (track >= sequence.tracks.size()) return notes;
  for (const Event& event : sequence.tracks[track].events) {
    if (event.category == Category::Note) notes.push_back({event.tick, event.key});
  }
  return notes;
}

bool sameNotes(const Sequence& before, const Sequence& after) {
  const std::size_t tracks = std::min<std::size_t>(before.tracks.size(), after.tracks.size());
  if (before.tracks.size() != after.tracks.size()) return false;
  for (std::size_t track = 0; track < tracks; ++track) {
    if (notesOf(before, track) != notesOf(after, track)) return false;
  }
  return true;
}

// THE FOUR ADSR FIELD COMMANDS the bake writes, in the order it writes them, and the source-bank field index
// each carries.
struct ExpectedFieldCommand {
  std::uint8_t opcode;
  int fieldIndex;
};
constexpr ExpectedFieldCommand kFieldCommands[4] = {
    {0xAD, 0},  // attack rate
    {0xAE, 1},  // decay rate
    {0xAF, 2},  // sustain level
    {0xB1, 3},  // sustain rate
};

// Verify that every ProgramChange in `baked` is followed by the four commands carrying the source bank's
// articulation fields. Returns the number of program changes verified; fills `mismatches` with what failed.
std::size_t verifyEnvelopeCommands(const Sequence& baked, const akseq::play::AkaoBank& bank,
                                   std::string* mismatches) {
  std::size_t verified = 0;
  for (std::size_t trackIndex = 0; trackIndex < baked.tracks.size(); ++trackIndex) {
    const auto& events = baked.tracks[trackIndex].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (events[i].opcode != 0xA1) continue;
      const int program = static_cast<int>(events[i].raw[0]);
      const std::size_t articulation = bank.articulationForProgram(program);
      if (articulation >= bank.articulations.size()) continue;
      const std::array<std::uint8_t, 8>& fields = bank.articulations[articulation].adsrFields;
      bool ok = i + 4 < events.size();
      if (ok) {
        for (std::size_t k = 0; k < 4; ++k) {
          const Event& command = events[i + 1 + k];
          if (command.opcode != kFieldCommands[k].opcode ||
              command.raw[0] != fields[kFieldCommands[k].fieldIndex] || command.tick != events[i].tick) {
            ok = false;
            break;
          }
        }
      }
      if (!ok) {
        *mismatches += " track " + dec(trackIndex) + " program " + dec(static_cast<std::size_t>(program)) +
                       " attack=" + dec(fields[0]) + " decay=" + dec(fields[1]) +
                       " sustain=" + dec(fields[2]) + " rate=" + dec(fields[3]) + ";";
        continue;
      }
      ++verified;
    }
  }
  return verified;
}

// The attack operand a bake wrote for `program`'s first ProgramChange, or -1 when it wrote none.
int attackWrittenFor(const Sequence& baked, int program) {
  for (const auto& track : baked.tracks) {
    for (std::size_t i = 0; i + 1 < track.events.size(); ++i) {
      if (track.events[i].opcode != 0xA1 || static_cast<int>(track.events[i].raw[0]) != program) continue;
      if (track.events[i + 1].opcode == 0xAD) return static_cast<int>(track.events[i + 1].raw[0]);
      return -1;
    }
  }
  return -1;
}

// Every ADSR field event a decoder produced, counted by class, for the re-import assertion.
int countDecodedAdsr(const Sequence& sequence) {
  int count = 0;
  for (const auto& track : sequence.tracks) {
    for (const Event& event : track.events) {
      switch (event.opcode) {
        case 0xAD:
        case 0xAE:
        case 0xAF:
        case 0xB0:
        case 0xB1:
          ++count;
          break;
        default:
          break;
      }
    }
  }
  return count;
}

}  // namespace

int main() {
  using namespace akseq;
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::vector<std::uint8_t> ff4Rom;
  std::vector<std::uint8_t> ff5Rom;
  std::vector<std::uint8_t> ff6Rom;
  if (!readFile(std::string(AKSEQ_FF4_DIR) + "/Final Fantasy IV (Japan).sfc", &ff4Rom) ||
      !readFile(std::string(AKSEQ_FF5_DIR) + "/Final Fantasy V (Japan).sfc", &ff5Rom) ||
      !readFile(std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc", &ff6Rom)) {
    std::printf("SKIP: the FF4/FF5/FF6 cartridges are not in the tree (fixtures are gitignored)\n");
    return 3;
  }

  // ---- THE FF4 SOURCE: a real song decoded from its cartridge, with the game's own sample ids ------------
  snes::SnesConvertOptions convert;
  convert.replaceSoundbank = true;
  // The Prelude is short, so the FF4 -> FF5/FF6 export below fits the target base's own song region.
  const auto modelResult = snes::decodeSnesSongToFf7(ff4Rom, 21 /* "The Prelude" */, convert);
  check(modelResult.ok(), "the FF4 source song did not decode: " + modelResult.error.detail);
  if (!modelResult.ok()) {
    std::printf("gain to adsr: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
  }
  const Sequence& model = modelResult.value;
  std::string bankDetail;
  std::shared_ptr<const play::AkaoBank> bank = play::buildFf4BankForImport(ff4Rom, {}, &bankDetail);
  check(bank != nullptr, "the FF4 bank builder refused the cartridge: " + bankDetail);
  if (bank == nullptr) {
    std::printf("gain to adsr: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
  }

  // ---- 1 + 2. FF4 -> FF6: THE GAIN SHAPE AS V4 ADSR COMMANDS ------------------------------------------
  play::TargetBakeResult ff6Bake = play::bakeForTargetDriver(model, bank, "ff6", "ff4");
  check(ff6Bake.report.baked, "the FF4 -> FF6 bake did not run");
  check(ff6Bake.report.gainToAdsrEvents > 0,
        "the FF4 -> FF6 bake wrote no GAIN -> ADSR command (gainToAdsrEvents=0)");
  check(ff6Bake.report.gainToAdsrInstruments > 0,
        "the FF4 -> FF6 bake gave no instrument an ADSR envelope (gainToAdsrInstruments=0)");
  check(contains(ff6Bake.report.diagnostics, "GAIN -> ADSR"),
        "the FF4 -> FF6 bake does not NAME the GAIN -> ADSR direction:\n" +
            join(ff6Bake.report.diagnostics));
  check(sameNotes(model, ff6Bake.sequence), "the FF4 -> FF6 bake changed the song's notes");
  std::string ff6Mismatches;
  const std::size_t ff6Verified = verifyEnvelopeCommands(ff6Bake.sequence, *bank, &ff6Mismatches);
  check(ff6Verified > 0, "no FF4 -> FF6 envelope command matched the source bank's articulation fields:" +
                             ff6Mismatches);
  check(ff6Verified == ff6Bake.report.gainToAdsrInstruments,
        "the FF4 -> FF6 enumerator says " + dec(static_cast<std::size_t>(ff6Bake.report.gainToAdsrInstruments)) +
            " instrument(s) but " + dec(ff6Verified) + " verify:" + ff6Mismatches);

  // ---- 3. THE MUTATION CONTROL ------------------------------------------------------------------------
  //
  // One articulation's ATTACK field is changed in a copy of the bank; the bake's 0xAD for that program must
  // change by exactly that amount. A bake that ignored the bank (or wrote a fixed table) fails here.
  int mutatedProgram = -1;
  std::size_t mutatedArticulation = 0;
  for (const auto& track : ff6Bake.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode != 0xA1) continue;
      const std::size_t articulation = bank->articulationForProgram(static_cast<int>(event.raw[0]));
      if (articulation >= bank->articulations.size()) continue;
      mutatedProgram = static_cast<int>(event.raw[0]);
      mutatedArticulation = articulation;
      break;
    }
    if (mutatedProgram >= 0) break;
  }
  check(mutatedProgram >= 0, "no ProgramChange resolves to an articulation to mutate");
  if (mutatedProgram >= 0) {
    const int originalAttack = static_cast<int>(bank->articulations[mutatedArticulation].adsrFields[0]);
    const int mutatedAttack = originalAttack < 120 ? originalAttack + 3 : originalAttack - 3;
    auto mutatedBank = std::make_shared<play::AkaoBank>(*bank);
    mutatedBank->articulations[mutatedArticulation].adsrFields[0] = static_cast<std::uint8_t>(mutatedAttack);
    play::TargetBakeResult mutatedBake =
        play::bakeForTargetDriver(model, std::move(mutatedBank), "ff6", "ff4");
    check(mutatedBake.report.baked, "the mutated FF4 -> FF6 bake did not run");
    check(attackWrittenFor(ff6Bake.sequence, mutatedProgram) == originalAttack,
          "the baseline bake's attack operand is not the bank's attack field");
    check(attackWrittenFor(mutatedBake.sequence, mutatedProgram) == mutatedAttack,
          "the bake IGNORED the mutated bank field: expected attack " + dec(static_cast<std::size_t>(mutatedAttack)) +
              ", got " + dec(static_cast<std::size_t>(std::max(0, attackWrittenFor(mutatedBake.sequence, mutatedProgram)))));
  }

  // ---- 1 (again). FF4 -> FF5: the same direction on the V3 target --------------------------------------
  play::TargetBakeResult ff5Bake = play::bakeForTargetDriver(model, bank, "ff5", "ff4");
  check(ff5Bake.report.baked, "the FF4 -> FF5 bake did not run");
  check(ff5Bake.report.gainToAdsrEvents > 0, "the FF4 -> FF5 bake wrote no GAIN -> ADSR command");
  check(contains(ff5Bake.report.diagnostics, "GAIN -> ADSR"),
        "the FF4 -> FF5 bake does not NAME the GAIN -> ADSR direction:\n" +
            join(ff5Bake.report.diagnostics));
  std::string ff5Mismatches;
  const std::size_t ff5Verified = verifyEnvelopeCommands(ff5Bake.sequence, *bank, &ff5Mismatches);
  check(ff5Verified > 0, "no FF4 -> FF5 envelope command matched the source bank's fields:" + ff5Mismatches);
  check(sameNotes(model, ff5Bake.sequence), "the FF4 -> FF5 bake changed the song's notes");

  // ---- 4. THE EXPORTED FILES CARRY THEM ---------------------------------------------------------------
  {
    // FF4 -> FF6 through the driver registry (the shell's own path), then the target decoder counts them.
    driver::OutputRequest request;
    request.sequence = &model;
    request.bank = bank.get();
    request.sourceDriverId = "ff4";
    request.driverBase = snes::suppliedSnesExportBase("ff6");
    request.title = "FF4 Prelude -> ff6 GAIN -> ADSR";
    const driver::OutputDriver* writer = driver::outputDriverById("ff6");
    check(writer != nullptr, "the ff6 output driver is not registered");
    if (writer != nullptr) {
      auto exported = writer->encode(request);
      check(exported.ok(), "the FF4 -> FF6 export was refused: " + exported.error.detail + "\n" +
                               join(exported.value.report.diagnostics));
      check(contains(exported.value.report.diagnostics, "GAIN -> ADSR"),
            "the FF4 -> FF6 export report does not name the GAIN -> ADSR bake");
      if (exported.ok()) {
        auto snapshot = snes::SpcSnapshot::fromBytes(exported.value.bytes);
        check(snapshot.ok(), "the FF4 -> FF6 export is not a valid .spc");
        if (snapshot.ok()) {
          const auto reread = snes::decodeFf6SpcToFf7(snapshot.value, snes::Ff6ConvertOptions{});
          check(reread.ok(), "the exported FF4 -> FF6 snapshot does not re-import: " + reread.error.detail);
          if (reread.ok()) {
            const int adsr = countDecodedAdsr(reread.value);
            check(adsr > 0, "the exported FF4 -> FF6 .spc carries NO ADSR events after re-import");
            std::printf("FF4 -> ff6: %d ADSR field command(s) in the re-imported file\n", adsr);
          }
        }
      }
    }
  }
  {
    // FF4 -> FF5 the same way.
    driver::OutputRequest request;
    request.sequence = &model;
    request.bank = bank.get();
    request.sourceDriverId = "ff4";
    request.driverBase = snes::suppliedSnesExportBase("ff5");
    request.title = "FF4 Prelude -> ff5 GAIN -> ADSR";
    const driver::OutputDriver* writer = driver::outputDriverById("ff5");
    check(writer != nullptr, "the ff5 output driver is not registered");
    if (writer != nullptr) {
      auto exported = writer->encode(request);
      check(exported.ok(), "the FF4 -> FF5 export was refused: " + exported.error.detail + "\n" +
                               join(exported.value.report.diagnostics));
      check(contains(exported.value.report.diagnostics, "GAIN -> ADSR"),
            "the FF4 -> FF5 export report does not name the GAIN -> ADSR bake");
      if (exported.ok()) {
        const auto reread = snes::decodeFf5SpcToFf7(exported.value.bytes);
        check(reread.ok(), "the exported FF4 -> FF5 snapshot does not re-import: " + reread.error.detail);
        if (reread.ok()) {
          const int adsr = countDecodedAdsr(reread.value);
          check(adsr > 0, "the exported FF4 -> FF5 .spc carries NO ADSR events after re-import");
          std::printf("FF4 -> ff5: %d ADSR field command(s) in the re-imported file\n", adsr);
        }
      }
    }
  }

  // ---- 5. THE REVERSE DIRECTION IS NAMED (ADSR -> GAIN, FF4 target) ------------------------------------
  {
    snes::Ff6ConvertOptions ff6Convert;
    ff6Convert.replaceSoundbank = true;
    const auto ff6Model = snes::decodeFf6RomSongToFf7(ff6Rom, 0 /* "316 The Prelude" */, ff6Convert);
    check(ff6Model.ok(), "the FF6 source song did not decode: " + ff6Model.error.detail);
    std::string ff6BankDetail;
    std::shared_ptr<const play::AkaoBank> ff6Bank =
        play::akaoSnesBankForImport("ff6", ff6Rom, {}, "316 The Prelude", &ff6BankDetail);
    check(ff6Bank != nullptr, "the FF6 bank builder refused the cartridge: " + ff6BankDetail);
    if (ff6Model.ok() && ff6Bank != nullptr) {
      const play::TargetBakeResult ff4Bake = play::bakeForTargetDriver(ff6Model.value, ff6Bank, "ff4", "ff6");
      check(ff4Bake.report.baked, "the FF6 -> FF4 bake did not run");
      check(contains(ff4Bake.report.diagnostics, "ADSR -> GAIN"),
            "the FF6 -> FF4 bake does not NAME the ADSR -> GAIN direction:\n" +
                join(ff4Bake.report.diagnostics));
      check(ff4Bake.report.adsrEventsBaked > 0,
            "the FF6 -> FF4 bake folded no ADSR field event into the bank's GAIN envelopes");
      std::printf("ff6 -> ff4: %d ADSR field event(s) folded into GAIN, %d release kept (ADSR -> GAIN)\n",
                  ff4Bake.report.adsrEventsBaked, ff4Bake.report.adsrReleaseKept);
    }
  }

  if (failures != 0) {
    std::printf("gain to adsr: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
  }
  std::printf("gain to adsr: PASS - %d check(s): FF4's GAIN-derived envelope travels into V3/V4 ADSR commands "
              "(verified against the source bank, with a mutation control), the exported files re-import with "
              "them, and both directions are named in the report\n",
              checks);
  return 0;
}
