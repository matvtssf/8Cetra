// The driver capability audit: what this build can really do with every registered driver.
//
// Fixture-free. The effects-destinations modal describes drivers in four places - the per-effect table,
// the track/voice/multisample capability summary, the OUTPUT/TARGET titles and the application sentence.
// Every one of them must come from the build's live capability data (the output-writer registry, the
// playback profiles, the hub's multisample predicate and the instrument profile), never from the
// FF7-only world of 2026-10. This probe prints that data for every driver and then asserts the facts the
// modal now relies on: notably that drivers with their own writer (N64, IT, FF8, FF9, the SNES family)
// are not reported as having no encoder.

#include <cstdio>
#include <string>
#include <string_view>

#include "akseq/config/driver.h"
#include "akseq/config/instrument_standard.h"
#include "akseq/config/output_driver_voices.h"
#include "akseq/driver/registry.h"
#include "akseq/hub/adaptation.h"
#include "akseq/hub/multisample_bake.h"

namespace {

using namespace akseq;

int failures = 0;

void check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::printf("FAIL %s\n", what.c_str());
}

std::string effectWord(config::EffectStorage storage) {
  switch (storage) {
    case config::EffectStorage::NativeInstrumentData: return "native";
    case config::EffectStorage::SequenceInstrument: return "kit";
    case config::EffectStorage::SequenceEvent: return "sequence";
    case config::EffectStorage::Unsupported: return "unsupported";
  }
  return "?";
}

std::string engineName(config::PlaybackEngine engine) {
  switch (engine) {
    case config::PlaybackEngine::PsxSpu: return "psx";
    case config::PlaybackEngine::Spu2: return "spu2";
    case config::PlaybackEngine::Sdsp: return "sdsp";
    case config::PlaybackEngine::NesApu: return "nes";
    case config::PlaybackEngine::N64Audio: return "n64";
    case config::PlaybackEngine::SoftwareMixer: return "software";
    case config::PlaybackEngine::GcDsp: return "gcdsp";
  }
  return "?";
}

}  // namespace

int main() {
  const auto drivers = config::drivers();
  std::printf("drivers=%zu\n", drivers.size());
  int writableWriters = 0;
  int readOnlyWriters = 0;
  int noWriter = 0;
  for (const config::MusicSystemDriver& d : drivers) {
    const driver::OutputDriver* writer = driver::outputDriverById(d.id);
    const config::PlaybackProfile playback = config::playbackProfileForDriver(d.id);
    const config::RunningPlayback running = config::runningPlaybackFor(playback);
    const hub::AdaptationTargetLimits limits = hub::targetLimitsForDriver(d.id);
    const config::VirtualVoiceFacts voices = config::virtualVoicesForDriver(d.id);
    const config::DriverInstrumentProfile& profile = config::instrumentProfileFor(d);
    const bool hubMultisample = hub::driverSupportsNativeMultisample(d.id);
    const config::InstrumentEffectApplication application =
        config::instrumentEffectApplication(d.id, profile, config::InstrumentKind::Melodic);
    const std::string word = config::instrumentEffectApplicationWord(application);
    const driver::OutputDriver* destination = driver::outputTargetForSource(d.id);
    const std::string destinationId = destination != nullptr ? std::string(destination->id()) : std::string("none");
    if (writer == nullptr) {
      ++noWriter;
    } else if (writer->isReadOnly()) {
      ++readOnlyWriters;
    } else {
      ++writableWriters;
    }
    // THE MODAL'S APPLICATION VERDICT IS THE WRITER REGISTRY, NOT FF7'S BAKE. A driver that has a
    // writable output writer is "encoded" (or "native" if every effect is instrument data); a read-only
    // output driver is "playbackOnly"; a driver with no writer is "noEncoder".
    bool allNative = true;
    for (int i = 0; i < config::kInstrumentEffectCount; ++i) {
      const auto effect = static_cast<config::InstrumentEffect>(i);
      const auto storage = profile.method(effect, config::InstrumentKind::Melodic).storage;
      if (storage != config::EffectStorage::NativeInstrumentData &&
          storage != config::EffectStorage::SequenceInstrument) {
        allNative = false;
      }
    }
    const std::string expected =
        allNative ? "native"
                  : (writer == nullptr ? "noEncoder"
                                       : (writer->isReadOnly() ? "playbackOnly" : "encoded"));
    check(word == expected,
          std::string(d.id) + ": application word is '" + word + "', expected '" + expected + "'");
    // THE CAPABILITY SUMMARY'S MULTISAMPLE LINE AND THE TABLE'S KEY-SPLIT ROW MUST AGREE.
    const bool keySplitNative =
        profile.method(config::InstrumentEffect::KeySplit, config::InstrumentKind::Melodic).storage ==
        config::EffectStorage::NativeInstrumentData;
    check(keySplitNative == hubMultisample,
          std::string(d.id) + ": key-split storage disagrees with driverSupportsNativeMultisample");
    check(config::driverSupportsNativeMultisample(d.id) ==
              config::driverSupportsNativeMultisample(std::string_view(d.id)),
          std::string(d.id) + ": the multisample predicate is deterministic");
    std::printf("  application=%s hubMulti=%d sourceTarget=%s\n", word.c_str(),
                hubMultisample ? 1 : 0, destinationId.c_str());
    // The no-encoder sentence names the REAL conversion target: the registry's answer, not a literal.
    if (writer == nullptr) {
      check(destination != nullptr && destinationId != std::string(d.id),
            std::string(d.id) + ": no-writer driver must resolve a real conversion target");
    }
    std::printf(
        "%-12s status=%s writer=%s readonly=%s formBase=%d engine=%s/%s built=%s fb=%s | "
        "alloc=%d budgetCh=%d budgetTracks=%d | limits tracks=%d voices=%d oneToOne=%d mono=%d multi=%d "
        "ram=%llu/%llu | virtual=%d-%d/%d | hubMulti=%d | profileMultiFlag=%d streamWritable=%d\n",
        std::string(d.id).c_str(),
        d.status == config::DriverStatus::Current ? "current" : "future",
        writer != nullptr ? "yes" : "no", writer != nullptr && writer->isReadOnly() ? "yes" : "no",
        writer != nullptr && writer->wantsDriverBase() ? 1 : 0, engineName(playback.engine).c_str(),
        std::string(playback.engineLabel).c_str(), playback.rendererBuilt ? "yes" : "no",
        running.fallback ? "yes" : "no", static_cast<int>(d.allocation), d.budget.channels,
        d.budget.maxTracks, limits.maxTracks, limits.maxVoices, limits.oneToOneVoiceMap ? 1 : 0,
        limits.monophonicTracks ? 1 : 0, limits.supportsMultisample ? 1 : 0,
        static_cast<unsigned long long>(limits.usableSampleRamBytes),
        static_cast<unsigned long long>(limits.totalSampleRamBytes), voices.simultaneousNotesMin,
        voices.simultaneousNotesMax, voices.virtualVoices, hubMultisample ? 1 : 0,
        d.multisample ? 1 : 0, profile.streamWritable ? 1 : 0);
    for (int i = 0; i < config::kInstrumentEffectCount; ++i) {
      const auto effect = static_cast<config::InstrumentEffect>(i);
      const config::EffectMethod& m = profile.method(effect, config::InstrumentKind::Melodic);
      const config::EffectMethod& dm = profile.method(effect, config::InstrumentKind::Drum);
      std::printf("    %-12s melodic=%-11s [%s]  native=%-11s [%s]\n",
                  config::instrumentEffectNameKey(effect), effectWord(m.storage).c_str(),
                  std::string(m.carrier).c_str(), effectWord(m.nativeStorage).c_str(),
                  std::string(m.nativeCarrier).c_str());
      if (dm.storage != m.storage || dm.carrier != m.carrier) {
        std::printf("      drum: %-11s [%s] native=%-11s [%s]\n", effectWord(dm.storage).c_str(),
                    std::string(dm.carrier).c_str(), effectWord(dm.nativeStorage).c_str(),
                    std::string(dm.nativeCarrier).c_str());
      }
    }
  }
  std::printf("writers: %d writable, %d read-only, %d without a writer\n", writableWriters,
              readOnlyWriters, noWriter);
  // THE USER'S REPORT, PINNED: N64 HAS ITS OWN WRITER (n64 MML) AND ITS OWN PLAYBACK ENGINE. It must not
  // be described as having no encoder / playing through FF7, nor may any other driver that has a
  // writable output writer.
  const auto wordFor = [](const char* id) {
    const config::DriverInstrumentProfile* p = config::instrumentProfileForDriver(id);
    if (p == nullptr) return std::string("missing");
    return std::string(config::instrumentEffectApplicationWord(config::instrumentEffectApplication(
        id, *p, config::InstrumentKind::Melodic)));
  };
  check(wordFor("n64") == "encoded", "N64 must report its own encoder (got " + wordFor("n64") + ")");
  check(wordFor("ff8") == "encoded" && wordFor("ff9") == "encoded",
        "FF8/FF9 have their own writers, not 'no encoder'");
  check(wordFor("it") == "encoded" && wordFor("ffx") == "encoded",
        "IT and FFX have their own writers");
  check(wordFor("gc") == "playbackOnly" && wordFor("xgpsx") == "playbackOnly" &&
            wordFor("capcomv3") == "playbackOnly" && wordFor("konaminspc") == "playbackOnly" &&
            wordFor("konamisnes") == "playbackOnly",
        "GC/XG/Capcom V3/Konami are playback-only drivers, not FF7-stream fallbacks");
  check(wordFor("genesis") == "encoded" && wordFor("segacd") == "encoded" &&
            wordFor("genesis32x") == "encoded" && wordFor("segacd32x") == "encoded",
        "Genesis/Sega CD/32X/Sega CD+32X are writable writers through the VGM encoder");
  check(wordFor("ff1") == "noEncoder" && wordFor("pe") == "noEncoder" && wordFor("nds") == "noEncoder",
        "drivers without a writer are noEncoder");
  check(writableWriters == 24 && readOnlyWriters == 6 && noWriter == 18,
        "writer counts match the registry (24 writable, 6 read-only, 18 without a writer)");
  for (const config::MusicSystemDriver& d : drivers) {
    const driver::OutputDriver* writer = driver::outputDriverById(d.id);
    if (writer != nullptr && !writer->isReadOnly()) {
      check(wordFor(std::string(d.id).c_str()) != "noEncoder",
            std::string(d.id) + ": a writable writer must never report noEncoder");
    }
  }
  std::printf("driver_capabilities: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
