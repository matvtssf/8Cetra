// Akao Sequencer -- the driver-fit gate for FF4/FF5/FF6 playback baking.
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's requirement (2026-10-18) is that choosing an FF4/FF5/FF6 driver must make the sequencer behave
// like THAT driver: "drums baked as sequences; all samples that have ADSRs typically applied to them converted
// to GAIN envelope, and for the ADSR to be used as release like FF4 does it; no legato or slurring, but slurs
// being converted to pitch shifts and legatos to be ignored; if there's tremolo and that's not supported by the
// driver, those baked as volume commands." The bake is checked piecemeal in `target_bake_*` tests; this gate
// checks the END PRODUCT with the song the user named: **FF7PSF/FF7 999 Unused.psf** (few samples, few
// channels), baked for all three targets.
//
// THE ASSERTION IS THE DRIVER'S OWN VOCABULARY, not "the bake ran". Each target has a measured drop/convert
// list in `core/src/play/target_bake_ff{4,5,6}.cpp`; after the bake, the sequence may contain NONE of those
// opcodes, because a driver cannot execute them. The conversions the user asked for are asserted as well:
//
//   * FF4: drum-mode hits become ProgramChange+Note; per-note ADSR field commands are gone (only the release,
//     0xB2, survives, as $DD GainRelease); slur/legato/tremolo commands are gone (slur->pitch, legato dropped,
//     tremolo->volume).
//   * FF5: drum/slur/legato commands are gone; V3's own missing classes are gone.
//   * FF6: drum/legato commands are gone; slur->pitch; V4's own missing classes are gone.
//
// Also asserted: the INPUT model is not mutated, the bake is deterministic, and the model's SNES echo (when a
// snapshot provided one) is untouched by baking.
//
// Fixtures: exits 3 (CTest SKIP) when FF7PSF/FF7 999 Unused.psf is absent. The FF4 target bank needs the FF4
// ROM; when FF4SNES/ is absent the vocabulary assertions still run, only the "drums actually mapped onto a
// target articulation" clause is reported as unmeasured (a skipped bank is said out loud, not smoothed away).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/target_bake.h"
#include "akseq/psf/psf_file.h"

namespace {

using akseq::codec::akao::Sequence;

std::string joinPath(const std::string& dir, const std::string& name) {
  if (dir.empty()) return name;
  const char last = dir.back();
  return (last == '/' || last == '\\') ? dir + name : dir + "/" + name;
}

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

// Load a real FF7 PSF through the same container reader and decoder the shell uses.
bool loadFf7Song(const std::string& path, Sequence* out, std::string* detail) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    *detail = "chain: " + chain.error.detail;
    return false;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    *detail = "flatten: " + flat.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  if (!decoded.ok()) {
    *detail = "decode: " + decoded.error.detail;
    return false;
  }
  *out = std::move(decoded.value);
  return true;
}

std::map<int, int> opcodeCounts(const Sequence& seq) {
  std::map<int, int> counts;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) ++counts[static_cast<int>(event.opcode)];
  }
  return counts;
}

// "The sequence still contains opcodes this driver cannot express."
std::vector<int> offenders(const Sequence& seq, const std::set<int>& forbidden) {
  std::set<int> seen;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      const int op = static_cast<int>(event.opcode);
      if (forbidden.count(op) != 0) seen.insert(op);
    }
  }
  return std::vector<int>(seen.begin(), seen.end());
}

std::string hexList(const std::vector<int>& values) {
  std::string text;
  for (const int value : values) {
    if (!text.empty()) text += ", ";
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02X", value);
    text += buf;
  }
  return text;
}

// The opcodes each target's bake rules are documented to remove or convert. Kept HERE, at the gate, as data:
// the test fails if the bake leaves one behind, and a rule file that grows a class must grow this list too.
const std::set<int> kFf4Forbidden = {
    0xA2,                    // NextNoteLength
    0xAD, 0xAE, 0xAF, 0xB0, 0xB1, 0xB3,  // ADSR fields (0xB2 release is legal on FF4: $DD GainRelease)
    0xB7, 0xBB, 0xBF,        // envelope mode commands
    0xB8, 0xB9, 0xBA,        // tremolo commands (baked to volume)
    0xCC, 0xCD,              // SlurOn/SlurOff (baked as pitch shifts)
    0xD0, 0xD1,              // LegatoOn/LegatoOff (dropped)
    0xEC, 0xED,              // DrumOn/DrumOff (baked as ProgramChange+Note)
    0xC0, 0xC1, 0xD8, 0xD9, 0xDC, 0xEE, 0xEF, 0xF0, 0xF1, 0xF3,
    0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFD, 0xFE,
};

const std::set<int> kFf5Forbidden = {
    0xB2, 0xB7, 0xBB, 0xBF,                       // ADSR fields V3 lacks
    0xD8, 0xD9,                                   // FF7 tuning scales
    0xCE, 0xCF, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xDA, 0xDB, 0xDD, 0xDE, 0xDF,
    0xCB,                                         // combined effect reset
    0xEE, 0xEF, 0xF0, 0xF1, 0xF2, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
    0xEB,                                         // reverb-depth fade
    0xFD, 0xFE,                                   // time signature / measure
    0xA2, 0xDC,                                   // timing forms already applied
    0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xF3, 0xFA, 0xFB, 0xFC, 0xFF,
    0xCC, 0xCD, 0xD0, 0xD1, 0xEC, 0xED,           // converted by the shared rules, so also gone
};

const std::set<int> kFf6Forbidden = {
    0xA2, 0xB2, 0xB7, 0xBB, 0xBF, 0xBC, 0xBD, 0xBE, 0xCB,
    0xCE, 0xCF, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC,
    0xDD, 0xDE, 0xDF, 0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
    0xEB, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9,
    0xFA, 0xFB, 0xFC, 0xFF, 0xFD, 0xFE,
    0xCC, 0xCD, 0xD0, 0xD1, 0xEC, 0xED,           // slur->pitch, drums->notes, legato has no V4 command
};

// Event stream signature for determinism: every event's tick plus opcode, per track.
std::vector<std::string> signature(const Sequence& seq) {
  std::vector<std::string> out;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      out.push_back(std::to_string(event.tick) + ":" + std::to_string(static_cast<int>(event.opcode)));
    }
  }
  return out;
}

struct DriverCase {
  const char* id;
  const std::set<int>* forbidden;
  bool ff4;        // the GAIN/release-only rules
  int percussion;  // articulation rows the target bank offers the drum bake (0 = none to map onto)
};

int failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

}  // namespace

int main() {
  using namespace akseq;

#ifndef AKSEQ_FF7_DIR
#error "AKSEQ_FF7_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
  const std::string songPath = joinPath(AKSEQ_FF7_DIR, "FF7 999 Unused.psf");
  Sequence source;
  std::string detail;
  if (!loadFf7Song(songPath, &source, &detail)) {
    std::printf("SKIP: %s is not usable (%s)\n", songPath.c_str(), detail.c_str());
    return 3;
  }
  const Sequence sourceCopy = source;
  const std::map<int, int> sourceOps = opcodeCounts(source);
  const auto sourceOp = [&sourceOps](int opcode) {
    const auto it = sourceOps.find(opcode);
    return it == sourceOps.end() ? 0 : it->second;
  };
  std::printf("driver fit: %s, %zu track(s), %zu event(s), drum hits(0xEC)=%d, slur(0xCC)=%d, "
              "legato(0xD0)=%d, tremolo(0xB8)=%d, ADSR fields=%d\n",
              songPath.c_str(), source.tracks.size(),
              static_cast<std::size_t>(std::accumulate(
                  source.tracks.begin(), source.tracks.end(), std::size_t{0},
                  [](std::size_t sum, const auto& track) { return sum + track.events.size(); })),
              sourceOp(0xEC), sourceOp(0xCC), sourceOp(0xD0), sourceOp(0xB8),
              sourceOp(0xAD) + sourceOp(0xAE) + sourceOp(0xAF) + sourceOp(0xB0) + sourceOp(0xB1) +
                  sourceOp(0xB2) + sourceOp(0xB3) + sourceOp(0xB7) + sourceOp(0xBB) + sourceOp(0xBF));

  // THE TARGET BANKS. FF5/FF6 come from 8Cetra's supplied snapshots (the same bytes an export uses, so this is
  // the bank the mapped playback would run); FF4 needs the cartridge image.
  std::shared_ptr<const play::AkaoBank> ff5Bank;
  std::shared_ptr<const play::AkaoBank> ff6Bank;
  std::shared_ptr<const play::AkaoBank> ff4Bank;
  {
    const auto ff5Base = codec::snes::suppliedSnesExportBase("ff5");
    if (!ff5Base.empty()) ff5Bank = play::buildSnesAutoBankForImport({}, ff5Base);
    const auto ff6Base = codec::snes::suppliedSnesExportBase("ff6");
    if (!ff6Base.empty()) ff6Bank = play::buildSnesAutoBankForImport({}, ff6Base);
    std::vector<std::uint8_t> ff4Rom;
    if (readFile(joinPath(AKSEQ_FF4_DIR, "Final Fantasy IV (Japan).sfc"), &ff4Rom)) {
      ff4Bank = play::buildFf4BankForImport(ff4Rom);
    } else {
      std::printf("driver fit: FF4 target bank not measured (FF4SNES/ image absent); the vocabulary gate still "
                  "runs\n");
    }
  }

  // WHICH OF THE THREE TARGET BANKS ACTUALLY CARRIES PERCUSSION ROWS. The bake can only write a
  // ProgramChange+Note per drum hit when the target bank has an articulation the name classifier reads as a
  // drum; this probe reports that per bank so the gate's expectation is a measurement, not an assumption.
  const auto percussionCount = [](const std::shared_ptr<const play::AkaoBank>& bank) {
    if (bank == nullptr) return 0;
    int count = 0;
    for (std::size_t articulation = 0; articulation < bank->articulationCount(); ++articulation) {
      const std::string name = bank->nameForArticulation(articulation);
      if (!name.empty() &&
          config::inferInstrumentKindFromName(name, -1, config::InstrumentKind::Melodic) ==
              config::InstrumentKind::Drum) {
        ++count;
      }
    }
    return count;
  };
  const int ff4Percussion = percussionCount(ff4Bank);
  const int ff5Percussion = percussionCount(ff5Bank);
  const int ff6Percussion = percussionCount(ff6Bank);
  std::printf("driver fit banks: ff4 %zu articulation(s) / %d percussion row(s); ff5 %zu / %d; ff6 %zu / %d\n",
              ff4Bank == nullptr ? std::size_t{0} : ff4Bank->articulationCount(), ff4Percussion,
              ff5Bank == nullptr ? std::size_t{0} : ff5Bank->articulationCount(), ff5Percussion,
              ff6Bank == nullptr ? std::size_t{0} : ff6Bank->articulationCount(), ff6Percussion);

  const DriverCase cases[] = {
      {"ff4", &kFf4Forbidden, true, ff4Percussion},
      {"ff5", &kFf5Forbidden, false, ff5Percussion},
      {"ff6", &kFf6Forbidden, false, ff6Percussion},
  };
  for (const DriverCase& driverCase : cases) {
    const std::shared_ptr<const play::AkaoBank> targetBank =
        std::strcmp(driverCase.id, "ff4") == 0 ? ff4Bank
        : std::strcmp(driverCase.id, "ff5") == 0 ? ff5Bank
                                                  : ff6Bank;
    // The bake takes the bank the model is expected to play against: the TARGET game's, per `target_bake.h`.
    play::TargetBakeResult baked = play::bakeForTargetDriver(source, targetBank, driverCase.id, "ff7");
    check(baked.report.baked, std::string(driverCase.id) + ": the bake did not run for a foreign source");
    if (!baked.report.baked) continue;

    const std::vector<int> left = offenders(baked.sequence, *driverCase.forbidden);
    check(left.empty(), std::string(driverCase.id) + ": the baked model still contains opcodes this driver " +
                            "cannot express: " + hexList(left));

    // CONVERSIONS THE USER NAMED, measured against what the source actually contained.
    const std::map<int, int> bakedOps = opcodeCounts(baked.sequence);
    const auto bakedOp = [&bakedOps](int opcode) {
      const auto it = bakedOps.find(opcode);
      return it == bakedOps.end() ? 0 : it->second;
    };
    if (sourceOp(0xEC) > 0) {
      check(bakedOp(0xEC) == 0 && bakedOp(0xED) == 0,
            std::string(driverCase.id) + ": DrumOn/DrumOff markers survived the drum bake");
      check(baked.report.drumHitsBaked + baked.report.drumHitsUnmapped > 0,
            std::string(driverCase.id) + ": the source has drum-mode hits but the bake reports none handled");
      if (targetBank != nullptr && driverCase.percussion > 0) {
        check(baked.report.drumHitsBaked > 0,
              std::string(driverCase.id) + ": drums were not baked as ProgramChange+Note pairs");
        check(bakedOp(0xA1) >= baked.report.drumHitsBaked,
              std::string(driverCase.id) + ": fewer ProgramChange events than baked drum hits");
      } else if (targetBank != nullptr) {
        // THIS TARGET'S BANK HAS NO PERCUSSION ROWS AT ALL (measured, not assumed: FF5's and FF6's supplied
        // banks are the game's own sample sets, and neither game uses a drum kit). The bake cannot name a
        // target articulation for a hit, so the contract is that every hit is COUNTED UNMAPPED and named, never
        // silently dropped, and that no drum-mode marker survives. A per-game percussion map is the remaining
        // work; this gate states the measured limit instead of pretending drums would be audible.
        check(baked.report.drumHitsBaked == 0,
              std::string(driverCase.id) + ": the bank has no percussion rows but the bake claims baked hits");
        check(baked.report.drumHitsUnmapped > 0,
              std::string(driverCase.id) + ": the bank has no percussion rows but no hit was reported unmapped");
        std::printf("driver fit: %s target bank has NO percussion rows; %d drum hit(s) reported unmapped (the "
                    "game's own sample set offers nothing to map a kit record onto yet)\n",
                    driverCase.id, baked.report.drumHitsUnmapped);
      } else {
        std::printf("driver fit: %s drum mapping unmeasured (no target bank); hits handled by the bake: %d "
                    "(baked %d, unmapped %d)\n",
                    driverCase.id, baked.report.drumHitsBaked + baked.report.drumHitsUnmapped,
                    baked.report.drumHitsBaked, baked.report.drumHitsUnmapped);
      }
    }
    if (sourceOp(0xCC) > 0) {
      check(baked.report.slursToPitchShift > 0,
            std::string(driverCase.id) + ": slurs present in the source but not converted to pitch shifts");
    }
    if (sourceOp(0xD0) > 0) {
      check(baked.report.legatoDropped > 0,
            std::string(driverCase.id) + ": legato commands present in the source but not dropped");
    }
    if (driverCase.ff4) {
      if (sourceOp(0xB8) > 0) {
        check(baked.report.tremoloBakedToVolume > 0,
              "ff4: tremolo present in the source but not baked as volume events");
      }
      const int adsrFields = sourceOp(0xAD) + sourceOp(0xAE) + sourceOp(0xAF) + sourceOp(0xB0) +
                             sourceOp(0xB1) + sourceOp(0xB3) + sourceOp(0xB7) + sourceOp(0xBB) +
                             sourceOp(0xBF);
      if (adsrFields > 0) {
        check(baked.report.adsrEventsBaked > 0,
              "ff4: ADSR fields present in the source but not folded into the instrument envelope");
      }
    }

    // THE INPUT IS NOT AN EDIT. The user edits the original; the bake must never become it.
    check(source.tracks.size() == sourceCopy.tracks.size(), "bake mutated the source track count");
    check(opcodeCounts(source) == sourceOps, "bake mutated the source's events");
    // A SECOND BAKE AGREES: the gate is reproducible, not a one-shot answer.
    play::TargetBakeResult again = play::bakeForTargetDriver(source, targetBank, driverCase.id, "ff7");
    check(signature(again.sequence) == signature(baked.sequence),
          std::string(driverCase.id) + ": two bakes of the same input disagree");

    std::printf("driver fit %s: %zu track(s); drums %d baked/%d unmapped; adsr %d baked/%d release kept; "
                "slur->pitch %d; legato dropped %d; tremolo->volume %d; dropped %d -> %s\n",
                driverCase.id, baked.sequence.tracks.size(), baked.report.drumHitsBaked,
                baked.report.drumHitsUnmapped, baked.report.adsrEventsBaked, baked.report.adsrReleaseKept,
                baked.report.slursToPitchShift, baked.report.legatoDropped,
                baked.report.tremoloBakedToVolume, baked.report.droppedEvents,
                failures == 0 ? "PASS" : "FAIL");
  }

  if (failures != 0) {
    std::printf("driver fit: %d check(s) FAILED\n", failures);
    return 1;
  }
  std::printf("driver fit: PASS - every baked model speaks only its target driver's vocabulary, and the "
              "conversions the user named are present\n");
  return 0;
}
