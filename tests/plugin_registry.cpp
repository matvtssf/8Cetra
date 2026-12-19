// Akao Sequencer — the DRIVER PLUGIN REGISTRY, and the built-in adapters behind it (docs/83 §2).
//
// WHAT THIS PINS, and why each check would fail if the contract regressed:
//
//   [1] The registry is populated with the built-ins through the PUBLIC API, with the versions and
//       input kinds the interface promises. If registration moved behind a compile-time list, an
//       external driver could not join it and this test would still pass only because it called the
//       same list.
//
//   [2] Detection order. FF8 and FF9 answer with their structural predicates; FF7 is the fallback and
//       must not claim an FF8/FF9 image (that would be a WRONG import, not merely a slow one).
//
//   [3] An adapter is not a second implementation: for a real fixture, `InputDriver::read` and the
//       direct importer call produce the same sequence transcription and the same bank shape. This is
//       the check that makes the plugin layer safe to route sessions through.
//
//   [4] A duplicate id is rejected and reported, so a plugin cannot silently shadow a built-in.
//
//   [5] The output side publishes the FF7 writer with `OneToOne` — the allocation policy is a driver
//       property (docs/83 §3), and this is where a wrong policy would surface first.
//
// Fixture-dependent checks exit 3 (CTest SKIP) when the fixture set is absent, like the other
// fixture-backed tests here.
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/it/it_module.h"   // looksLikeItFile (the it driver's canRead)
#include "akseq/codec/it/it_write.h"    // writeItFile: the fixture-free minimal module
#include "akseq/codec/n64/n64_set.h"    // buildSetImage/parseSetImage: the synthetic set image
#include "akseq/codec/psx/sntp_import.h"
#include "akseq/codec/psx/sony_seq_import.h"
#include "akseq/collection/song_catalog.h"
#include "akseq/config/driver.h"        // driverById: the catalogue-row agreement checks
#include "akseq/driver/registry.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::config::AkaoVersion;
using akseq::config::ChannelAllocation;
using akseq::driver::InputDriver;
using akseq::driver::InputKind;
using akseq::driver::InputBytes;
using akseq::driver::ImportOptions;
using akseq::driver::OutputDriver;
using akseq::driver::registerInputDriver;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// A duplicate registration must be refused and reported; the registry keeps the first one.
class ShadowDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff7"; }
  [[nodiscard]] AkaoVersion version() const noexcept override { return AkaoVersion::V1_0; }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }
  [[nodiscard]] bool canRead(const InputBytes&) const noexcept override { return true; }
  [[nodiscard]] akseq::base::Result<akseq::driver::ImportedSong> read(
      const InputBytes&, const ImportOptions&) const override {
    return {};
  }
};

// A driver that publishes no catalogue, for the contract's default-refusal check. It is never registered:
// the point is the default `InputDriver::list()` behaviour, not the built-in set.
class CataloguelessDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "no-catalogue"; }
  [[nodiscard]] AkaoVersion version() const noexcept override { return AkaoVersion::Unknown; }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::RomImage; }
  [[nodiscard]] bool canRead(const InputBytes&) const noexcept override { return false; }
  [[nodiscard]] akseq::base::Result<akseq::driver::ImportedSong> read(
      const InputBytes&, const ImportOptions&) const override {
    return {};
  }
};

constexpr std::string_view kFixtures[] = {"FF8PSF", "FF9PSF", "FF7PSF", "FFAPSX", "FF12PSF", "CTPSX"};

std::string fixtureFile(std::string_view dir, const char* name) {
  return (fs::path(AKSEQ_SOURCE_DIR) / dir / name).string();
}

// One real document from a fixture set, flattened the same way the app flattens it.
struct Loaded {
  bool ok = false;
  std::string detail;
  akseq::psf::Program program;
};

Loaded loadOne(std::string_view dir, const char* name) {
  Loaded out;
  const std::string path = fixtureFile(dir, name);
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    out.detail = chain.error.detail;
    return out;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = program.error.detail;
    return out;
  }
  out.ok = true;
  out.program = std::move(program.value);
  return out;
}

}  // namespace

int main() {
  std::printf("plugin_registry: the driver plugin contract and its built-in adapters\n");

  // ---- [1] the built-in set through the public API --------------------------------------------
  akseq::driver::registerBuiltinDrivers();
  const auto inputs = akseq::driver::inputDrivers();
  const auto outputs = akseq::driver::outputDrivers();
  check(inputs.size() >= 3, "at least three input drivers are registered");
  check(outputs.size() >= 1, "at least one output driver is registered");

  const InputDriver* ff7 = akseq::driver::inputDriverById("ff7");
  const InputDriver* ff8 = akseq::driver::inputDriverById("ff8");
  const InputDriver* ff9 = akseq::driver::inputDriverById("ff9");
  check(ff7 != nullptr, "ff7 input driver is discoverable by id");
  check(ff8 != nullptr, "ff8 input driver is discoverable by id");
  check(ff9 != nullptr, "ff9 input driver is discoverable by id");
  if (ff7 != nullptr) {
    check(ff7->version() == AkaoVersion::V1_0, "ff7 input reports VERSION_1_0");
    check(ff7->kind() == InputKind::PsfImage, "ff7 input reads PSF images");
  }
  if (ff8 != nullptr) {
    check(ff8->version() == AkaoVersion::V3_1, "ff8 input reports VERSION_3_1");
    check(ff8->kind() == InputKind::PsfImage, "ff8 input reads PSF images");
  }
  if (ff9 != nullptr) {
    check(ff9->version() == AkaoVersion::V3_2, "ff9 input reports VERSION_3_2");
    check(ff9->kind() == InputKind::PsfImage, "ff9 input reads PSF images");
  }
  // IMPULSE TRACKER (2026-10-24, docs/138): the user's "it will be an input / output driver". The input
  // claims a STANDALONE MODULE FILE (`InputKind::ModuleFile`), not a PSF/SPC/ROM image, which is what keeps
  // it out of the other families' detection path; its version is the non-AKAO `ImpulseTracker`; and its
  // output adapter is registered under the same id and resolves through the same-id target rule, so an IT
  // session targets `it` rather than falling back to ff7.
  {
    const InputDriver* itInput = akseq::driver::inputDriverById("it");
    check(itInput != nullptr, "it input driver is discoverable by id");
    if (itInput != nullptr) {
      check(itInput->version() == AkaoVersion::ImpulseTracker,
            "it input reports the non-AKAO ImpulseTracker version");
      check(itInput->kind() == InputKind::ModuleFile, "it input reads a standalone module file");
      check(akseq::config::akaoVersionFamily(itInput->version()) ==
                akseq::config::AkaoVersionFamily::None,
            "Impulse Tracker is not an AKAO generation in either family");
    }
    const OutputDriver* itOutput = akseq::driver::outputDriverById("it");
    check(itOutput != nullptr, "it output driver is discoverable by id");
    if (itOutput != nullptr) {
      check(itOutput->allocation() == ChannelAllocation::LowestPriority,
            "it output publishes the dynamic channel-allocation policy (64 tracks, voice pool)");
      check(!itOutput->wantsDriverBase(), "it output needs no driver base: a module is self-contained");
    }
    check(itInput != nullptr && itOutput != nullptr &&
              akseq::driver::outputTargetForSource("it") == itOutput,
          "an IT song targets its own writer, never the ff7 fallback");

    // THE DETECTION ITSELF, on a minimal fixture-free module: the byte-level writer round-trips into the
    // registry's structural predicate, which is the contract a third-party module driver would meet.
    const akseq::codec::it::Module blank;
    std::vector<std::string> diagnostics;
    const auto moduleBytes = akseq::codec::it::writeItFile(blank, &diagnostics);
    check(moduleBytes.ok(), "a minimal in-memory module serialises to IT bytes");
    if (moduleBytes.ok()) {
      check(akseq::codec::it::looksLikeItFile(moduleBytes.value),
            "the written bytes pass the container's own structural predicate");
      InputBytes moduleInput;
      moduleInput.kind = InputKind::ModuleFile;
      moduleInput.image = moduleBytes.value;
      check(akseq::driver::detectInputDriver(moduleInput) == itInput,
            "the registry detects the it driver for a module file");
      // A PSF image span must NOT be claimed by this driver even though the bytes are a valid module:
      // the kind is the declaration the shell filters on, so a wrong kind must be refused rather than
      // imported through the wrong family.
      InputBytes asPsf = moduleInput;
      asPsf.kind = InputKind::PsfImage;
      check(akseq::driver::detectInputDriver(asPsf) != itInput,
            "the it driver does not claim a PSF-image span");
    }

    // THE OUTPUT CONTRACT, END TO END: a minimal canonical song encodes through the registered `it` output
    // driver to `OutputForm::ModuleFile`, the bytes pass the container predicate, and reading them back
    // through the registered `it` INPUT driver yields the same one-track song. That is the user's
    // "input / output driver" requirement exercised through the plugin API rather than through codec calls.
    if (itOutput != nullptr && itInput != nullptr) {
      akseq::codec::akao::Sequence song;
      song.ppqn = 24;
      song.length = 0;  // an imported/created model has no source image
      akseq::codec::akao::Track track;
      track.offset = 0;
      track.reachedEnd = true;
      const auto ladder = akseq::codec::akao::deltaTimeTable();
      const auto noteTicks = static_cast<std::int32_t>(ladder[3]);
      akseq::codec::akao::Event note;
      note.offset = 0;
      note.opcode = 3;  // C, ladder index 3
      note.category = akseq::codec::akao::Category::Note;
      note.key = 72;
      note.tick = 0;
      note.deltaTime = noteTicks;
      note.duration = noteTicks;
      note.mnemonic = "Note";
      track.events.push_back(note);
      akseq::codec::akao::Event end;
      end.offset = 1;
      end.opcode = 0xA0;
      end.category = akseq::codec::akao::Category::End;
      end.tick = noteTicks + 1;
      end.mnemonic = "End";
      track.events.push_back(end);
      track.endTick = end.tick;
      song.tracks.push_back(std::move(track));

      akseq::play::AkaoBank bank;  // an empty bank is legal: the writer counts the un-instrumented notes
      akseq::driver::OutputRequest request;
      request.sequence = &song;
      request.bank = &bank;
      request.title = "plugin registry IT";
      check(itOutput->canEncode(request), "the it output driver can encode a sequence + bank");
      akseq::driver::OutputRequest noBank = request;
      noBank.bank = nullptr;
      check(!itOutput->canEncode(noBank), "the it output driver refuses a request with no sample bank");
      const auto encoded = itOutput->encode(request);
      check(encoded.ok(), "the it output driver encodes a minimal song");
      if (encoded.ok()) {
        check(!encoded.value.bytes.empty(), "the encoded module carries bytes");
        // S-OUT-01's fixture-free half: a report that counted dropped classes must name them.
        check(encoded.value.report.dropped == 0 || !encoded.value.report.diagnostics.empty(),
              "every dropped class in the output report is named");
        check(encoded.value.form == akseq::driver::OutputForm::ModuleFile,
              "the it output's form is ModuleFile (a complete file, written verbatim)");
        check(akseq::codec::it::looksLikeItFile(encoded.value.bytes),
              "the encoded module passes the container predicate");
        InputBytes bytes;
        bytes.kind = InputKind::ModuleFile;
        bytes.image = encoded.value.bytes;
        const InputDriver* detected = akseq::driver::detectInputDriver(bytes);
        check(detected == itInput, "the encoded module is detected as an it module");
        if (detected == itInput) {
          const auto imported = detected->read(bytes, ImportOptions{});
          check(imported.ok(), "the encoded module reads back through the it input driver");
          // A NOTE NEEDS A SAMPLE IN A MODULE. This minimal song has an EMPTY bank, so the writer reports
          // "note without a bank articulation" and the node has no instrument column; the re-import then has
          // no sample to resolve and drops the channel, which is the documented, diagnosed outcome rather
          // than a silent one. The semantic round trip WITH a real bank is covered by the writer's own
          // corpus round trips (`ittool --roundtrip` on the user's modules, docs/141), because a
          // fixture-free PSX-ADPCM articulation would be test scaffolding, not a driver fact.
          if (imported.ok()) {
            check(imported.value.sourceDriverId == "it", "the re-import names the it source driver");
            check(imported.value.bank.articulationCount() == 0,
                  "the empty-bank encode/re-read carries no articulation (nothing was invented)");
          }
        }
      }
    }
  }
  // THE PLAYSTATION NON-AKAO INPUT DRIVERS (2026-10-20, docs/100-105). Four ids for two decoders; each
  // id must be discoverable and must publish its own non-AKAO version, and the plugin layer must not
  // pretend any of them is an AKAO generation.
  const InputDriver* ff5psx = akseq::driver::inputDriverById("ff5psx");
  const InputDriver* ff1psx = akseq::driver::inputDriverById("ff1psx");
  const InputDriver* ff6psx = akseq::driver::inputDriverById("ff6psx");
  const InputDriver* ctpsx = akseq::driver::inputDriverById("ctpsx");
  check(ff5psx != nullptr, "ff5psx input driver is discoverable by id");
  check(ff1psx != nullptr, "ff1psx input driver is discoverable by id");
  check(ff6psx != nullptr, "ff6psx input driver is discoverable by id");
  check(ctpsx != nullptr, "ctpsx input driver is discoverable by id");
  for (const InputDriver* driver : {ff5psx, ff1psx}) {
    if (driver != nullptr) check(driver->version() == AkaoVersion::SonySeqVab,
                                 "the Sony family reports the non-AKAO SONY SEQ+VAB source version");
  }
  for (const InputDriver* driver : {ff6psx, ctpsx}) {
    if (driver != nullptr) check(driver->version() == AkaoVersion::ToseSntp,
                                 "the TOSE family reports the non-AKAO TOSE SNTp source version");
  }
  if (ff5psx != nullptr && ff1psx != nullptr) {
    check(ff5psx->id() != ff1psx->id(), "the two Sony-family games are separate driver ids");
  }
  if (ff6psx != nullptr && ctpsx != nullptr) {
    check(ff6psx->id() != ctpsx->id(), "the two TOSE-family games are separate driver ids");
  }
  check(akseq::driver::inputDriverById("gb") == nullptr, "an unknown input id returns null");

  const OutputDriver* ff7Out = akseq::driver::outputDriverById("ff7");
  check(ff7Out != nullptr, "ff7 output driver is discoverable by id");
  if (ff7Out != nullptr) {
    check(ff7Out->allocation() == ChannelAllocation::OneToOne,
          "ff7 output publishes the OneToOne allocation policy");
    check(!ff7Out->wantsDriverBase(), "ff7 output patches a host image and does not want a driver base");
    akseq::driver::OutputRequest noSong;
    check(!ff7Out->canEncode(noSong), "ff7 output refuses a request with no sequence");
  }
  // THE V3.x OUTPUT DRIVERS EXIST NOW (docs/83 Section 6). This assertion used to say they were absent
  // "before their encoders exist"; the encoders landed with `akao_effect_map` + `akao_v3_encode`, so the
  // contract check is now that they are present and publish what their formats need: the V3.x versions,
  // the lowest-priority allocation policy and a driver base requirement.
  const OutputDriver* ff8Out = akseq::driver::outputDriverById("ff8");
  const OutputDriver* ff9Out = akseq::driver::outputDriverById("ff9");
  check(ff8Out != nullptr, "ff8 output driver is discoverable by id");
  check(ff9Out != nullptr, "ff9 output driver is discoverable by id");
  if (ff8Out != nullptr) {
    check(ff8Out->version() == AkaoVersion::V3_1, "ff8 output reports VERSION_3_1");
    check(ff8Out->allocation() == ChannelAllocation::LowestPriority,
          "ff8 output publishes the lowest-priority allocation policy");
    check(ff8Out->wantsDriverBase(), "ff8 output needs the user's container as its driver base");
    akseq::driver::OutputRequest noRequest;
    check(!ff8Out->canEncode(noRequest), "ff8 output refuses a request with no sequence");
  }
  if (ff9Out != nullptr) {
    check(ff9Out->version() == AkaoVersion::V3_2, "ff9 output reports VERSION_3_2");
    check(ff9Out->allocation() == ChannelAllocation::LowestPriority,
          "ff9 output publishes the lowest-priority allocation policy");
    check(ff9Out->wantsDriverBase(), "ff9 output needs the user's container as its driver base");
    akseq::driver::OutputRequest noRequest;
    check(!ff9Out->canEncode(noRequest), "ff9 output refuses a request with no sequence");
  }

  // THE SNES OUTPUT DRIVERS (docs/87). Their row is different from the V3.x pair on purpose: the S-DSP
  // has eight voices mapped one per track (the V1/V3/V4 drivers are not dynamic allocators), and the
  // driver base is the user's own unedited `.spc` rather than a PSF/psflib.
  const OutputDriver* ff4Out = akseq::driver::outputDriverById("ff4");
  const OutputDriver* ff5Out = akseq::driver::outputDriverById("ff5");
  const OutputDriver* ff6Out = akseq::driver::outputDriverById("ff6");
  check(ff4Out != nullptr, "ff4 output driver is discoverable by id");
  check(ff5Out != nullptr, "ff5 output driver is discoverable by id");
  check(ff6Out != nullptr, "ff6 output driver is discoverable by id");
  if (ff4Out != nullptr && ff5Out != nullptr && ff6Out != nullptr) {
    check(ff4Out->version() == AkaoVersion::SnesV1, "ff4 output reports SNES AKAO V1");
    check(ff5Out->version() == AkaoVersion::SnesV3, "ff5 output reports SNES AKAO V3");
    check(ff6Out->version() == AkaoVersion::SnesV4, "ff6 output reports SNES AKAO V4");
    check(ff4Out->allocation() == ChannelAllocation::OneToOne,
          "ff4 output publishes the one-track-one-voice policy the S-DSP has");
    check(ff5Out->allocation() == ChannelAllocation::OneToOne,
          "ff5 output publishes the one-track-one-voice policy the S-DSP has");
    check(ff6Out->allocation() == ChannelAllocation::OneToOne,
          "ff6 output publishes the one-track-one-voice policy the S-DSP has");
    check(ff4Out->wantsDriverBase() && ff5Out->wantsDriverBase() && ff6Out->wantsDriverBase(),
          "the SNES writers need the user's unedited .spc as the driver base (docs/87 Section 1)");
    akseq::driver::OutputRequest noRequest;
    check(!ff4Out->canEncode(noRequest) && !ff5Out->canEncode(noRequest) &&
              !ff6Out->canEncode(noRequest),
          "the SNES writers refuse a request with no sequence and no driver base");
  }

  // ---- [6] THE OUTPUT TARGET FOLLOWS THE GAME (the user's rule, 2026-10-18) ---------------------
  //
  // "Every game's driver set should target its corresponding output target if it exists. If FF8 is
  // loaded, FF8's output needs to be targeted... there's no FF1 to 6 output driver ... it should use the
  // lowest target by default, so that would be FF7." The fallback is the FIRST registered output driver,
  // so the table order is part of the contract and is asserted rather than assumed.
  //
  // FF4/FF5/FF6 USED TO BE IN THE FALLBACK LOOP and are not any more: this round gave them their own
  // writers, so the same rule that routes FF8 to FF8 now routes them to themselves. FF1/FF2/FF3 still
  // have no writer and keep proving the fallback.
  {
    check(!outputs.empty() && outputs.front() == ff7Out,
          "the lowest output target (the fallback) is ff7, registered first");
    check(akseq::driver::outputTargetForSource("ff7") == ff7Out, "an FF7 song targets the FF7 output");
    check(akseq::driver::outputTargetForSource("ff8") == ff8Out, "an FF8 song targets the FF8 output");
    check(akseq::driver::outputTargetForSource("ff9") == ff9Out, "an FF9 song targets the FF9 output");
    check(akseq::driver::outputTargetForSource("ff4") == ff4Out, "an FF4 song targets the FF4 output");
    check(akseq::driver::outputTargetForSource("ff5") == ff5Out, "an FF5 song targets the FF5 output");
    check(akseq::driver::outputTargetForSource("ff6") == ff6Out, "an FF6 song targets the FF6 output");
    // INPUT AND OUTPUT MATCH BY ID for FFX (the user's 2026-10-22 ruling: "Get the input and output
    // drivers to match ... NOT FF7 by default"). The same-id rule answers before the preference
    // table, and the ffx PSF2 writer is registered — so an FFX source lands on its own writer.
    const akseq::driver::OutputDriver* ffxOut = akseq::driver::outputDriverById("ffx");
    check(ffxOut != nullptr, "the ffx PSF2 output driver is discoverable by id");
    check(akseq::driver::outputTargetForSource("ffx") == ffxOut,
          "an FFX song targets the ffx PSF2 output, not ff7 or ff9");
    // XENOGEARS now has its own playback target too (the owner's "why does xenogears default to FF9
    // conversion? Please output it to its own driver"): its imported song must route to `xgpsx`, not
    // fall through to ff9's dynamic allocator. The XG target is playback-only (export is a named
    // refusal), like `gc`; the same-id rule answers before the preference table.
    const akseq::driver::OutputDriver* xgOut = akseq::driver::outputDriverById("xgpsx");
    check(xgOut != nullptr, "the xgpsx playback output driver is discoverable by id");
    check(akseq::driver::outputTargetForSource("xgpsx") == xgOut,
          "an Xenogears song targets its own xgpsx output driver, not ff9");
    // THE SOURCE-ONLY PLAYSTATION SYSTEMS ARE THE EXPLICIT EXCEPTION (docs/104 §6.3): they have no
    // writer of their own, but the user's default-target instruction is FF9 for all four, so they must
    // NOT fall through to the lowest target here.
    for (const std::string_view source : {"ff5psx", "ff1psx", "ff6psx", "ctpsx"}) {
      check(akseq::driver::outputTargetForSource(source) == ff9Out,
            std::string("a song from '") + std::string(source) +
                "' targets the ff9 output, the default conversion target (docs/104 §6.3)");
    }
    // Games with an input driver but still no writer: the lowest target, not null and not their own id.
    for (const std::string_view source : {"ff1", "ff2", "ff3", "gb", "unknown"}) {
      check(akseq::driver::outputTargetForSource(source) == ff7Out,
            std::string("a song from '") + std::string(source) +
                "' (no output driver of its own) targets the lowest target, ff7");
    }
  }

  // ---- [4] duplicate ids ----------------------------------------------------------------------
  const std::size_t inputsBefore = akseq::driver::inputDrivers().size();
  const ShadowDriver shadow;
  const bool accepted = akseq::driver::registerInputDriver(&shadow);
  check(!accepted, "a duplicate input id is refused");
  check(akseq::driver::inputDrivers().size() == inputsBefore, "a refused registration changes nothing");
  check(!akseq::driver::registerInputDriver(nullptr), "a null input driver is refused");
  bool reported = false;
  for (const std::string& diagnostic : akseq::driver::registryDiagnostics()) {
    if (diagnostic.find("duplicate id 'ff7'") != std::string::npos) reported = true;
  }
  check(reported, "the duplicate registration is reported by name");

  // ---- [2] and [3], with fixtures ------------------------------------------------------------
  bool anyFixture = false;
  for (std::string_view dir : kFixtures) {
    if (fs::exists(fs::path(AKSEQ_SOURCE_DIR) / dir)) anyFixture = true;
  }
  if (!anyFixture) {
    std::printf("  SKIP: no fixture set beside the source tree\n");
    std::printf("plugin_registry: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 3 : 1;
  }

  if (fs::exists(fs::path(AKSEQ_SOURCE_DIR) / "FF8PSF")) {
    const Loaded song = loadOne("FF8PSF", "102 Balamb Garden.psf");
    check(song.ok, "an FF8 fixture flattens" + (song.ok ? std::string() : ": " + song.detail));
    if (song.ok && ff8 != nullptr) {
      InputBytes bytes;
      bytes.image = song.program.image;
      bytes.loadVma = song.program.loadVma;
      const InputDriver* detected = akseq::driver::detectInputDriver(bytes);
      check(detected == ff8, "an FF8 image is detected as the ff8 driver, not ff7");
      check(ff7 == nullptr || !ff7->canRead(bytes), "the ff7 adapter declines an FF8 image");
      auto direct = akseq::codec::akao::importFf8(bytes.image, bytes.loadVma);
      auto viaDriver = ff8->read(bytes, ImportOptions{});
      check(direct.ok() == viaDriver.ok(), "the adapter and the direct importer agree on success");
      if (direct.ok() && viaDriver.ok()) {
        const std::string a = akseq::codec::akao::toText(direct.value.sequence, false);
        const std::string b = akseq::codec::akao::toText(viaDriver.value.sequence, false);
        check(a == b, "the adapter's sequence transcription equals the direct importer's");
        check(viaDriver.value.bank.articulations.size() == direct.value.bank.articulations.size(),
              "the adapter carries the same articulation count as the direct importer");
        check(viaDriver.value.sourceDriverId == "ff8", "the adapter names its own driver id");
      }
    }
  }

  if (fs::exists(fs::path(AKSEQ_SOURCE_DIR) / "FF9PSF")) {
    const Loaded song = loadOne("FF9PSF", "105 Vivi's Theme.psf");
    check(song.ok, "an FF9 fixture flattens" + (song.ok ? std::string() : ": " + song.detail));
    if (song.ok && ff9 != nullptr) {
      InputBytes bytes;
      bytes.image = song.program.image;
      bytes.loadVma = song.program.loadVma;
      const InputDriver* detected = akseq::driver::detectInputDriver(bytes);
      check(detected == ff9, "an FF9 image is detected as the ff9 driver, not ff7/ff8");
      auto direct = akseq::codec::akao::importFf9(bytes.image, bytes.loadVma);
      auto viaDriver = ff9->read(bytes, ImportOptions{});
      check(direct.ok() == viaDriver.ok(), "the ff9 adapter and the direct importer agree on success");
      if (direct.ok() && viaDriver.ok()) {
        check(akseq::codec::akao::toText(direct.value.sequence, false) ==
                  akseq::codec::akao::toText(viaDriver.value.sequence, false),
              "the ff9 adapter's sequence transcription equals the direct importer's");
        check(viaDriver.value.sourceDriverId == "ff9", "the ff9 adapter names its own driver id");
      }
    }
  }

  // ---- THE PLAYSTATION NON-AKAO ADAPTERS, on real fixtures (docs/100-105) ----------------------
  //
  // Detection must route each set to its own game id (the two Sony games and the two TOSE games are
  // separate driver ids over one decoder each), the FF7 decoder must decline the images, and the
  // adapter's `read` must be the same import the direct call makes.
  struct PsxCase {
    const char* dir;
    const char* file;
    const InputDriver* driver;
    const char* id;
    bool sony;
  };
  const PsxCase psxCases[] = {
      {"FFAPSX", "FF5/101 Ahead on Our Way.psf", ff5psx, "ff5psx", true},
      {"FFAPSX", "FF6/101a Opening Theme (part 1).psf", ff6psx, "ff6psx", false},
      {"FF12PSF", "104 The Prelude.psf", ff1psx, "ff1psx", true},
  };
  for (const PsxCase& testCase : psxCases) {
    if (testCase.driver == nullptr) continue;
    if (!fs::exists(fixtureFile(testCase.dir, testCase.file))) {
      std::printf("  SKIP: fixture %s/%s absent\n", testCase.dir, testCase.file);
      continue;
    }
    const Loaded song = loadOne(testCase.dir, testCase.file);
    check(song.ok, std::string(testCase.id) + " fixture flattens" +
                       (song.ok ? std::string() : ": " + song.detail));
    if (!song.ok) continue;
    InputBytes bytes;
    bytes.image = song.program.image;
    bytes.loadVma = song.program.loadVma;
    const InputDriver* detected = akseq::driver::detectInputDriver(bytes);
    check(detected == testCase.driver,
          std::string("a ") + testCase.id + " image is detected as its own driver, not ff7");
    check(ff7 == nullptr || !ff7->canRead(bytes),
          std::string("the ff7 adapter declines a ") + testCase.id + " image");
    auto direct = testCase.sony ? akseq::codec::psx::importSonySeq(bytes.image, bytes.loadVma)
                                : akseq::codec::psx::importSntp(bytes.image, bytes.loadVma);
    auto viaDriver = testCase.driver->read(bytes, ImportOptions{});
    check(direct.ok() && viaDriver.ok(),
          std::string("the ") + testCase.id + " fixture imports successfully (direct and via adapter)");
    check(direct.ok() == viaDriver.ok(),
          std::string("the ") + testCase.id + " adapter and the direct importer agree on success");
    if (direct.ok() && viaDriver.ok()) {
      check(akseq::codec::akao::toText(direct.value.sequence, false) ==
                akseq::codec::akao::toText(viaDriver.value.sequence, false),
            std::string("the ") + testCase.id +
                " adapter's sequence transcription equals the direct importer's");
      check(viaDriver.value.bank.articulations.size() ==
                direct.value.bank.articulations.size(),
            std::string("the ") + testCase.id +
                " adapter carries the same articulation count as the direct importer");
      check(viaDriver.value.sourceDriverId == testCase.id,
            std::string("the ") + testCase.id + " adapter names its own driver id");
    }
  }

  // ---- [6] THE CONFORMANCE HARNESS (docs/185 §185.7 G-4) --------------------------------------
  //
  // ONE SWEEP over the REGISTERED set, with the same fixture-free checks for every driver: a new family
  // cannot pass review by being special-cased, and the laws the receipt used to be trusted for are
  // measured here instead. Fixture-backed checks (a successful read/encode of the family's own corpus)
  // are NOT in this version: they need a machine-readable fixture table, and docs/185 records that as
  // G-4's next increment (the same place the receipt's SKIP rule lives).
  {
    std::vector<std::string> inputIds;
    for (const InputDriver* driver : akseq::driver::inputDrivers()) {
      if (driver == nullptr) {
        check(false, "the input registry holds no null driver");
        continue;
      }
      const std::string id(driver->id());
      check(!id.empty(), "every registered input driver has a non-empty id");
      check(std::find(inputIds.begin(), inputIds.end(), id) == inputIds.end(),
            "input driver id '" + id + "' is unique");
      inputIds.push_back(id);
      // S-05: the catalogue row is what the UI shows; a driver whose version disagrees with its row is
      // a lie in one of the two places.
      const akseq::config::MusicSystemDriver* row = akseq::config::driverById(id);
      check(row != nullptr, "input driver '" + id + "' has a catalogue row");
      if (row != nullptr) {
        check(row->akaoVersion == driver->version(),
              "input driver '" + id + "' reports the version its catalogue row declares");
      }
      // S-03: `canRead` must DECLINE, not just be cheap — empty bytes of every input kind are refused
      // (a predicate that answers true on an empty span would shadow every later driver).
      for (int kindValue = 0; kindValue < 5; ++kindValue) {
        InputBytes empty;
        empty.kind = static_cast<InputKind>(kindValue);
        check(!driver->canRead(empty), "input driver '" + id + "' declines empty bytes of kind " +
                                           std::to_string(kindValue));
      }
      // S-04/S-02: read() on empty bytes is a NAMED refusal, never a half-built song, and it is the
      // same refusal twice (a driver that read the clock, a path or a global would show it here).
      InputBytes empty;
      empty.kind = driver->kind();
      const auto first = driver->read(empty, ImportOptions{});
      const auto second = driver->read(empty, ImportOptions{});
      check(!first.ok(), "input driver '" + id + "' refuses empty bytes rather than returning an empty song");
      check(!first.error.detail.empty(), "input driver '" + id + "' refusal names what is wrong");
      check(first.error.code == second.error.code && first.error.detail == second.error.detail,
            "input driver '" + id + "' refuses deterministically (same code and detail twice)");
    }
    check(inputIds.size() >= 3, "at least three input drivers are registered for the sweep");

    std::vector<std::string> outputIds;
    for (const OutputDriver* driver : akseq::driver::outputDrivers()) {
      if (driver == nullptr) {
        check(false, "the output registry holds no null driver");
        continue;
      }
      const std::string id(driver->id());
      check(!id.empty(), "every registered output driver has a non-empty id");
      check(std::find(outputIds.begin(), outputIds.end(), id) == outputIds.end(),
            "output driver id '" + id + "' is unique");
      outputIds.push_back(id);
      const akseq::config::MusicSystemDriver* row = akseq::config::driverById(id);
      check(row != nullptr, "output driver '" + id + "' has a catalogue row");
      if (row != nullptr) {
        check(row->akaoVersion == driver->version(),
              "output driver '" + id + "' reports the version its catalogue row declares");
        // S-OUT-06: allocation is a driver property the Player reads, so it must agree with the row —
        // EXCEPT `ff7`, whose row records the hardware's real release alternation
        // (`OneToOneWithReleaseAlternation`) while the shipped writer publishes the implemented
        // `OneToOne` (config/driver.h's ff7 note, config/driver.h's adsrReleaseAlternation comment).
        // That is a documented hardware-vs-implementation fact, not drift; any NEW exception is a
        // failure here, which forces it to be documented instead of silently diverging.
        if (id != "ff7") {
          check(row->allocation == driver->allocation(),
                "output driver '" + id + "' allocation agrees with its catalogue row");
        }
      }
      // S-OUT-02: a driver that needs the user's own container refuses a request without one BEFORE the
      // user picks a filename. A bare request must not crash for any writer (the empty sequence is a
      // valid aggregate; no writer may dereference the absent bank here).
      akseq::codec::akao::Sequence emptySequence;
      akseq::driver::OutputRequest request;
      request.sequence = &emptySequence;
      const bool encodable = driver->canEncode(request);
      if (driver->wantsDriverBase()) {
        check(!encodable,
              "output driver '" + id + "' refuses a request without its required driver base");
      }
    }
    check(outputIds.size() >= 3, "at least three output drivers are registered for the sweep");
  }

  // ---- [7] THE OPTIONAL CATALOGUE CAPABILITY (docs/185 §185.7 G-1) ----------------------------
  //
  // The contract's default and its first real implementation, both exercised without a game fixture:
  // the set envelope is built in memory, so the catalogue's row model, handles and honest-report rule
  // are testable on every machine (`list()` is not allowed to decode the sequence contents).
  {
    const akseq::driver::InputDriver* n64 = akseq::driver::inputDriverById("n64");
    // The default: no catalogue, and `list()` refuses by name instead of returning an empty success.
    CataloguelessDriver none;
    check(!none.hasCatalogue(), "a driver without a catalogue says so (hasCatalogue() is false)");
    const auto refused = none.list(InputBytes{});
    check(!refused.ok() && refused.error.code == akseq::base::Code::UnsupportedValue,
          "the default list() refuses with UnsupportedValue, not an empty success");
    check(refused.error.detail.find("no-catalogue") != std::string::npos,
          "the default refusal names the driver id (absence reported, not substituted)");

    check(n64 != nullptr && n64->hasCatalogue(), "the n64 driver publishes a browsable catalogue");
    if (n64 != nullptr) {
      // Wrong container first: no hidden fallback, the refusal is the answer.
      InputBytes psf;
      psf.kind = InputKind::PsfImage;
      const auto wrongKind = n64->list(psf);
      check(!wrongKind.ok() && !wrongKind.error.detail.empty(),
            "the n64 catalogue refuses a non-set input by name");
      // Truncated set envelope: the frame's own parser refuses it, and the error is propagated.
      const std::uint8_t shortBytes[8] = {'N', '6', '4', 'S', 1, 0, 0, 0};
      InputBytes truncated;
      truncated.kind = InputKind::SetImage;
      truncated.image = shortBytes;
      const auto bad = n64->list(truncated);
      check(!bad.ok() && !bad.error.detail.empty(),
            "the n64 catalogue refuses a truncated set image by name");
      // A minimal, VALID envelope with two Sequence blobs. The sequence CONTENTS are deliberately not
      // valid music: the list must report rows without decoding them (the decode is read()'s job).
      const std::uint8_t sequence0[4] = {0xD3, 0x00, 0x00, 0x00};
      const std::uint8_t sequence1[4] = {0xD3, 0x01, 0x00, 0x00};
      akseq::codec::n64::N64SetInput parts[2];
      parts[0].kind = akseq::codec::n64::N64BlobKind::Sequence;
      parts[0].name = "Conformance Sequence 0";
      parts[0].bytes = sequence0;
      parts[1].kind = akseq::codec::n64::N64BlobKind::Sequence;
      parts[1].name = "Conformance Sequence 1";
      parts[1].bytes = sequence1;
      auto built = akseq::codec::n64::buildSetImage(parts, akseq::codec::n64::MmlAbiId::Sm64,
                                                    "conformance test");
      check(built.ok(), "a synthetic two-sequence set image builds");
      if (built.ok()) {
        InputBytes image;
        image.kind = InputKind::SetImage;
        image.image = built.value.bytes;
        const auto catalogued = n64->list(image);
        check(catalogued.ok(), "the n64 catalogue lists a valid set image");
        if (catalogued.ok()) {
          check(catalogued.value.driverId == "n64",
                "the catalogue names the driver it came from");
          check(catalogued.value.music.size() == 2,
                "one music row per Sequence blob in the set");
          if (catalogued.value.music.size() == 2) {
            check(catalogued.value.music[0].sourceIndex == 0 &&
                      catalogued.value.music[1].sourceIndex == 1,
                  "music rows carry the sequence index read() takes as sourceSlot");
            check(!catalogued.value.music[0].title.empty(),
                  "a parsed set's rows get the honest structural label (no invented game title)");
            check(catalogued.value.music[0].kind == akseq::collection::SongKind::Music,
                  "music rows are tagged Music");
          }
          check(!catalogued.value.report.empty(),
                "the catalogue reports why the SFX half is empty (absence reported, never a row)");
        }
        // The handle contract: read() takes a music row's sourceIndex in sourceSlot, and an index the
        // set does not have is refused by name rather than clamped to the first sequence.
        ImportOptions outOfRange;
        outOfRange.sourceSlot = 99;
        const auto refusedSlot = n64->read(image, outOfRange);
        check(!refusedSlot.ok() && !refusedSlot.error.detail.empty(),
              "an out-of-range sequence slot is refused by name");
      }
    }
    // Pre-existing callers are unchanged: the new field's default names the music list.
    check(ImportOptions{}.sourceSlotKind == akseq::collection::SongKind::Music,
          "a default import names the music list (the new field is a no-op for old callers)");
  }

  std::printf("plugin_registry: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
