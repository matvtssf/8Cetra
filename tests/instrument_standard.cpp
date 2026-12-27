// The FF8/FF9 instrument standard and the driver capability table ("the selection tool").
//
// FIXTURE-FREE, deliberately, like the model it extends: this is a table of claims about formats plus
// pure arithmetic over it, so it must be provable on any machine without a song file.
//
// WHAT THIS IS GUARDING. `config::DriverInstrumentProfile` decides, for every driver and every effect,
// whether the value lives in instrument data, in a sequence-resident instrument record, or has to be baked
// into the stream - and the instrument tab and the bake BOTH read that decision, so a wrong row would make
// the two disagree with the format. The compile-time checks in instrument_standard.cpp refuse the claims
// that contradict a driver's generation; this executable checks the rest: the rows the product depends on,
// the volume law the bake applies, the lookup rules the driver itself uses, and that the new model fields
// survive the manifest.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "akseq/config/driver.h"
#include "akseq/config/instrument_model.h"
#include "akseq/config/instrument_standard.h"

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* what, const std::string& got, const std::string& want,
           const char* file, int line) {
  ++checks;
  if (!condition) {
    ++failures;
    std::printf("FAIL %s:%d  %s\n     got  %s\n     want %s\n", file, line, what, got.c_str(),
                want.c_str());
  }
}

#define CHECK(cond, what, got, want) check((cond), (what), (got), (want), __FILE__, __LINE__)

using akseq::config::DriverInstrumentProfile;
using akseq::config::EffectStorage;
using akseq::config::Instrument;
using akseq::config::InstrumentDrumRecord;
using akseq::config::InstrumentEffect;
using akseq::config::InstrumentEnvelope;
using akseq::config::InstrumentKind;
using akseq::config::InstrumentModel;
using akseq::config::InstrumentNames;
using akseq::config::InstrumentRegion;
using akseq::config::kInstrumentEffectCount;
using akseq::config::modelFromBank;

std::string num(int value) { return std::to_string(value); }
std::string num(double value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.6f", value);
  return buffer;
}

// --- the destination table, driver by driver --------------------------------------------------------

void testEveryDriverAnswers() {
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    const DriverInstrumentProfile* profile = akseq::config::instrumentProfileForDriver(driver.id);
    CHECK(profile != nullptr, "every driver has a profile", std::string(driver.id), "non-null");
    if (profile == nullptr) continue;
    CHECK(profile->driverId == driver.id, "profile id matches the registry row",
          std::string(profile->driverId), std::string(driver.id));
    // The row is the whole point of the table, so an all-unsupported row would be a driver that answered
    // nothing - a melodic region's key split is something EVERY driver has to answer for.
    CHECK(profile->melodic[static_cast<std::size_t>(InstrumentEffect::KeySplit)].storage !=
              EffectStorage::Unsupported ||
              driver.multisample == false,
          "a non-multisample driver may report key split unsupported", std::string(driver.id), "ok");
  }
  CHECK(akseq::config::instrumentProfileForDriver("no-such-driver") == nullptr,
        "an unknown id has no profile", "null", "null");
}

void testFf7IsTheOnlyWritableStream() {
  const DriverInstrumentProfile& ff7 = akseq::config::defaultInstrumentProfile();
  CHECK(ff7.driverId == akseq::config::kDefaultDriverId, "the default profile IS the build's driver",
        std::string(ff7.driverId), std::string(akseq::config::kDefaultDriverId));
  CHECK(ff7.streamWritable, "the build's output stream is writable", "no", "yes");
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    const DriverInstrumentProfile& profile = akseq::config::instrumentProfileFor(driver);
    if (profile.driverId == akseq::config::kDefaultDriverId) continue;
    CHECK(!profile.streamWritable, "no other driver claims a writable stream in this build",
          std::string(profile.driverId), "not writable");
  }
}

void testFf8AndFf9CarryTheStandardNatively() {
  for (const char* id : {"ff8", "ff9"}) {
    const DriverInstrumentProfile* profile = akseq::config::instrumentProfileForDriver(id);
    CHECK(profile != nullptr, "the V3 profile exists", id, "non-null");
    if (profile == nullptr) continue;
    // DRUMS: every field the model carries is a real drum-record field (docs/79 sections 79.2-79.3).
    for (const InstrumentEffect effect : {InstrumentEffect::Volume, InstrumentEffect::Pan,
                                          InstrumentEffect::Reverb, InstrumentEffect::AttackRate,
                                          InstrumentEffect::SustainRate, InstrumentEffect::SustainMode,
                                          InstrumentEffect::ReleaseRate, InstrumentEffect::KeySplit}) {
      const auto& method = profile->method(effect, InstrumentKind::Drum);
      CHECK(method.storage == EffectStorage::NativeInstrumentData,
            "an FF8/FF9 drum record carries the effect natively", id, "NativeInstrumentData");
      CHECK(!method.carrier.empty(), "the native carrier is named", id, "non-empty");
    }
    // MELODIC: volume and the four envelope bytes are region fields; PAN and REVERB are NOT, and a row
    // that said otherwise would make the tab promise a field the driver's voice setup never reads.
    CHECK(profile->method(InstrumentEffect::Volume, InstrumentKind::Melodic).storage ==
              EffectStorage::NativeInstrumentData,
          "FF8/FF9 melodic regions carry volume", id, "NativeInstrumentData");
    for (const InstrumentEffect effect : {InstrumentEffect::Pan, InstrumentEffect::Reverb}) {
      const auto& method = profile->method(effect, InstrumentKind::Melodic);
      CHECK(method.nativeStorage == EffectStorage::Unsupported,
            "FF8/FF9 melodic instruments have no pan/reverb field", id, "Unsupported");
      CHECK(method.storage == EffectStorage::SequenceEvent,
            "FF8/FF9 melodic pan/reverb are baked", id, "SequenceEvent");
    }
    CHECK(profile->method(InstrumentEffect::KeySplit, InstrumentKind::Melodic).storage ==
              EffectStorage::NativeInstrumentData,
          "FF8/FF9 melodic instruments are key-split natively", id, "NativeInstrumentData");
  }
}

void testFf7DrumsAreInstruments() {
  // THE USER'S POINT, as a test: FF7's drums ARE treated like instruments. The '0xEC' kit is a per-key
  // record carrying articulation, relative unity, attenuation and pan, so those two effects have a native
  // home even though it lives in the sequence rather than the bank - and reverb has none at all.
  const DriverInstrumentProfile& ff7 = akseq::config::instrumentProfileForDriver("ff7") != nullptr
                                           ? *akseq::config::instrumentProfileForDriver("ff7")
                                           : akseq::config::defaultInstrumentProfile();
  CHECK(ff7.method(InstrumentEffect::Volume, InstrumentKind::Drum).nativeStorage ==
            EffectStorage::SequenceInstrument,
        "FF7 kit volume/attenuation is sequence-resident instrument data", "Unsupported",
        "SequenceInstrument");
  CHECK(ff7.method(InstrumentEffect::Pan, InstrumentKind::Drum).nativeStorage ==
            EffectStorage::SequenceInstrument,
        "FF7 kit pan is sequence-resident instrument data", "Unsupported", "SequenceInstrument");
  CHECK(ff7.method(InstrumentEffect::KeySplit, InstrumentKind::Drum).storage ==
            EffectStorage::SequenceInstrument,
        "FF7's kit IS the drum key split", "Unsupported", "SequenceInstrument");
  CHECK(ff7.method(InstrumentEffect::Reverb, InstrumentKind::Drum).nativeStorage ==
            EffectStorage::Unsupported,
        "an FF7 kit has no reverb bit", "Unsupported", "Unsupported");
  CHECK(ff7.method(InstrumentEffect::Reverb, InstrumentKind::Drum).storage ==
            EffectStorage::SequenceEvent,
        "so FF7 drum reverb is baked", "Unsupported", "SequenceEvent");
  // MELODIC FF7 has no instrument-level home for anything: one sample, no fields.
  for (const InstrumentEffect effect : {InstrumentEffect::Volume, InstrumentEffect::Pan,
                                        InstrumentEffect::Reverb}) {
    CHECK(ff7.method(effect, InstrumentKind::Melodic).nativeStorage == EffectStorage::Unsupported,
          "FF7 melodic instruments carry no per-instrument effects", "Unsupported", "Unsupported");
    CHECK(ff7.method(effect, InstrumentKind::Melodic).storage == EffectStorage::SequenceEvent,
          "FF7 melodic effects are baked", "Unsupported", "SequenceEvent");
  }
}

void testSnesAndNesCommands() {
  // The commands are the FORMAT's, not FF7's: each row names the driver's own byte so a future SNES output
  // driver and the tab cannot describe different mechanisms.
  const auto profileFor = [](const char* id) -> const DriverInstrumentProfile& {
    static const DriverInstrumentProfile fallback{};
    const DriverInstrumentProfile* found = akseq::config::instrumentProfileForDriver(id);
    return found != nullptr ? *found : fallback;
  };
  CHECK(profileFor("ff5").method(InstrumentEffect::Pan, InstrumentKind::Melodic).carrier == "$D4 Pan",
        "FF5 pan is baked as its own command", std::string(profileFor("ff5")
                                                              .method(InstrumentEffect::Pan,
                                                                      InstrumentKind::Melodic)
                                                              .carrier),
        "$D4 Pan");
  CHECK(profileFor("ff6").method(InstrumentEffect::Volume, InstrumentKind::Melodic).carrier ==
            "$C4 Volume",
        "FF6 volume is baked as its own command",
        std::string(profileFor("ff6")
                        .method(InstrumentEffect::Volume, InstrumentKind::Melodic)
                        .carrier),
        "$C4 Volume");
  CHECK(profileFor("ff1").method(InstrumentEffect::Pan, InstrumentKind::Melodic).storage ==
            EffectStorage::Unsupported,
        "the 2A03 has no pan and says so", "SequenceEvent", "Unsupported");
  CHECK(profileFor("ff2").method(InstrumentEffect::Reverb, InstrumentKind::Melodic).storage ==
            EffectStorage::Unsupported,
        "the 2A03 has no echo and says so", "SequenceEvent", "Unsupported");
  // A driver with no writable stream still has its commands DESCRIBED (the tab shows them), but the build
  // cannot write them - that distinction is `streamWritable`.
  CHECK(!profileFor("ff5").streamWritable, "FF5's stream is described, not written", "yes", "no");
}

void testFf4GainExplanation() {
  // FF4 HAS NO ADSR, AND THE REPORT SAYS WHAT IT HAS INSTEAD. The user asked for the destination table to
  // educate: "ADSR isn't used except for the release on FF4 but it's good to educate that FF4 uses the GAIN
  // envelope for it ... use the term 'software' with it so that it is explained." So FF4's
  // attack/sustain-rate/sustain-mode rows stay UNSUPPORTED (there is no command to write) but carry the
  // GAIN/`$DC` software-envelope explanation in the carrier column, and the release row names GainRelease.
  const akseq::config::DriverInstrumentProfile* ff4 =
      akseq::config::instrumentProfileForDriver("ff4");
  CHECK(ff4 != nullptr, "FF4 has a profile", ff4 != nullptr ? "yes" : "no", "yes");
  if (ff4 == nullptr) return;
  const auto contains = [](const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
  };
  for (const akseq::config::InstrumentKind kind :
       {akseq::config::InstrumentKind::Melodic, akseq::config::InstrumentKind::Drum}) {
    const char* kindName = kind == akseq::config::InstrumentKind::Melodic ? "melodic" : "drum";
    for (const akseq::config::InstrumentEffect effect :
         {akseq::config::InstrumentEffect::AttackRate,
          akseq::config::InstrumentEffect::SustainRate,
          akseq::config::InstrumentEffect::SustainMode}) {
      const akseq::config::EffectMethod& method = ff4->method(effect, kind);
      CHECK(method.storage == akseq::config::EffectStorage::Unsupported,
            "FF4 has no ADSR command for this effect", kindName, "Unsupported");
      CHECK(!method.carrier.empty(), "FF4's unsupported envelope rows still explain the GAIN envelope",
            kindName, "a carrier");
      CHECK(contains(std::string(method.carrier), "GAIN"),
            "the explanation names the GAIN envelope", std::string(method.carrier), "GAIN");
      // The word "software" belongs to the rows shaped by the `$DC` software volume programs; the decay rows
      // name the hardware GAIN decay instead, which is the same mechanism's other half.
      if (effect == akseq::config::InstrumentEffect::AttackRate) {
        CHECK(contains(std::string(method.carrier), "software"),
              "the attack explanation uses the word 'software' for the $DC volume programs",
              std::string(method.carrier), "software");
      }
    }
    CHECK(contains(std::string(ff4->method(akseq::config::InstrumentEffect::ReleaseRate, kind).carrier),
                   "GainRelease"),
          "FF4's release row names the GainRelease command", kindName, "GainRelease");
  }
  // THE EXPLANATION IS FF4'S OWN: every other driver's Unsupported rows stay a bare dash, or the column
  // would start explaining drivers that do not need it.
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    if (std::string(driver.id) == "ff4") continue;
    const akseq::config::DriverInstrumentProfile& profile =
        akseq::config::instrumentProfileFor(driver);
    for (const akseq::config::InstrumentEffect effect :
         {akseq::config::InstrumentEffect::AttackRate,
          akseq::config::InstrumentEffect::SustainRate,
          akseq::config::InstrumentEffect::SustainMode,
          akseq::config::InstrumentEffect::ReleaseRate}) {
      const akseq::config::EffectMethod& method =
          profile.method(effect, akseq::config::InstrumentKind::Melodic);
      if (method.storage == akseq::config::EffectStorage::Unsupported) {
        CHECK(method.carrier.empty(), "only FF4's unsupported rows carry a GAIN explanation",
              std::string(driver.id), "empty carrier");
      }
    }
  }
}

void testKeySplitAgreesWithMultisampleCapability() {
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    const DriverInstrumentProfile& profile = akseq::config::instrumentProfileFor(driver);
    const bool native =
        profile.method(InstrumentEffect::KeySplit, InstrumentKind::Melodic).storage ==
        EffectStorage::NativeInstrumentData;
    // The hub's capability predicate, NOT the AKAO-only `MusicSystemDriver::multisample` flag: the
    // modal's summary prints driverSupportsNativeMultisample, so the table must agree with that. (The
    // flag is true for FF8/FF9 only; the modal said "native multi-sample" beside a BAKED KeySplit row for
    // N64/IT/GC/FFX/DS.)
    const bool capability = akseq::config::driverSupportsNativeMultisample(driver.id);
    CHECK(native == capability, "key-split storage agrees with driverSupportsNativeMultisample",
          std::string(driver.id), capability ? "native" : "baked");
  }
  CHECK(!akseq::config::driverSupportsNativeMultisample("ff7"),
        "FF7 is still one sample per articulation", "false", "false");
  CHECK(akseq::config::driverSupportsNativeMultisample("n64") &&
            akseq::config::driverSupportsNativeMultisample("it") &&
            akseq::config::driverSupportsNativeMultisample("gc") &&
            akseq::config::driverSupportsNativeMultisample("ffx") &&
            akseq::config::driverSupportsNativeMultisample("ff3ds") &&
            akseq::config::driverSupportsNativeMultisample("ctds") &&
            akseq::config::driverSupportsNativeMultisample("ff4ds") &&
            akseq::config::driverSupportsNativeMultisample("nds"),
        "every native multi-sample driver family answers true (DS rows included)", "some false",
        "all true");
}

void testEffectApplicationFollowsTheOutputWriter() {
  // THE MODAL NO LONGER ASKS canBakeFor() ("can this build insert AKAO VERSION_1_0 bake bytes?"), which
  // answered "no encoder" for every driver that writes its own format. The verdict is the output-writer
  // registry: a writable writer is an encoder (FF8/FF9, the SNES families, N64, IT, ...); a read-only
  // writer is playback-only (GC, XG, Capcom V3); no writer at all is noEncoder (NES, the PSX source-only
  // rows, NDS, ...). Pin the drivers the user actually sees.
  const auto wordFor = [](const char* id) {
    const DriverInstrumentProfile* profile = akseq::config::instrumentProfileForDriver(id);
    if (profile == nullptr) return std::string("missing");
    return std::string(akseq::config::instrumentEffectApplicationWord(
        akseq::config::instrumentEffectApplication(
            id, *profile, InstrumentKind::Melodic)));
  };
  for (const char* id : {"ff7", "ff8", "ff9", "ff4", "ff5", "ff6", "ct", "rd", "smw", "sd2",
                         "sd3", "smrpg", "lufia1", "lufia2", "ffx", "n64", "it"}) {
    CHECK(wordFor(id) == "encoded", "a registered writable writer is an encoder, not 'no encoder'", id,
          "encoded");
  }
  for (const char* id : {"gc", "xgpsx", "capcomv3", "konaminspc", "konamisnes"}) {
    CHECK(wordFor(id) == "playbackOnly", "a read-only output driver is playback-only", id,
          "playbackOnly");
  }
  for (const char* id : {"ff1", "ff5psx", "pe", "nds", "ff3ds", "fftpsx"}) {
    CHECK(wordFor(id) == "noEncoder", "a driver with no writer has no encoder", id, "noEncoder");
  }
  CHECK(wordFor("n64") != "noEncoder", "N64 does NOT claim to play/export through the FF7 stream", "n64",
        "encoded");
  CHECK(std::string(akseq::config::instrumentEffectApplicationWord(
            akseq::config::InstrumentEffectApplication::Encoded)) == "encoded" &&
            std::string(akseq::config::instrumentEffectApplicationWord(
                akseq::config::InstrumentEffectApplication::PlaybackOnly)) == "playbackOnly",
        "the readback words are stable", "encoded/playbackOnly", "encoded/playbackOnly");
}

void testPlanAndKeys() {
  const DriverInstrumentProfile& ff7 = akseq::config::defaultInstrumentProfile();
  const auto plan = akseq::config::planInstrumentEffects(ff7, InstrumentKind::Drum);
  CHECK(plan.size() == static_cast<std::size_t>(kInstrumentEffectCount), "one plan row per effect",
        num(static_cast<int>(plan.size())), num(kInstrumentEffectCount));
  for (int i = 0; i < kInstrumentEffectCount; ++i) {
    const auto effect = static_cast<InstrumentEffect>(i);
    CHECK(plan[static_cast<std::size_t>(i)].effect == effect, "the plan keeps the effect order", num(i),
          num(i));
    CHECK(plan[static_cast<std::size_t>(i)].kind == InstrumentKind::Drum, "the plan carries the kind",
          "melodic", "drum");
    const std::string name = akseq::config::instrumentEffectNameKey(effect);
    CHECK(name.rfind("instrument.effect.", 0) == 0, "the effect name is a catalogue key", name,
          "instrument.effect.*");
    const std::string storage = akseq::config::effectStorageNameKey(plan[static_cast<std::size_t>(i)]
                                                                       .method.storage);
    CHECK(storage.rfind("instrument.storage.", 0) == 0, "the storage word is a catalogue key", storage,
          "instrument.storage.*");
  }
}

// --- the volume law the bake applies ----------------------------------------------------------------

void testVolumeGainLaw() {
  // docs/79 section 79.3.1: 0 is the driver's "no scaling" branch, everything else is raw/128. The bake
  // and the UI both call this one function, so a wrong value here would be wrong in both.
  CHECK(akseq::config::instrumentVolumeGain(0) == 1.0, "0 means no scaling", num(akseq::config::instrumentVolumeGain(0)),
        "1.0");
  CHECK(std::abs(akseq::config::instrumentVolumeGain(64) - 0.5) < 1e-12, "64 is half",
        num(akseq::config::instrumentVolumeGain(64)), "0.5");
  CHECK(std::abs(akseq::config::instrumentVolumeGain(127) - 127.0 / 128.0) < 1e-12,
        "127 is 127/128", num(akseq::config::instrumentVolumeGain(127)), "0.9921875");
  CHECK(akseq::config::instrumentVolumeGain(-3) == 1.0, "a negative byte is clamped to no scaling",
        num(akseq::config::instrumentVolumeGain(-3)), "1.0");
  CHECK(std::abs(akseq::config::instrumentVolumeGain(500) - 127.0 / 128.0) < 1e-12,
        "an out-of-range byte is clamped to 127", num(akseq::config::instrumentVolumeGain(500)),
        "0.9921875");
}

// --- the driver's own lookup rules ------------------------------------------------------------------

void testRegionLookup() {
  std::vector<InstrumentRegion> regions(3);
  regions[0].lowKey = 0;
  regions[0].highKey = 47;
  regions[0].sample = 1;
  regions[1].lowKey = 48;
  regions[1].highKey = 95;
  regions[1].sample = 2;
  // A reversed range is read as the range it names, not as an empty one.
  regions[2].lowKey = 100;
  regions[2].highKey = 96;
  regions[2].sample = 3;

  const InstrumentRegion* at0 =
      akseq::config::firstRegionForKey(regions.data(), regions.size(), 0);
  const InstrumentRegion* at47 =
      akseq::config::firstRegionForKey(regions.data(), regions.size(), 47);
  const InstrumentRegion* at48 =
      akseq::config::firstRegionForKey(regions.data(), regions.size(), 48);
  const InstrumentRegion* at98 =
      akseq::config::firstRegionForKey(regions.data(), regions.size(), 98);
  CHECK(at0 != nullptr && at0->sample == 1, "key 0 is in region 0", at0 ? num(at0->sample) : "none", "1");
  CHECK(at47 != nullptr && at47->sample == 1, "the high bound is inclusive",
        at47 ? num(at47->sample) : "none", "1");
  CHECK(at48 != nullptr && at48->sample == 2, "the next key starts region 1",
        at48 ? num(at48->sample) : "none", "2");
  CHECK(at98 != nullptr && at98->sample == 3, "a reversed low/high pair still covers its keys",
        at98 ? num(at98->sample) : "none", "3");
  CHECK(akseq::config::firstRegionForKey(regions.data(), regions.size(), 101) == nullptr,
        "a gap has no region", "a region", "none");

  // FIRST MATCH WINS, which is the driver's rule (docs/68 section 6): an overlapping later region must
  // never steal a note the earlier one covers.
  std::vector<InstrumentRegion> overlap(2);
  overlap[0].lowKey = 60;
  overlap[0].highKey = 72;
  overlap[0].sample = 7;
  overlap[1].lowKey = 60;
  overlap[1].highKey = 60;
  overlap[1].sample = 8;
  const InstrumentRegion* first =
      akseq::config::firstRegionForKey(overlap.data(), overlap.size(), 60);
  CHECK(first != nullptr && first->sample == 7, "the first matching region wins",
        first ? num(first->sample) : "none", "7");
}

void testDrumRecordLookup() {
  // An FF8-style kit is keyed by the written key, with gaps allowed.
  std::vector<InstrumentDrumRecord> kit(3);
  kit[0].key = 36;
  kit[0].sample = 4;
  kit[1].key = 38;
  kit[1].sample = 5;
  kit[2].key = 50;
  kit[2].sample = 6;
  CHECK(akseq::config::drumRecordForKey(kit.data(), kit.size(), 38) != nullptr &&
            akseq::config::drumRecordForKey(kit.data(), kit.size(), 38)->sample == 5,
        "a written key returns its record", "none", "5");
  CHECK(akseq::config::drumRecordForKey(kit.data(), kit.size(), 37) == nullptr,
        "a gap in the kit has no record", "a record", "none");

  // FF7's kit is twelve records read as `record[note % 12]` (keys 24..35). A caller holding the absolute
  // key the driver wrote must land on the same record the driver does.
  std::vector<InstrumentDrumRecord> ff7Kit(12);
  for (int i = 0; i < 12; ++i) {
    ff7Kit[static_cast<std::size_t>(i)].key = 24 + i;
    ff7Kit[static_cast<std::size_t>(i)].sample = 10 + i;
  }
  const auto* key36 = akseq::config::drumRecordForKey(ff7Kit.data(), ff7Kit.size(), 36);
  const auto* key38 = akseq::config::drumRecordForKey(ff7Kit.data(), ff7Kit.size(), 38);
  const auto* key95 = akseq::config::drumRecordForKey(ff7Kit.data(), ff7Kit.size(), 95);
  CHECK(key36 != nullptr && key36->key == 24, "key 36 reads kit record 0",
        key36 ? num(key36->key) : "none", "24");
  CHECK(key38 != nullptr && key38->key == 26, "key 38 reads kit record 2",
        key38 ? num(key38->key) : "none", "26");
  // 95 % 12 = 11 -> record 35; the driver ignores the octave entirely.
  CHECK(key95 != nullptr && key95->key == 35, "key 95 reads kit record 11",
        key95 ? num(key95->key) : "none", "35");
}

void testEffectValuesForNote() {
  Instrument instrument;
  instrument.kind = InstrumentKind::Melodic;
  InstrumentRegion region;
  region.lowKey = 60;
  region.highKey = 72;
  region.sample = 3;
  region.volume = 100;
  region.pan = 20;
  region.reverb = 1;
  region.envelope = InstrumentEnvelope{12, 34, 5, 7};
  instrument.regions.push_back(region);

  const auto values = akseq::config::effectValuesForNote(instrument, 64);
  CHECK(values.volume == 100, "the region's volume resolves", num(values.volume), "100");
  CHECK(values.pan == 20, "the region's pan resolves", num(values.pan), "20");
  CHECK(values.reverb == 1, "the region's reverb resolves", num(values.reverb), "1");
  CHECK(values.hasEnvelope, "the region's envelope is authoritative", "no", "yes");
  CHECK(values.envelope.attack == 12 && values.envelope.sustainRate == 34 &&
            values.envelope.sustainMode == 5 && values.envelope.releaseRate == 7,
        "the four envelope bytes resolve", num(values.envelope.attack),
        "12/34/5/7");

  // A key the map does not cover gets the NEUTRAL answer, not an error and not the nearest region: an
  // instrument with no map for a key has no defaults, and baking the nearest region's would move a note
  // the user never touched.
  const auto outside = akseq::config::effectValuesForNote(instrument, 30);
  CHECK(outside.volume == akseq::config::kInstrumentVolumeUnity && outside.pan == -1 &&
            outside.reverb == -1 && !outside.hasEnvelope,
        "a key outside the map has no defaults", num(outside.volume), "0/-1/-1");

  // A DRUM instrument resolves through its kit - including FF7's twelve-record wrap.
  Instrument drum;
  drum.kind = InstrumentKind::Drum;
  for (int i = 0; i < 12; ++i) {
    InstrumentDrumRecord record;
    record.key = 24 + i;
    record.volume = static_cast<int>(50 + i);
    record.pan = static_cast<int>(40 + i);
    record.reverb = i % 2;
    record.relUnityKey = 60 + i;
    drum.drumRecords.push_back(record);
  }
  const auto hit = akseq::config::effectValuesForNote(drum, 38);
  CHECK(hit.volume == 52, "a drum note resolves through 24 + key % 12", num(hit.volume), "52");
  CHECK(hit.pan == 42, "the kit record's pan resolves", num(hit.pan), "42");
  CHECK(hit.reverb == 0, "the kit record's reverb resolves", num(hit.reverb), "0");
}

void testComposeEnvelope() {
  // THE COMPOSITION THE TAB'S PREVIEW AND ANY FUTURE BANK WRITER USE: a region's four envelope bytes over
  // the articulation's own eight ADSR fields, exactly as the driver composes ADSR1/ADSR2 (docs/62 §9.3).
  // The articulation's decay rate, sustain level and release MODE survive; the region replaces the attack
  // (rate + shape flag), sustain rate, sustain mode and release rate.
  const std::array<std::uint8_t, 8> articulation = {10, 11, 12, 13, 14, 4, 2, 4};
  const akseq::config::InstrumentEnvelope envelope{/*attack*/ 12, /*sustainRate*/ 34,
                                                   /*sustainMode*/ 7, /*releaseRate*/ 9};
  const auto fields = akseq::config::composeInstrumentEnvelope(articulation, envelope);
  CHECK(fields[0] == 12, "the attack rate comes from the region", num(fields[0]), "12");
  CHECK(fields[5] == 0, "a region attack byte below 0x80 means linear attack", num(fields[5]), "0");
  CHECK(fields[1] == 11 && fields[2] == 12, "decay rate and sustain level stay the articulation's",
        num(fields[1]) + "/" + num(fields[2]), "11/12");
  CHECK(fields[3] == 34, "the sustain rate comes from the region", num(fields[3]), "34");
  // sustainMode 7 selects BOTH ADSR2 bits = 4|2 = 6 in the eight-field encoding.
  CHECK(fields[6] == 6, "sustain mode 7 sets both ADSR2 bits", num(fields[6]), "6");
  CHECK(fields[4] == 9, "the release rate comes from the region", num(fields[4]), "9");
  CHECK(fields[7] == articulation[7], "the release MODE stays the articulation's", num(fields[7]), "4");
  // BIT 7 of the region's attack byte is the exponential-attack flag, which lives in field 5 bit 2 - the
  // rate itself is the low seven bits.
  const auto exponential = akseq::config::composeInstrumentEnvelope(
      articulation, akseq::config::InstrumentEnvelope{static_cast<int>(0x8C), 0, 3, 0});
  CHECK(exponential[0] == 0x0C, "the attack rate masks off the shape flag", num(exponential[0]), "12");
  CHECK(exponential[5] == 4, "the exponential flag sets the attack-mode field", num(exponential[5]), "4");
  CHECK(exponential[6] == 2, "sustain mode 3 sets the decreasing bit", num(exponential[6]), "2");
}

// --- persistence ------------------------------------------------------------------------------------

void testManifestCarriesTheStandard() {
  InstrumentNames names;
  names.set(0, "kick");
  InstrumentModel model = modelFromBank(4, names);

  Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(2));
  CHECK(instrument != nullptr, "program 2 exists", "yes", "yes");
  if (instrument == nullptr) return;

  InstrumentRegion first;
  first.lowKey = 36;
  first.highKey = 48;
  first.sample = 3;
  first.volume = 100;
  first.pan = 40;
  first.reverb = 1;
  first.envelope = InstrumentEnvelope{12, 34, 5, 7};
  instrument->regions.push_back(first);
  InstrumentRegion second;
  second.lowKey = 49;
  second.highKey = 127;
  second.sample = -1;
  second.volume = 0;
  second.pan = -1;
  second.reverb = -1;
  instrument->regions.push_back(second);

  for (int i = 0; i < 12; ++i) {
    InstrumentDrumRecord record;
    record.key = 24 + i;
    record.sample = i;
    record.relUnityKey = 60 + i;
    record.volume = 50 + i;
    record.pan = 64;
    record.reverb = i % 2;
    record.envelope = InstrumentEnvelope{i, 2 * i, 3, i % 32};
    instrument->drumRecords.push_back(record);
  }
  instrument->kind = InstrumentKind::Drum;

  const std::string manifest = akseq::config::writeManifest(model);
  CHECK(manifest.find("instrument.2.region.0.low=36") != std::string::npos,
        "the manifest writes the region's low key", manifest.substr(0, 40), "region.0.low=36");
  CHECK(manifest.find("instrument.2.drum.11.key=35") != std::string::npos,
        "the manifest writes the twelth kit record", "no drum lines", "drum.11.key=35");

  InstrumentModel restored = modelFromBank(4, names);
  std::string error;
  const bool ok = akseq::config::parseManifest(manifest, restored, &error);
  CHECK(ok, "the manifest parses", error, "ok");
  const Instrument* back = restored.instrumentForProgram(2);
  CHECK(back != nullptr, "the instrument is restored", "null", "program 2");
  if (back == nullptr) return;
  CHECK(back->regions.size() == 2, "both regions survive", num(static_cast<int>(back->regions.size())),
        "2");
  CHECK(back->drumRecords.size() == 12, "all twelve kit records survive",
        num(static_cast<int>(back->drumRecords.size())), "12");
  CHECK(back->kind == InstrumentKind::Drum, "the kind survives", "melodic", "drum");
  const auto& region = back->regions[0];
  CHECK(region.lowKey == 36 && region.highKey == 48 && region.sample == 3 && region.volume == 100 &&
            region.pan == 40 && region.reverb == 1 && region.envelope.attack == 12 &&
            region.envelope.sustainRate == 34 && region.envelope.sustainMode == 5 &&
            region.envelope.releaseRate == 7,
        "every region field round-trips", num(region.lowKey) + "/" + num(region.volume),
        "36/100");
  const auto& record = back->drumRecords[11];
  CHECK(record.key == 35 && record.sample == 11 && record.relUnityKey == 71 && record.volume == 61 &&
            record.reverb == 1 && record.envelope.attack == 11 && record.envelope.releaseRate == 11,
        "every kit field round-trips", num(record.key) + "/" + num(record.volume), "35/61");

  // A MODEL WITH NO MAP WRITES NO MAP LINES: an FF4-7 manifest is exactly the file it always was.
  const std::string plain = akseq::config::writeManifest(modelFromBank(4, names));
  CHECK(plain.find(".region.") == std::string::npos && plain.find(".drum.") == std::string::npos,
        "an instrument with no map adds no lines", "map lines present", "none");
}

void testManifestKeepsOldFilesWorking() {
  // The 3-part keys a previous build writes must keep loading exactly as before (this is the migration
  // promise in the header); the 5-part record keys are additive.
  InstrumentModel model = modelFromBank(4, InstrumentNames{});
  Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(1));
  if (instrument != nullptr) instrument->kind = InstrumentKind::Drum;
  std::string error;
  const bool ok = akseq::config::parseManifest(
      "version=1\ninstrument.1.name=clap\ninstrument.1.kind=drum\ninstrument.1.note=39\n", model,
      &error);
  CHECK(ok, "an old manifest parses", error, "ok");
  const Instrument* back = model.instrumentForProgram(1);
  CHECK(back != nullptr && back->name == "clap" && back->kind == InstrumentKind::Drum &&
            back->drumNote == 39,
        "the old fields apply", back ? back->name : "null", "clap");
  // A malformed record line is REPORTED and the rest of the file still applies, which is the parser's
  // documented tolerance: a typo in a map must not cost the user the whole file.
  error.clear();
  const bool tolerated = akseq::config::parseManifest(
      "version=1\ninstrument.1.name=snare\ninstrument.1.region.0.low=notanumber\n", model, &error);
  CHECK(tolerated && !error.empty(), "a bad record value is reported, not fatal", error, "non-empty");
  CHECK(model.instrumentForProgram(1) != nullptr && model.instrumentForProgram(1)->name == "snare",
        "the rest of the file still applies", "lost", "snare");
}

void testPerInstrumentSampleTuningCapability() {
  using akseq::config::supportsPerInstrumentSampleTuning;
  CHECK(!supportsPerInstrumentSampleTuning("ff8"), "ff8 keeps tuning on sample articulation only",
        "false", "false");
  CHECK(!supportsPerInstrumentSampleTuning("ff9"), "ff9 keeps tuning on sample articulation only",
        "false", "false");
  CHECK(!supportsPerInstrumentSampleTuning("ff1"), "2A03 has no per-instrument sample tuning",
        "false", "false");
  CHECK(supportsPerInstrumentSampleTuning("ff7"), "ff7 supports per-instrument tuning", "true", "true");
  CHECK(supportsPerInstrumentSampleTuning("ffx"), "ffx supports per-region sample tuning", "true", "true");
  CHECK(supportsPerInstrumentSampleTuning("n64"), "n64 supports per-instrument sample tuning", "true", "true");
  CHECK(supportsPerInstrumentSampleTuning("gc"), "gc supports per-instrument sample tuning", "true", "true");
  CHECK(supportsPerInstrumentSampleTuning("it"), "it supports per-instrument sample tuning", "true", "true");
}

}  // namespace

int main() {
  testEveryDriverAnswers();
  testFf7IsTheOnlyWritableStream();
  testFf8AndFf9CarryTheStandardNatively();
  testFf7DrumsAreInstruments();
  testSnesAndNesCommands();
  testFf4GainExplanation();
  testKeySplitAgreesWithMultisampleCapability();
  testEffectApplicationFollowsTheOutputWriter();
  testPlanAndKeys();
  testVolumeGainLaw();
  testRegionLookup();
  testDrumRecordLookup();
  testEffectValuesForNote();
  testComposeEnvelope();
  testManifestCarriesTheStandard();
  testManifestKeepsOldFilesWorking();
  testPerInstrumentSampleTuningCapability();

  std::printf("instrument_standard: %d check(s), %d failure(s)\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
