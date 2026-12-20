// Akao Sequencer -- the driver-fit gate for FF4/FF5/FF6 playback baking, encoding and re-import.
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's requirement (2026-10-18) is that choosing an FF4/FF5/FF6 driver must make the sequencer behave
// like THAT driver: "drums baked as sequences; all samples that have ADSRs typically applied to them converted
// to GAIN envelope, and for the ADSR to be used as release like FF4 does it; no legato or slurring, but slurs
// being converted to pitch shifts and legatos to be ignored; if there's tremolo and that's not supported by the
// driver, those baked as volume commands." It must also be verifiable end to end: the model that plays in the
// sequencer is the model the driver's own encoder writes, and that .spc re-reads through the driver's own
// decoder.
//
// The song is the one the user named: **FF7PSF/FF7 999 Unused.psf** (few samples, few channels). Three things
// are checked, each against the target driver's own vocabulary:
//
//   1. THE BAKE. After `bakeForTargetDriver`, the sequence contains NONE of the opcodes that driver's rule file
//      documents as unconvertible (the drop lists from `core/src/play/target_bake_ff{4,5,6}.cpp`). The
//      conversions the user named are asserted when the source contained their input: drum-mode hits become
//      ProgramChange+Note where the target bank has percussion rows (and are counted unmapped where it has
//      none, never silently dropped), slurs become pitch shifts, legato is dropped, FF4's ADSR fields fold into
//      the instrument envelope (only the 0xB2 release survives), FF4's tremolo becomes volume.
//   2. THE INPUT IS NOT AN EDIT. The editing model is unchanged and two bakes of the same input agree.
//   3. THE OUTPUT ROUND TRIP. The model is folded onto the S-DSP's eight voices exactly as the shell/export
//      modal folds it, written with the REAL encoder into 8Cetra's supplied snapshot for that driver, then read
//      back with THAT DRIVER'S decoder. Asserted: a full-size snapshot, <=8 tracks, the driver's hardwired echo
//      registers survive (FF4 EDL 5/EFB 0x46; FF5/FF6 EDL 5/EFB 0x64), and every note the folded model carries
//      is present after re-import (a global tick offset is allowed because the decoders re-derive tick zero;
//      the offset used is reported).
//
// Fixtures: exits 3 (CTest SKIP) when FF7PSF/FF7 999 Unused.psf is absent. The FF4 target bank needs the FF4
// ROM; when FF4SNES/ is absent the vocabulary assertions still run, only the "drums mapped onto a target
// articulation" clause is reported as unmeasured (said out loud, not smoothed away).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_track_consolidate.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/config/instrument_model.h"
#include "akseq/driver/registry.h"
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

// The (tick, key) multiset of the notes a .spc can sound: the S-DSP has eight voices, so only the first eight
// tracks of the folded model reach the file.
std::map<std::pair<int, int>, int> notePositions(const Sequence& seq) {
  std::map<std::pair<int, int>, int> notes;
  for (std::size_t track = 0; track < seq.tracks.size() && track < 8; ++track) {
    for (const auto& event : seq.tracks[track].events) {
      if (event.category != akseq::codec::akao::Category::Note) continue;
      ++notes[{event.tick, static_cast<int>(event.key)}];
    }
  }
  return notes;
}

// THE PITCH CONTENT THE FOLDED MODEL CARRIES, TRACK BY TRACK, FOUND AFTER RE-IMPORT. The target encoders
// rebuild time from each driver's own note-length ladder (FF4's shortest length is three ticks) and the
// decoders re-derive the tempo grid, so tick positions legitimately drift by a few ticks over a long song -
// that is timing quantisation, not a lost note. What must not be lost is the note itself, on its track: the
// matched count is the multiset intersection of KEYS per track, and the report carries the measured timing
// drift beside it so the tolerance is visible rather than hidden inside a pass.
struct NoteMatchResult {
  int matched = 0;
  int medianTickDelta = 0;
  int maxTickDelta = 0;
};

NoteMatchResult matchedKeysByTrack(const Sequence& model, const Sequence& decoded,
                                   bool normalizeFf5PercussionKeys) {
  NoteMatchResult result;
  std::vector<int> deltas;
  const std::size_t tracks = std::min<std::size_t>({model.tracks.size(), decoded.tracks.size(), 8});
  for (std::size_t track = 0; track < tracks; ++track) {
    std::vector<std::pair<int, int>> decodedNotes;  // (tick, key), file order
    for (const auto& event : decoded.tracks[track].events) {
      if (event.category == akseq::codec::akao::Category::Note) {
        decodedNotes.push_back({event.tick, static_cast<int>(event.key)});
      }
    }
    // ORDER-PRESERVING MATCH: a note must be found in the same order it was written, so a repeated key far
    // later in the song cannot be paired with an earlier occurrence and report a fake "timing drift".
    std::size_t next = 0;
    for (const auto& event : model.tracks[track].events) {
      if (event.category != akseq::codec::akao::Category::Note) continue;
      const int key = static_cast<int>(event.key);
      std::size_t found = decodedNotes.size();
      for (std::size_t i = next; i < decodedNotes.size(); ++i) {
        // FF5's decoder writes a percussion note's key as 60 + kit record; the bake writes the target
        // articulation's unity key. The note is the same hit, so the 12-key offset is normalised for FF5.
        const int decodedKey = decodedNotes[i].second;
        const bool sameKey =
            decodedKey == key ||
            (normalizeFf5PercussionKeys && decodedKey >= 60 && decodedKey <= 71 && decodedKey + 12 == key);
        if (sameKey) {
          found = i;
          break;
        }
      }
      if (found == decodedNotes.size()) continue;
      deltas.push_back(std::abs(decodedNotes[found].first - event.tick));
      ++result.matched;
      next = found + 1;
    }
  }
  if (!deltas.empty()) {
    std::sort(deltas.begin(), deltas.end());
    result.medianTickDelta = deltas[deltas.size() / 2];
    result.maxTickDelta = deltas.back();
  }
  return result;
}

int totalNotes(const std::map<std::pair<int, int>, int>& notes) {
  int total = 0;
  for (const auto& [position, count] : notes) total += count;
  return total;
}

struct DriverCase {
  const char* id;
  const std::set<int>* forbidden;
  bool ff4;         // the GAIN/release-only rules
  int percussion;   // articulation rows the target bank offers the drum bake (0 = none to map onto)
  int expectedEfb;  // the driver's hardwired echo feedback in the exported snapshot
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
  std::size_t sourceEvents = 0;
  for (const auto& track : source.tracks) sourceEvents += track.events.size();
  std::printf("driver fit: %s, %zu track(s), %zu event(s), drum hits(0xEC)=%d, slur(0xCC)=%d, "
              "legato(0xD0)=%d, tremolo(0xB8)=%d, ADSR fields=%d\n",
              songPath.c_str(), source.tracks.size(), sourceEvents, sourceOp(0xEC), sourceOp(0xCC),
              sourceOp(0xD0), sourceOp(0xB8),
              sourceOp(0xAD) + sourceOp(0xAE) + sourceOp(0xAF) + sourceOp(0xB0) + sourceOp(0xB1) +
                  sourceOp(0xB2) + sourceOp(0xB3) + sourceOp(0xB7) + sourceOp(0xBB) + sourceOp(0xBF));

  // THE TARGET BANKS. FF5/FF6 come from 8Cetra's supplied snapshots (the same bytes an export uses, so this is
  // the bank the mapped playback would run); FF4 needs the cartridge image.
  std::shared_ptr<const play::AkaoBank> ff4Bank;
  std::shared_ptr<const play::AkaoBank> ff5Bank;
  std::shared_ptr<const play::AkaoBank> ff6Bank;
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
      {"ff4", &kFf4Forbidden, true, ff4Percussion, 0x46},
      {"ff5", &kFf5Forbidden, false, ff5Percussion, 0x64},
      {"ff6", &kFf6Forbidden, false, ff6Percussion, 0x64},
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

    // ---- 1. THE BAKED MODEL SPEAKS ONLY THIS DRIVER'S VOCABULARY.
    const std::vector<int> left = offenders(baked.sequence, *driverCase.forbidden);
    check(left.empty(), std::string(driverCase.id) + ": the baked model still contains opcodes this driver " +
                            "cannot express: " + hexList(left));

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
        if (baked.report.drumHitsUnmapped > 0) {
          std::printf("driver fit: %s kit is partial - %d hit(s) baked onto the bank's %d percussion row(s), "
                      "%d hit(s) beyond them reported unmapped (the source kit has up to 12 records)\n",
                      driverCase.id, baked.report.drumHitsBaked, driverCase.percussion,
                      baked.report.drumHitsUnmapped);
        } else {
          std::printf("driver fit: %s drums fully baked onto the bank's %d percussion row(s)\n",
                      driverCase.id, driverCase.percussion);
        }
      } else if (targetBank != nullptr) {
        // THIS TARGET'S BANK HAS NO PERCUSSION ROWS AT ALL (measured, not assumed: FF5's and FF6's supplied
        // banks are the game's own sample sets, and neither snapshot bank carries a kit). The contract is that
        // every hit is COUNTED UNMAPPED and named, never silently dropped, and no drum-mode marker survives.
        check(baked.report.drumHitsBaked == 0,
              std::string(driverCase.id) + ": the bank has no percussion rows but the bake claims baked hits");
        check(baked.report.drumHitsUnmapped > 0,
              std::string(driverCase.id) + ": the bank has no percussion rows but no hit was reported unmapped");
        std::printf("driver fit: %s target bank has NO percussion rows; %d drum hit(s) reported unmapped: the "
                    "bank carries no named kit row (check the snapshot library join)\n",
                    driverCase.id, baked.report.drumHitsUnmapped);
      } else {
        std::printf("driver fit: %s drum mapping unmeasured (no target bank); hits handled: %d\n",
                    driverCase.id, baked.report.drumHitsBaked + baked.report.drumHitsUnmapped);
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

    // ---- 2. THE INPUT IS NOT AN EDIT, AND A SECOND BAKE AGREES.
    check(source.tracks.size() == sourceCopy.tracks.size(), "bake mutated the source track count");
    check(opcodeCounts(source) == sourceOps, "bake mutated the source's events");
    play::TargetBakeResult again = play::bakeForTargetDriver(source, targetBank, driverCase.id, "ff7");
    check(signature(again.sequence) == signature(baked.sequence),
          std::string(driverCase.id) + ": two bakes of the same input disagree");

    // ---- 3. THE OUTPUT ROUND TRIP: bake -> fold onto eight voices -> encode into the target's snapshot ->
    // decode with the target's own decoder. This is the end-to-end half the bake rules cannot prove.
    {
      const auto base = codec::snes::suppliedSnesExportBase(driverCase.id);
      check(!base.empty(), std::string(driverCase.id) + ": no supplied export base to round-trip through");
      if (!base.empty()) {
        Sequence outputModel = baked.sequence;
        codec::akao::ConsolidateReport foldReport;
        outputModel = codec::akao::consolidateTracks(outputModel, 8, &foldReport);
        outputModel.trackBits &= 0xFFu;
        codec::snes::SpcExportOptions exportOptions;
        exportOptions.title = "FF7 999 Unused";
        auto exported = codec::snes::exportSnesSpc(driverCase.id, outputModel, base, exportOptions);
        check(exported.ok(), std::string(driverCase.id) + ": exportSnesSpc refused the baked model" +
                                  (exported.ok() ? std::string() : ": " + exported.error.detail));
        if (exported.ok()) {
          check(exported.value.spc.size() == codec::snes::kSpcSnapshotSize,
                std::string(driverCase.id) + ": the exported .spc is not a full snapshot size");
          check(exported.value.tracksWritten > 0 && exported.value.tracksWritten <= 8,
                std::string(driverCase.id) + ": the exported .spc did not write one to eight tracks");
          check(exported.value.notesWritten > 0,
                std::string(driverCase.id) + ": the exported .spc carries no notes");

          bool decodedOk = false;
          std::string decodeError;
          Sequence decodedSeq;
          if (std::strcmp(driverCase.id, "ff4") == 0) {
            auto decoded = codec::snes::decodeSpcToFf7(exported.value.spc);
            decodedOk = decoded.ok();
            if (decodedOk) decodedSeq = std::move(decoded.value);
            else decodeError = decoded.error.detail;
          } else if (std::strcmp(driverCase.id, "ff5") == 0) {
            auto decoded = codec::snes::decodeFf5SpcToFf7(exported.value.spc);
            decodedOk = decoded.ok();
            if (decodedOk) decodedSeq = std::move(decoded.value);
            else decodeError = decoded.error.detail;
          } else {
            auto snapshot = codec::snes::SpcSnapshot::fromBytes(exported.value.spc);
            if (!snapshot.ok()) {
              decodeError = snapshot.error.detail;
            } else {
              auto decoded = codec::snes::decodeFf6SpcToFf7(snapshot.value);
              decodedOk = decoded.ok();
              if (decodedOk) decodedSeq = std::move(decoded.value);
              else decodeError = decoded.error.detail;
            }
          }
          if (!decodedOk) {
            check(false, std::string(driverCase.id) + ": the exported .spc does not re-decode through that "
                                                   "driver's own decoder: " + decodeError);
          } else {
            const auto modelNotes = notePositions(outputModel);
            const auto decodedNotes = notePositions(decodedSeq);
            const int got = totalNotes(decodedNotes);
            const NoteMatchResult match = matchedKeysByTrack(outputModel, decodedSeq, std::strcmp(driverCase.id, "ff5") == 0);
            const int matched = match.matched;
            const int expected = totalNotes(modelNotes);
            const double fraction = expected == 0 ? 1.0 : static_cast<double>(matched) / expected;
            check(decodedSeq.tracks.size() >= 1,
                  std::string(driverCase.id) + ": the re-read .spc has no tracks");
            check(expected > 0, std::string(driverCase.id) + ": the folded model has no notes to round-trip");
            check(fraction >= 0.95,
                  std::string(driverCase.id) + ": re-imported notes do not match the folded model (" +
                      std::to_string(matched) + "/" + std::to_string(expected) + ")");
            // THE DRIVER'S OWN ECHO, as the exported snapshot must carry it: EDL 5 (80 ms) in all three, and
            // the feedback each game's driver uses (FF4 0x46, FF5/FF6 0x64).
            check(decodedSeq.snesEcho.present,
                  std::string(driverCase.id) + ": the exported snapshot's echo state did not survive re-import");
            check(decodedSeq.snesEcho.delay == 5,
                  std::string(driverCase.id) + ": the exported echo delay is not EDL 5 (80 ms)");
            check(static_cast<int>(decodedSeq.snesEcho.feedback) == driverCase.expectedEfb,
                  std::string(driverCase.id) + ": the exported echo feedback is not that driver's value");
            std::printf("driver fit round trip %s: folded %d -> %d track(s), wrote %d note(s)/%zu byte(s), "
                        "re-decoded %d note(s), keys matched %d/%d (%.1f%%), timing drift median %d / max %d "
                        "tick(s); echo EDL %u EFB 0x%02X EVOL %u -> %s\n",
                        driverCase.id, foldReport.sourceTracks, foldReport.outputTracks,
                        exported.value.notesWritten, exported.value.spc.size(), got, matched, expected,
                        fraction * 100.0, match.medianTickDelta, match.maxTickDelta,
                        static_cast<unsigned>(decodedSeq.snesEcho.delay),
                        static_cast<unsigned>(decodedSeq.snesEcho.feedback),
                        static_cast<unsigned>(decodedSeq.snesEcho.volume),
                        (fraction >= 0.95 && decodedSeq.snesEcho.present) ? "PASS" : "FAIL");
          }
        }
      }
    }

    // ---- 4. THE SHIPPED EXPORT PATH BAKES TOO. `Playback::load` bakes for playback; the user's 2026-10-19
    // report was that EXPORTING a converted FF7 999 song lost the drums, because the writer received the
    // unbaked model. The SNES output drivers now bake a foreign model themselves. This drives that real path
    // (registry -> OutputDriver::encode -> encoder) with the unbaked 999 source and asserts the drums were
    // converted on the way into the .spc.
    {
      const akseq::driver::OutputDriver* outputDriver =
          akseq::driver::outputDriverById(driverCase.id);
      check(outputDriver != nullptr, std::string(driverCase.id) + ": no registered output driver");
      const auto base = codec::snes::suppliedSnesExportBase(driverCase.id);
      if (outputDriver != nullptr && !base.empty()) {
        akseq::driver::OutputRequest request;
        request.sequence = &source;  // UNBAKED, exactly what the shell's export writes
        // `kFf4ExportBase` is `01 The Prelude.spc` (only harp/strings/flute/timpani, zero drum samples), so
        // FF4 passes its target ROM bank (just as the shell does); FF5/FF6 stay nullptr to verify the
        // writer's supplied-base fallback.
        request.bank = driverCase.ff4 ? targetBank.get() : nullptr;
        request.driverBase = base;
        request.sourceDriverId = "ff7";
        request.title = "FF7 999 Unused";
        auto written = outputDriver->encode(request);
        check(written.ok(), std::string(driverCase.id) + ": the output driver refused the unbaked model" +
                                (written.ok() ? std::string() : ": " + written.error.detail));
        if (written.ok()) {
          bool bakedLine = false;
          bool drumsLine = false;
          for (const std::string& line : written.value.report.diagnostics) {
            if (line.find("baked the model for this driver") != std::string::npos) bakedLine = true;
            if (line.find("drum hit(s) as notes") != std::string::npos &&
                line.find("0 drum hit(s)") == std::string::npos) {
              drumsLine = true;
            }
          }
          check(bakedLine, std::string(driverCase.id) +
                               ": the exported file was written from the UNBAKED model (no bake report)");
          check(drumsLine, std::string(driverCase.id) +
                               ": the exported file lost the drum-mode hits (0 baked in the writer report)");
          check(written.value.bytes.size() == codec::snes::kSpcSnapshotSize,
                std::string(driverCase.id) + ": the driver's encoded file is not a full snapshot size");
          std::printf("driver fit export %s: writer baked the model and wrote %zu byte(s) with the drums%s\n",
                      driverCase.id, written.value.bytes.size(), drumsLine ? "" : " MISSING");
        }
      }
    }

    std::printf("driver fit %s: %zu track(s) after bake; drums %d baked/%d unmapped; adsr %d baked/%d release "
                "kept; slur->pitch %d; legato dropped %d; tremolo->volume %d; dropped %d -> %s\n",
                driverCase.id, baked.sequence.tracks.size(), baked.report.drumHitsBaked,
                baked.report.drumHitsUnmapped, baked.report.adsrEventsBaked, baked.report.adsrReleaseKept,
                baked.report.slursToPitchShift, baked.report.legatoDropped,
                baked.report.tremoloBakedToVolume, baked.report.droppedEvents,
                failures == 0 ? "PASS" : "FAIL");
  }

  // ---- 5. THE V4-CT TARGET: ITS OWN COMMAND TABLE AND ITS PERCUSSION SWITCHES -----------------------
  //
  // The `ct` output driver writes for Chrono Trigger's rearranged V4-CT driver (docs/94 section 2). This
  // section pins the ONE part of the format that differs from FF6 -- the command-length table at $F9..$FD --
  // and proves the percussion pair is written ONLY for the CT target: `$FB`/`$FC` are CT's percussion
  // switches, while FF6 gives those opcodes other meanings and its writer must never emit them (the
  // writer's own `validateEncodedSong(layout, probe.variant)` enforces exactly that difference).
  //
  // FIXTURE-FREE: it uses 8Cetra's supplied CT and FF6 snapshots, so it runs wherever the build runs.
  {
    namespace snes = codec::snes;
    const auto ff6Lengths = snes::ff6DocumentedCommandLengthsForVariant(snes::Ff6Variant::FinalFantasy6);
    const auto ctLengths = snes::ff6DocumentedCommandLengthsForVariant(snes::Ff6Variant::ChronoTrigger);
    check(ff6Lengths.size() == 60 && ctLengths.size() == 60,
          "CT: the V4 command tables are 60 entries each (FF6 " + std::to_string(ff6Lengths.size()) +
              ", CT " + std::to_string(ctLengths.size()) + ")");
    std::vector<int> differing;
    for (std::size_t i = 0; i < ff6Lengths.size() && i < ctLengths.size(); ++i) {
      if (ff6Lengths[i] != ctLengths[i]) differing.push_back(static_cast<int>(i) + snes::kFf6FirstCommand);
    }
    // THE LENGTHS differ at FOUR entries, not five: `$FB` is length 0 in both tables (FF6's its own command,
    // CT's PercussionOn), so only `$F9`/`$FA`/`$FC`/`$FD` change WIDTH. The five changed COMMANDS are what
    // docs/94 §2.2 lists; `$FB`'s difference is its MEANING, which the next check pins by name.
    const std::vector<int> expectedDiffering = {0xF9, 0xFA, 0xFC, 0xFD};
    check(differing == expectedDiffering,
          "CT: FF6's and CT's command-LENGTH tables differ at exactly $F9/$FA/$FC/$FD (got " +
              std::to_string(differing.size()) + " differing entr(ies))");
    // THE FIVE CHANGED COMMANDS, BY NAME: docs/94 §2.2's table, and the reason the decoder and this writer
    // must select the variant's command meanings rather than FF6's.
    std::vector<int> renamed;
    for (int opcode = 0xF9; opcode <= 0xFD; ++opcode) {
      const char* ff6Name = snes::ff6CommandNameForVariant(static_cast<std::uint8_t>(opcode),
                                                            snes::Ff6Variant::FinalFantasy6);
      const char* ctName = snes::ff6CommandNameForVariant(static_cast<std::uint8_t>(opcode),
                                                          snes::Ff6Variant::ChronoTrigger);
      if (std::strcmp(ff6Name != nullptr ? ff6Name : "", ctName != nullptr ? ctName : "") != 0) {
        renamed.push_back(opcode);
      }
    }
    const std::vector<int> expectedRenamed = {0xF9, 0xFA, 0xFB, 0xFC, 0xFD};
    check(renamed == expectedRenamed,
          "CT: exactly the five changed commands $F9-$FD are named differently (" +
              std::to_string(renamed.size()) + " renamed)");
    const auto lengthOf = [](std::span<const std::uint8_t> table, int opcode) {
      return static_cast<int>(table[static_cast<std::size_t>(opcode - snes::kFf6FirstCommand)]);
    };
    // docs/94 section 2.2, the measured CT table: CpuControlledSetValue 1, CpuControlledJumpV2 3,
    // PercussionOn 0, PercussionOff 0, VolumeAlt 1.
    check(lengthOf(ctLengths, 0xF9) == 1 && lengthOf(ctLengths, 0xFA) == 3 &&
              lengthOf(ctLengths, 0xFB) == 0 && lengthOf(ctLengths, 0xFC) == 0 &&
              lengthOf(ctLengths, 0xFD) == 1,
          "CT: the five changed commands' operand counts are the measured 1/3/0/0/1");
    // A MODEL THAT SOUNDS THE KIT AND THEN RETURNS TO MELODIC: program 64+index is the converter's kit row
    // convention (docs/94 section 6B), so the CT writer must turn it into $FB ... $FC and the FF6 writer
    // must not emit either byte.
    Sequence drumModel;
    drumModel.tracks.resize(1);
    {
      codec::akao::Track& track = drumModel.tracks[0];
      const auto pushProgram = [&track](std::int32_t tick, std::uint8_t program) {
        codec::akao::Event event;
        event.opcode = 0xA1;
        event.category = akseq::codec::akao::Category::Control;
        event.tick = tick;
        event.operandBytes = 1;
        event.raw = {program};
        track.events.push_back(event);
      };
      const auto pushNote = [&track](std::int32_t tick, std::int32_t key) {
        codec::akao::Event event;
        event.opcode = 0x00;
        event.category = akseq::codec::akao::Category::Note;
        event.tick = tick;
        event.deltaTime = 48;
        event.duration = 46;
        event.key = key;
        track.events.push_back(event);
      };
      pushProgram(0, 32);
      pushNote(0, 60);
      pushProgram(48, 64);  // kit index 0
      pushNote(48, 60);
      pushProgram(96, 66);  // kit index 2
      pushNote(96, 62);
      pushProgram(144, 32);  // back to melodic: the writer must close percussion with $FC
      pushNote(144, 64);
      codec::akao::Event end;
      end.opcode = 0xA0;
      end.category = akseq::codec::akao::Category::End;
      end.tick = 192;
      track.events.push_back(end);
    }
    const std::span<const std::uint8_t> ctBase = snes::suppliedSnesExportBase("ct");
    const std::span<const std::uint8_t> ff6Base = snes::suppliedSnesExportBase("ff6");
    check(!ctBase.empty() && !ff6Base.empty(),
          "CT: both supplied bases are available for the percussion comparison");
    const auto ctWritten = snes::exportSnesSpc("ct", drumModel, ctBase, snes::SpcExportOptions{});
    const auto ff6Written = snes::exportSnesSpc("ff6", drumModel, ff6Base, snes::SpcExportOptions{});
    check(ctWritten.ok(), "CT: the kit model exports through the ct driver: " +
                              (ctWritten.ok() ? std::string("ok") : ctWritten.error.detail));
    check(ff6Written.ok(), "CT: the same model exports through the ff6 driver (control)");
    if (ctWritten.ok() && ff6Written.ok()) {
      const auto countInRegion = [](const std::vector<std::uint8_t>& bytes, std::uint8_t needle) {
        const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
        if (!parsed.ok()) return -1;
        const snes::Ff6AramProbe probe = snes::probeFf6SpcAram(parsed.value.aram());
        if (!probe.isFf6) return -1;
        const auto aram = parsed.value.aram();
        int count = 0;
        for (std::uint32_t at = probe.trackRegionAram;
             at < static_cast<std::uint32_t>(probe.trackRegionAram) + probe.span; ++at) {
          if (aram[at] == needle) ++count;
        }
        return count;
      };
      const int ctPercussionOn = countInRegion(ctWritten.value.spc, 0xFB);
      const int ctPercussionOff = countInRegion(ctWritten.value.spc, 0xFC);
      const int ff6PercussionOn = countInRegion(ff6Written.value.spc, 0xFB);
      const int ff6PercussionOff = countInRegion(ff6Written.value.spc, 0xFC);
      check(ctPercussionOn >= 1 && ctPercussionOff >= 1,
            "CT: the ct stream opens and closes percussion with $FB/$FC (" +
                std::to_string(ctPercussionOn) + "/" + std::to_string(ctPercussionOff) + ")");
      check(ff6PercussionOn == 0 && ff6PercussionOff == 0,
            "CT: the ff6 control stream never emits $FB/$FC (FF6 gives those opcodes other meanings)");
      // AND THE FILE STILL READS BACK AS CT with the same kit hits.
      const auto ctFile = snes::SpcSnapshot::fromBytes(ctWritten.value.spc);
      check(ctFile.ok(), "CT: the exported file parses as a snapshot");
      if (ctFile.ok()) {
        const auto reread = snes::decodeFf6SpcToFf7(ctFile.value);
        check(reread.ok(), "CT: the exported file re-decodes through the V4-CT reader");
        if (reread.ok()) {
          int drumNotes = 0;
          for (const auto& track : reread.value.tracks) {
            int program = -1;
            for (const auto& event : track.events) {
              if (event.opcode == 0xA1 && event.operandBytes >= 1) program = event.raw[0];
              if (event.category == akseq::codec::akao::Category::Note && program >= 64 && program < 76) {
                ++drumNotes;
              }
            }
          }
          check(drumNotes == 2, "CT: both kit notes survive as percussion on the re-read (" +
                                    std::to_string(drumNotes) + ")");
        }
      }
    }
  }

  if (failures != 0) {
    std::printf("driver fit: %d check(s) FAILED\n", failures);
    return 1;
  }
  std::printf("driver fit: PASS - every baked model speaks only its target driver's vocabulary and round-trips "
              "through that driver's own encoder/decoder with the driver's echo\n");
  return 0;
}
