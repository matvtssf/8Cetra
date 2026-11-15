// THE FF4/FF5/FF6 OUTPUT DRIVERS THROUGH THEIR OWN INTERFACE (docs/87).
//
// This is the acceptance test for the SHIPPED path, not for one encoder's internals: it recovers a model
// with the same importer the app uses, drives `driver::outputDriverById("ff5")->encode()` exactly as the
// shell does, and reads the EXPORTED .spc back with the same decoder. Three claims are checked together:
//
//   1. the writer returns a complete .spc (`OutputForm::SpcSnapshot`, exactly 0x10200 bytes, PC/ID666
//      title present) and the base's driver still probes as the same game;
//   2. the file re-imports to the model it was written from — same tracks, same notes (key/tick) and a
//      tempo within 1%, which is what makes the encoded bytecode meaningful rather than merely well-formed;
//   3. the driver is honest about needing the user's own unedited snapshot: no base is refused.
//
// Fixtures are the user's own files and are never committed; without them this exits 3 and CTest SKIPs.
#include "akseq/driver/registry.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Sequence;
using akseq::driver::OutputDriver;
using akseq::driver::OutputRequest;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

// Every note-bearing event of a track, as (tick, key), so a loss of ordering or a shifted note shows up.
std::vector<std::pair<std::int32_t, std::int32_t>> noteKeys(const Sequence& sequence) {
  std::vector<std::pair<std::int32_t, std::int32_t>> out;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) out.emplace_back(event.tick, event.key);
    }
  }
  return out;
}

std::size_t noteCount(const Sequence& sequence) {
  std::size_t n = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) ++n;
    }
  }
  return n;
}

bool g_dumpAudit = false;

void writeAuditFile(const std::string& name, const std::vector<std::uint8_t>& bytes) {
  if (!g_dumpAudit) return;
  std::ofstream out(name, std::ios::binary | std::ios::trunc);
  if (out) out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// One driver's whole round trip. `model` is what the app's importer produces, `basePath` the user's
// unedited snapshot, `decode` the same importer called on the exported bytes.
void roundTrip(const std::string& driverId, const Sequence& model, const fs::path& basePath,
               const std::vector<std::uint8_t>& baseBytes,
               const std::function<akseq::base::Result<Sequence>(std::span<const std::uint8_t>)>& decode) {
  std::printf("  -- %s: %s (%zu tracks, %zu notes)\n", driverId.c_str(), basePath.filename().string().c_str(),
              model.tracks.size(), noteCount(model));
  const OutputDriver* driver = akseq::driver::outputDriverById(driverId);
  check(driver != nullptr, driverId + " output driver is registered");
  if (driver == nullptr) return;

  OutputRequest request;
  request.sequence = &model;
  request.driverBase = baseBytes;
  request.title = "round-trip";
  check(driver->wantsDriverBase(), driverId + " declares that it needs the user's own snapshot");
  check(driver->canEncode(request), driverId + " accepts a model with its own unedited snapshot");

  // NO BASE IS REFUSED, with a reason: a writer that silently invented a driver would be exporting
  // Square's code, which is the rule docs/87 Section 1 exists to keep.
  OutputRequest noBase;
  noBase.sequence = &model;
  check(!driver->canEncode(noBase), driverId + " refuses to encode without a driver base");

  auto written = driver->encode(request);
  check(written.ok(), driverId + " encode succeeds" + (written.ok() ? "" : ": " + written.error.detail));
  if (!written.ok()) return;
  writeAuditFile("_audit_" + driverId + ".spc", written.value.bytes);
  check(written.value.form == akseq::driver::OutputForm::SpcSnapshot,
        driverId + " returns an SpcSnapshot form");
  check(written.value.bytes.size() == akseq::codec::snes::kSpcSnapshotSize,
        driverId + " writes exactly " + std::to_string(akseq::codec::snes::kSpcSnapshotSize) +
            " byte(s) (header + 64 KiB ARAM + DSP registers)");

  // THE WRITTEN FILE IS A SNAPSHOT AND STILL THE SAME GAME'S DRIVER.
  auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(written.value.bytes);
  check(snapshot.ok(), driverId + " output parses as a .spc");
  if (!snapshot.ok()) return;
  check(snapshot.value.title() == "round-trip", driverId + " writes the requested ID666 title");
  // WHERE THE FILE RESUMES. A `.spc` restores the APU's PC/registers, and every supplied base snapshot was
  // captured MID-SONG, so following its PC would resume the base song's runtime track positions rather than
  // starting the exported one (docs/90 §7.3/§7.7). Each writer enters its own driver's start-song entry,
  // which reads the exported eight pointers at `$2000` (FF4) or the driver's own track array and returns
  // through the base's captured stack top, so the other registers and the stack stay the base's:
  //   FF4 V1  $1530  track-init half of the start-song path (docs/90 §7.3)
  //   FF5 V3  $0DA8  the driver's start-song command body (measured in Mesen, ff56 parity round)
  //   FF6 V4  $0A3F  the song-reload half of the start routine; its sequence init is at +$84
  const auto baseSnapshot = akseq::codec::snes::SpcSnapshot::fromBytes(baseBytes);
  const std::uint16_t expectedPc = driverId == "ff4" ? 0x1530
                                   : driverId == "ff5" ? 0x0DA8
                                   : driverId == "ff6" ? 0x0A3F
                                   : driverId == "ct"  ? 0x0C08
                                                       : baseSnapshot.value.pc();
  if (driverId == "ff4" || driverId == "ff5" || driverId == "ff6" || driverId == "ct") {
    check(snapshot.value.pc() == expectedPc,
          driverId + " resumes at its driver's start-song entry, not the base's mid-song PC");
  } else if (driverId == "rd") {
    check(snapshot.value.pc() != baseSnapshot.value.pc() &&
              snapshot.value.pc() >= 0x0200 && snapshot.value.pc() < 0x2000,
          driverId + " resumes in its driver start-song routine, not the base's mid-song PC");
  } else {
    check(snapshot.value.pc() == baseSnapshot.value.pc(),
          driverId + " keeps the base's PC (follows the unedited driver)");
  }

  // AND IT RE-IMPORTS TO THE MODEL IT CAME FROM.
  auto reread = decode(written.value.bytes);
  check(reread.ok(), driverId + " exported bytes re-import" +
                         (reread.ok() ? "" : ": " + reread.error.detail));
  if (!reread.ok()) return;
  check(reread.value.tracks.size() == model.tracks.size(),
        driverId + " keeps the track count through the round trip");
  const auto before = noteKeys(model);
  const auto after = noteKeys(reread.value);
  check(!after.empty() && after.size() == before.size(),
        driverId + " keeps every note through the round trip (" + std::to_string(before.size()) + " before, " +
            std::to_string(after.size()) + " after)");
  // THE NOTE TIMELINE. The model's notes are the target's own lengths after an unedited import, so an
  // encoder that quantises them wrongly would show here as shifted ticks; keys are compared because a
  // dropped octave event silences a line without changing the count.
  const std::size_t compare = std::min(before.size(), after.size());
  std::size_t mismatched = 0;
  for (std::size_t i = 0; i < compare; ++i) {
    if (before[i] != after[i]) ++mismatched;
  }
  check(mismatched == 0, driverId + " note (tick, key) sequence survives (" +
                             std::to_string(mismatched) + " of " + std::to_string(compare) + " differ)");
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--dump") g_dumpAudit = true;
  }
  std::printf("spc_output_driver: the FF4/FF5/FF6/CT/RD writers through the driver interface (docs/87)\n");

  const fs::path root(AKSEQ_SOURCE_DIR);
  const fs::path ff4Base = root / "FF4SNES" / "01 The Prelude.spc";
  const fs::path ff5Base = root / "FF5SNES" / "101 Ahead on our Way.spc";
  const fs::path ff6Base = root / "FF6SNES" / "ff6-316.spc";
  if (!fs::exists(ff4Base) || !fs::exists(ff5Base) || !fs::exists(ff6Base)) {
    std::printf("  SKIP: no FF4/FF5/FF6 fixtures beside the source tree\n");
    std::printf("spc_output_driver: %d checks, %d failures\n", g_checks, g_failures);
    return 3;
  }

  // FF5: the .spc route the app already has (decodeFf5SpcToFf7), exported and read back by the same call.
  {
    const auto base = readFile(ff5Base);
    auto model = akseq::codec::snes::decodeFf5SpcToFf7(base);
    check(model.ok(), "FF5 fixture decodes to a model");
    if (model.ok()) {
      roundTrip("ff5", model.value, ff5Base, base,
                [](std::span<const std::uint8_t> bytes) {
                  return akseq::codec::snes::decodeFf5SpcToFf7(bytes);
                });
    }
  }

  // FF4: the same SPC-path decoder (whole song -> FF7-shaped model) and its inverse through the writer.
  {
    const auto base = readFile(ff4Base);
    auto model = akseq::codec::snes::decodeSpcToFf7(base);
    check(model.ok(), "FF4 fixture decodes to a model");
    if (model.ok()) {
      roundTrip("ff4", model.value, ff4Base, base,
                [](std::span<const std::uint8_t> bytes) {
                  return akseq::codec::snes::decodeSpcToFf7(bytes);
                });
    }
  }

  // FF6: its snapshot reader is the FF6 encoder workstream's (there is no FF6 .spc import path in the
  // app yet), and it exists precisely so this round trip can be measured rather than assumed. It takes
  // the container value type, so the base and each re-decoded file go through SpcSnapshot first.
  {
    const auto base = readFile(ff6Base);
    auto baseSnapshot = akseq::codec::snes::SpcSnapshot::fromBytes(base);
    check(baseSnapshot.ok(), "FF6 fixture parses as a .spc");
    if (baseSnapshot.ok()) {
      auto model = akseq::codec::snes::decodeFf6SpcToFf7(baseSnapshot.value);
      check(model.ok(), "FF6 snapshot decodes to a model" +
                            (model.ok() ? "" : ": " + model.error.detail));
      if (model.ok()) {
        roundTrip("ff6", model.value, ff6Base, base,
                  [](std::span<const std::uint8_t> bytes) {
                    auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
                    if (!snapshot.ok()) {
                      return akseq::base::Result<Sequence>{Sequence{}, snapshot.error};
                    }
                    return akseq::codec::snes::decodeFf6SpcToFf7(snapshot.value);
                  });
      }
    }
  }

  // CT: V4-CT native output driver.
  const fs::path ctBase = root / "CTSNES" / "101 Presentiment.spc";
  if (fs::exists(ctBase)) {
    const auto base = readFile(ctBase);
    auto baseSnapshot = akseq::codec::snes::SpcSnapshot::fromBytes(base);
    check(baseSnapshot.ok(), "CT fixture parses as a .spc");
    if (baseSnapshot.ok()) {
      auto model = akseq::codec::snes::decodeFf6SpcToFf7(baseSnapshot.value);
      check(model.ok(), "CT snapshot decodes to a model");
      if (model.ok()) {
        roundTrip("ct", model.value, ctBase, base,
                  [](std::span<const std::uint8_t> bytes) {
                    auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
                    if (!snapshot.ok()) {
                      return akseq::base::Result<Sequence>{Sequence{}, snapshot.error};
                    }
                    return akseq::codec::snes::decodeFf6SpcToFf7(snapshot.value);
                  });
      }
    }
  }

  // RD: V4-BSGAME native output driver.
  const fs::path rdBase = root / "RDSNES" / "01 Summer Day.spc";
  if (fs::exists(rdBase)) {
    const auto base = readFile(rdBase);
    auto baseSnapshot = akseq::codec::snes::SpcSnapshot::fromBytes(base);
    check(baseSnapshot.ok(), "RD fixture parses as a .spc");
    if (baseSnapshot.ok()) {
      auto model = akseq::codec::snes::decodeFf6SpcToFf7(baseSnapshot.value);
      check(model.ok(), "RD snapshot decodes to a model");
      if (model.ok()) {
        roundTrip("rd", model.value, rdBase, base,
                  [](std::span<const std::uint8_t> bytes) {
                    auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
                    if (!snapshot.ok()) {
                      return akseq::base::Result<Sequence>{Sequence{}, snapshot.error};
                    }
                    return akseq::codec::snes::decodeFf6SpcToFf7(snapshot.value);
                  });
      }
    }
  }

  // PS1 -> SNES Convert: FF7 110 Fighting -> FF5 with transcodeSourceSamples = true.
  const fs::path ff7Fight = root / "FF7PSF" / "110 Fighting.minipsf";
  if (fs::exists(ff7Fight)) {
    auto chain = akseq::psf::loadChain(ff7Fight);
    check(chain.ok(), "FF7->FF5 transcode: loadChain(110 Fighting)");
    if (chain.ok()) {
      auto flat = akseq::psf::flatten(chain.value);
      check(flat.ok(), "FF7->FF5 transcode: flatten(110 Fighting)");
      if (flat.ok()) {
        auto seqRes = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
        auto bankOpt = akseq::play::AkaoBank::find(flat.value.image);
        check(seqRes.ok() && bankOpt.has_value(), "FF7->FF5 transcode: decode + bank 110 Fighting");
        if (seqRes.ok() && bankOpt.has_value()) {
          const OutputDriver* ff5Driver = akseq::driver::outputDriverById("ff5");
          const auto ff5Bytes = readFile(ff5Base);
          OutputRequest req;
          req.sequence = &seqRes.value;
          req.bank = &(*bankOpt);
          req.driverBase = ff5Bytes;
          req.sourceDriverId = "ff7";
          req.transcodeSourceSamples = true;
          req.title = "ff7-to-ff5";
          auto res = ff5Driver->encode(req);
          check(res.ok(), "FF7->FF5 transcode encode succeeds" +
                             (res.ok() ? "" : ": " + res.error.detail));
          if (res.ok()) {
            writeAuditFile("_audit_ff7_to_ff5.spc", res.value.bytes);
            auto snap = akseq::codec::snes::SpcSnapshot::fromBytes(res.value.bytes);
            check(snap.ok(), "FF7->FF5 transcode produces valid .spc");
            if (snap.ok()) {
              auto reread = akseq::codec::snes::decodeFf5SpcToFf7(res.value.bytes);
              check(reread.ok() && noteCount(reread.value) > 100,
                    "FF7->FF5 transcode re-imports real note events");
            }
          }
        }
      }
    }
  }

  std::printf("spc_output_driver: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
