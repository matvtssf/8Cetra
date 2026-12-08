// Akao Sequencer — Mega Man 9 (Wii JAudio2) integration test: decrypted ShowMiiWads folder -> BRSAR -> hub and
// the GC DSP engine. Synthetic half always runs; the fixture half is gated on AKSEQ_MM9_APP_DIR (exit 3 = SKIP).
#include "akseq/codec/wii/wii_import.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/play/gc_engine.h"
#include "akseq/play/player.h"
#include "akseq/edit/song_edit.h"
#include "akseq/play/hub_schedule.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
int failures = 0;
void check(bool condition, const char* what) {
  std::printf("%s  %s\n", condition ? "PASS" : "FAIL", what);
  if (!condition) ++failures;
}
}  // namespace

int main() {
  // Always-on structural checks: the WJ2S envelope refuses a bad magic and a bad size.
  const std::vector<std::uint8_t> empty;
  check(!akseq::codec::wii::looksLikeWiiSet(empty), "an empty buffer is not a WJ2S set");
  const std::vector<std::uint8_t> bad = {'W', 'J', '2', 'S', 0, 0, 0, 1, 0, 0, 0, 8, 1, 2, 3, 4};
  auto parsed = akseq::codec::wii::parseWiiSet(bad);
  check(!parsed.ok(), "a truncated WJ2S BRSAR is refused");
  if (failures != 0) return 1;

  const char* folder = std::getenv("AKSEQ_MM9_APP_DIR");
  const char* shopFolder = std::getenv("AKSEQ_WIISHOP_APP_DIR");
  const bool haveMm9 = folder != nullptr && *folder != '\0';
  const bool haveShop = shopFolder != nullptr && *shopFolder != '\0';
  if (!haveMm9 && !haveShop) {
    std::printf("SKIP fixture section (set AKSEQ_MM9_APP_DIR and/or AKSEQ_WIISHOP_APP_DIR)\n");
    return 3;
  }
  std::string error;
  if (!haveMm9) {
    std::printf("SKIP MM9 fixture section (set AKSEQ_MM9_APP_DIR)\n");
  } else {
  auto set = akseq::codec::wii::buildWiiSetFromExtractedFolder(folder, &error);
  check(set.ok(), "the decrypted .app folder builds a WJ2S set");
  if (!set.ok()) {
    std::printf("  %s\n", error.c_str());
    return 1;
  }
  // THE ARCHIVE'S OWN NAME (2026-12-07): the only positive way to tell a Mega Man 9/10 set from any other
  // Wii JAudio2 source, and what gates the Open Group button. It travels INSIDE the set envelope, so it can
  // never outlive the bytes it describes. Measured: the BRSAR's 232 symbol names carry no game name at all.
  {
    const std::string brsarName = akseq::codec::wii::wiiSetBrsarName(set.value);
    std::string flat;
    for (const char c : brsarName) {
      if (std::isalnum(static_cast<unsigned char>(c))) {
        flat += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
    }
    std::printf("  brsar member: %s\n", brsarName.c_str());
    check(!brsarName.empty(), "the set envelope carries its sound archive's own name");
    check(flat.find("rockman9") != std::string::npos, "the Mega Man 9 archive names itself rockman9");
  }
  auto brsar = akseq::codec::wii::parseWiiSet(set.value);
  check(brsar.ok(), "the WJ2S set carries a BRSAR");
  if (!brsar.ok()) return 1;
  auto sequences = akseq::codec::wii::listBrsarSequences(brsar.value);
  check(sequences.ok() && sequences.value.size() == 132, "the BRSAR lists 132 RSEQ documents");
  auto song = akseq::codec::wii::importBrsarSong(brsar.value, 0);
  check(song.ok(), "SEQ_STAGESELECT_S1 imports into the hub");
  if (!song.ok()) {
    std::printf("  %s\n", song.error.detail.c_str());
    return 1;
  }
  check(song.value.title == "SEQ_STAGESELECT_S1", "the selected sequence keeps its BRSAR name");
  check(song.value.noteCount == 117 && song.value.trackCount == 2,
        "the stage-select document has 117 notes over 2 tracks");
  check(song.value.score.samples.size() == 72, "the bank carries 72 source samples");
  check(song.value.nativeMaterial != nullptr && song.value.nativeMaterial->samples.size() == 72,
        "all 72 waves decode to PCM for the GC DSP engine");
  check(!song.value.sequence.tracks.empty(), "a display model is built");
  int ticksPerBeat = 0, meterNumerator = 0, meterDenominator = 0;
  check(akseq::edit::findTimeSignature(song.value.sequence, &ticksPerBeat, &meterNumerator,
                                       &meterDenominator) &&
            meterNumerator == 4 && meterDenominator == 4,
        "the display model declares the 4/4 meter");

  // A SECOND SONG: the boss sequence carries the pitch-bend and vibrato commands, so its effect rack must
  // expose both pages (the user's "there's no pitch bend tabs or vibrato being used").
  auto boss = akseq::codec::wii::importBrsarSong(brsar.value, 40);
  check(boss.ok(), "SEQ_BOSS_S1 imports into the hub");
  if (boss.ok()) {
    bool pitchTab = false;
    bool vibratoTab = false;
    for (const auto& row : akseq::edit::effectRack(boss.value.sequence, 0, &boss.value.velocities)) {
      if (!row.inUse) continue;
      pitchTab = pitchTab || row.kind == akseq::edit::EffectKind::PitchWheel;
      vibratoTab = vibratoTab || row.kind == akseq::edit::EffectKind::VibratoDepth;
    }
    check(pitchTab && vibratoTab, "the boss sequence exposes Pitch and Vibrato tabs");
  }
  auto schedule = akseq::play::scheduleFromHub(song.value.score);
  std::size_t scheduledNotes = 0;
  for (const auto& track : schedule.tracks) scheduledNotes += track.notes.size();
  check(schedule.tracks.size() == 2 && scheduledNotes == 117,
        "the hub schedule carries every note");
  akseq::play::GcDspEngineConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 64;
  config.material = song.value.nativeMaterial;
  akseq::play::GcDspRenderer renderer(config);
  std::string engineError;
  check(renderer.configureFromPlan(schedule, &engineError), "the GC DSP engine configures the Wii plan");
  check(renderer.plannedNotes() == 117 && renderer.plannedNotesWithSample() == 117,
        "every Wii note resolves to a native sample");
  std::vector<float> left(176400, 0.0f), right(176400, 0.0f);
  renderer.render(left.data(), right.data(), left.size());
  double energy = 0.0;
  for (std::size_t i = 0; i < left.size(); ++i) energy += std::abs(left[i]) + std::abs(right[i]);
  check(energy > 1.0, "the GC DSP engine renders the Wii song audibly");
  check(!song.value.bank.empty() && song.value.bank.articulationCount() > 0,
        "the Wii import bakes a non-empty PSX AkaoBank");
  {
    akseq::play::PlayerOptions psxOpts;
    psxOpts.sampleRate = 44100;
    psxOpts.bank = std::make_shared<akseq::play::AkaoBank>(song.value.bank);
    const std::vector<std::int16_t> psxPcm = akseq::play::renderPcm(song.value.sequence, psxOpts, 3.0);
    int peak = 0;
    for (const std::int16_t s : psxPcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
    if (peak <= 0) {
      std::printf("  diag mm9: arts=%zu samplesBytes=%zu pmapSize=%zu tracks=%zu frames=%zu\n",
                  song.value.bank.articulationCount(), song.value.bank.samples.size(),
                  song.value.bank.programMap.size(), song.value.sequence.tracks.size(),
                  psxPcm.size() / 2);
      for (std::size_t p = 0; p < song.value.bank.programMap.size(); ++p) {
        std::printf("  pmap[%zu]=%d\n", p, song.value.bank.programMap[p]);
      }
      if (!song.value.sequence.tracks.empty()) {
        std::printf("  track0 events=%zu first5:\n", song.value.sequence.tracks[0].events.size());
        for (std::size_t i = 0; i < std::min<std::size_t>(5, song.value.sequence.tracks[0].events.size()); ++i) {
          const auto& ev = song.value.sequence.tracks[0].events[i];
          std::printf("    [%zu] op=0x%02X tick=%d dur=%d key=%d opd=%d\n",
                      i, ev.opcode, ev.tick, ev.duration, ev.key, ev.operand);
        }
      }
    }
    check(peak > 0, "the baked MM9 AkaoBank renders non-zero PCM through play::Player");
  }

  // ---- THE 2A03 CHANNEL GROUP (2026-12-06, the user's "Open Group") ------------------------------------
  // The composer stored ONE song as FOUR documents (`_S1/_S2/_TR/_NO`, one per NES channel) so real-time sound
  // effects could mimic the 2A03's channel limits. A group open consolidates them onto new tracks of ONE
  // document, in the composer's own channel order, and the whole song plays back together.
  {
    check(!akseq::codec::wii::listBrsarGroup(brsar.value, 9999).ok(),
          "an out-of-range slot is refused as a group by name");
    auto members = akseq::codec::wii::listBrsarGroup(brsar.value, 0);
    check(members.ok(), "SEQ_STAGESELECT_S1 resolves to its channel group");
    std::string order;
    std::size_t memberNotes = 0;
    std::size_t memberTracks = 0;
    std::size_t memberSamples = 0;
    if (members.ok()) {
      for (const auto& member : members.value) {
        order += member.part + "/";
        auto single = akseq::codec::wii::importBrsarSong(brsar.value, member.index);
        if (!single.ok()) {
          std::printf("  member %s: %s\n", member.name.c_str(), single.error.detail.c_str());
          continue;
        }
        memberNotes += single.value.noteCount;
        memberTracks += single.value.trackCount;
        memberSamples += single.value.score.samples.size();
        std::printf("  member %s (slot %d): %zu note(s), %zu track(s), %zu sample(s)\n", member.name.c_str(),
                    member.index, single.value.noteCount, single.value.trackCount,
                    single.value.score.samples.size());
      }
    }
    check(order == "S1/S2/TR/NO/", "the group is ordered S1, S2, TR, NO (the composer's channel order)");

    auto group = akseq::codec::wii::importBrsarGroup(brsar.value, 0);
    check(group.ok(), "the channel group imports as ONE document");
    if (group.ok() && members.ok()) {
      check(group.value.noteCount == memberNotes && memberNotes > 0,
            "the consolidated document carries every member's notes");
      check(group.value.trackCount == memberTracks && memberTracks > 0,
            "the consolidated document carries every member's tracks");
      bool idsSequential = group.value.score.tracks.size() == group.value.sequence.tracks.size();
      for (std::size_t t = 0; idsSequential && t < group.value.score.tracks.size(); ++t) {
        idsSequential = group.value.score.tracks[t].id == static_cast<int>(t) &&
                        static_cast<int>(group.value.sequence.tracks[t].offset) == static_cast<int>(t);
      }
      check(idsSequential, "every consolidated track is renumbered (hub id == display offset)");
      // THE CHANNEL ORDER, read back off the track names the merge gave them (`<document> track <source id>`).
      std::vector<std::string> prefixOrder;
      for (const auto& track : group.value.score.tracks) {
        const std::size_t at = track.name.rfind(" track ");
        const std::string prefix = at == std::string::npos ? track.name : track.name.substr(0, at);
        if (prefixOrder.empty() || prefixOrder.back() != prefix) prefixOrder.push_back(prefix);
      }
      bool orderMatches = prefixOrder.size() == members.value.size();
      for (std::size_t i = 0; orderMatches && i < prefixOrder.size(); ++i) {
        orderMatches = prefixOrder[i] == members.value[i].name;
      }
      check(orderMatches, "the tracks are laid out in channel order (all of S1, then S2, TR, NO)");
      check(!group.value.score.samples.empty() && group.value.score.samples.size() <= memberSamples,
            "the merged sample list is the union by id, not one copy per channel");
      check(group.value.nativeMaterial != nullptr &&
                group.value.nativeMaterial->samples.size() == group.value.score.samples.size(),
            "the native PCM stays index-aligned with the merged sample list");
      check(!group.value.velocities.empty(), "the per-note velocities follow the renumbered tracks");
      check(!group.value.bank.empty() && group.value.bank.articulationCount() > 0,
            "the merged score bakes a non-empty PSX AkaoBank");

      const akseq::play::HubSchedule groupPlan = akseq::play::scheduleFromHub(group.value.score);
      std::string planError;
      check(akseq::play::validateHubSchedule(groupPlan, &planError),
            "the consolidated plan passes the structural contract");
      if (!planError.empty()) std::printf("  plan: %s\n", planError.c_str());
      std::size_t plannedNotes = 0;
      for (const auto& track : groupPlan.tracks) plannedNotes += track.notes.size();
      check(plannedNotes == memberNotes, "the consolidated plan carries every note");
      akseq::play::GcDspEngineConfig groupConfig;
      groupConfig.sampleRate = 44100;
      groupConfig.maxVoices = 64;
      groupConfig.material = group.value.nativeMaterial;
      akseq::play::GcDspRenderer groupRenderer(groupConfig);
      std::string groupEngineError;
      check(groupRenderer.configureFromPlan(groupPlan, &groupEngineError),
            "the GC DSP engine configures the consolidated plan");
      check(groupRenderer.plannedNotes() == memberNotes && groupRenderer.plannedNotesWithSample() == memberNotes,
            "every note of every channel resolves to a native sample");
      std::vector<float> groupLeft(176400, 0.0f), groupRight(176400, 0.0f);
      groupRenderer.render(groupLeft.data(), groupRight.data(), groupLeft.size());
      double groupEnergy = 0.0;
      for (std::size_t i = 0; i < groupLeft.size(); ++i) {
        groupEnergy += std::abs(groupLeft[i]) + std::abs(groupRight[i]);
      }
      check(groupEnergy > 1.0, "the consolidated document renders audibly on the GC DSP engine");
      std::printf("  group %s: %zu note(s), %zu track(s), %zu sample(s), energy=%.1f\n",
                  group.value.title.c_str(), group.value.noteCount, group.value.trackCount,
                  group.value.score.samples.size(), groupEnergy);
    }

    // THE GROUP IS THE SAME WHICHEVER CHANNEL WAS LOADED. "Open Group" is offered on every member, so opening
    // the NOISE document must still lay the tracks out S1, S2, TR, NO: the order is the composer's channel
    // order, not the order the rows happen to be browsed in.
    auto fromNoise = akseq::codec::wii::listBrsarGroup(brsar.value, 3);
    check(fromNoise.ok() && fromNoise.value.size() == 4 && fromNoise.value.front().part == "S1" &&
              fromNoise.value.back().part == "NO",
          "a group opened from its NOISE document is still ordered S1, S2, TR, NO");
    auto noiseGroup = akseq::codec::wii::importBrsarGroup(brsar.value, 3);
    check(noiseGroup.ok() && noiseGroup.value.noteCount == memberNotes &&
              noiseGroup.value.trackCount == memberTracks,
          "the consolidated document is the same whichever channel document was loaded");
  }
  }  // haveMm9

  // THE MULTI-BANK BRSAR (docs/197 §197.12). The Wii Shop Channel BRSAR holds 5 RBNKs and 7 RWARs; the music
  // document's programs 0..11 belong to the 12-program bank and its waves 0..9 to the 10-wave archive, not to the
  // first bank / largest archive the loader used to take. A wrong pair gives 6-194 ms one-shot samples to notes
  // whose gates are longer (the user's "notes cut short / silent") and leaves program 11 unresolved.
  if (haveShop) {
    auto shopSet = akseq::codec::wii::buildWiiSetFromExtractedFolder(shopFolder, &error);
    check(shopSet.ok(), "the Wii Shop extracted folder builds a WJ2S set");
    if (shopSet.ok()) {
      auto shopBrsar = akseq::codec::wii::parseWiiSet(shopSet.value);
      check(shopBrsar.ok(), "the Shop WJ2S set carries a BRSAR");
      if (shopBrsar.ok()) {
        auto shopSequences = akseq::codec::wii::listBrsarSequences(shopBrsar.value);
        check(shopSequences.ok() && shopSequences.value.size() == 5,
              "the Shop BRSAR lists 5 RSEQ documents");
        auto shopSong = akseq::codec::wii::importBrsarSong(shopBrsar.value, 4);
        check(shopSong.ok(), "the Shop music document imports");
        if (shopSong.ok()) {
          check(shopSong.value.noteCount == 1326 && shopSong.value.trackCount == 12,
                "the Shop music has 1326 notes over 12 tracks");
          const std::string& label = shopSong.value.bankLabel;
          const std::string bankText =
              "the Shop music selects the 12-program bank and its 10-wave archive (" + label + ")";
          check(label.find("10 waves, 12 programs") != std::string::npos, bankText.c_str());
          check(shopSong.value.nativeMaterial != nullptr &&
                    shopSong.value.nativeMaterial->samples.size() == 10,
                "all 10 waves of that archive decode to PCM");
          std::size_t looped = 0;
          std::size_t withPrefix = 0;
          if (shopSong.value.nativeMaterial != nullptr) {
            for (const auto& sample : shopSong.value.nativeMaterial->samples) {
              if (!sample.looped) continue;
              ++looped;
              if (sample.loopStart > 0) ++withPrefix;
            }
          }
          check(looped >= 5 && withPrefix == looped,
                "the Shop music's looped waves carry an attack prefix (loopStart > 0)");
          // THE PCM16 LOOP BIAS (docs/197 §197.14): the stored starts are 756/4668/3243/10782/2853, but the wrap
          // is only seamless and only matches the user's SF2 conversion two samples lower.
          if (shopSong.value.nativeMaterial != nullptr && shopSong.value.nativeMaterial->samples.size() == 10) {
            const auto& samples = shopSong.value.nativeMaterial->samples;
            check(samples[4].loopStart == 754 && samples[5].loopStart == 4666 && samples[7].loopStart == 3241 &&
                      samples[8].loopStart == 10780 && samples[9].loopStart == 2851,
                  "the PCM16 loop starts take the measured two-sample bias (754/4666/3241/10780/2851)");
          }
          bool namedChoice = false;
          for (const std::string& line : shopSong.value.report) {
            namedChoice = namedChoice || line.find("is an exact fit") != std::string::npos;
          }
          check(namedChoice, "the import report names the exact bank/archive fit");
          // THE RBNK ENVELOPE LANES (docs/197 §197.13): the Shop music bank's programs are 127/127/127/<release>,
          // the family measured from the user's SF2 conversion. Every track must carry a lane, program 1's release
          // byte 120 is 45.3 ms and program 3's byte 127 is 1.31 ms, and the sustain is the bank's full level.
          std::size_t envelopeLanes = 0;
          bool sustainFull = true;
          double releaseTrack1 = -1.0;
          double releaseTrack3 = -1.0;
          for (const auto& track : shopSong.value.score.tracks) {
            for (const auto& lane : track.envelopes) {
              ++envelopeLanes;
              sustainFull = sustainFull && lane.sustainLevel > 0.999;
              if (track.id == 1) releaseTrack1 = lane.releaseSeconds;
              if (track.id == 3) releaseTrack3 = lane.releaseSeconds;
            }
          }
          check(envelopeLanes >= 12, "the Shop music projects the bank's envelope for every track");
          check(sustainFull, "the projected Shop envelopes hold the bank's full level (sustain 127)");
          check(releaseTrack1 > 0.044 && releaseTrack1 < 0.047,
                "Shop program 1's release byte 120 becomes 45 ms");
          check(releaseTrack3 > 0.0012 && releaseTrack3 < 0.0015,
                "Shop program 3's release byte 127 becomes 1.3 ms");
          // Wii RSEQ 0xC4 pitch bend must scale by bendRange/128 (default 2 semitones), NOT raw -64/-128 or +1 st.
          {
            double maxAbsTrack5Delta = 0.0;
            double track9Tick0Delta = -1.0;
            for (const auto& track : shopSong.value.score.tracks) {
              for (const auto& slide : track.slides) {
                double ref = track.notes.empty() ? 60.0 : track.notes.front().pitch;
                for (const auto& n : track.notes) {
                  if (n.startTick <= slide.tick) ref = n.pitch;
                }
                const double delta = std::abs(slide.endPitch - ref);
                if (track.id == 5) maxAbsTrack5Delta = std::max(maxAbsTrack5Delta, delta);
                if (track.id == 9 && slide.tick == 0) track9Tick0Delta = delta;
              }
            }
            check(maxAbsTrack5Delta > 0.5 && maxAbsTrack5Delta <= 2.05,
                  "Shop track 5 0xC4 bends scale within +/-2 semitones instead of -64/-128 st");
            check(track9Tick0Delta >= 0.0 && track9Tick0Delta < 0.05,
                  "Shop track 9 subtle tick-0 detune is < 0.05 st instead of +100 cents");
            const auto realized = akseq::hub::realizePsxSequence(shopSong.value.score);
            bool badSlide = false;
            if (realized.ok && realized.sequence.tracks.size() > 9) {
              for (const auto& ev : realized.sequence.tracks[5].events) {
                if (ev.opcode == 0xA4 && std::abs(static_cast<int>(static_cast<std::int8_t>(ev.raw[1]))) > 2) {
                  badSlide = true;
                }
              }
              for (const auto& ev : realized.sequence.tracks[9].events) {
                if (ev.opcode == 0xA4 && std::abs(static_cast<int>(static_cast<std::int8_t>(ev.raw[1]))) > 0) {
                  badSlide = true;
                }
              }
            }
            check(!badSlide, "PSX realization emits bounded bends on track 5 and no coarse jump on track 9");
          }
          const akseq::play::HubSchedule shopPlan = akseq::play::scheduleFromHub(shopSong.value.score);
          akseq::play::GcDspEngineConfig shopConfig;
          shopConfig.sampleRate = 44100;
          shopConfig.maxVoices = 64;
          shopConfig.material = shopSong.value.nativeMaterial;
          akseq::play::GcDspRenderer shopRenderer(shopConfig);
          std::string shopError;
          check(shopRenderer.configureFromPlan(shopPlan, &shopError),
                "the GC DSP engine configures the Shop music plan");
          check(shopRenderer.plannedNotesWithSample() == 1326 && shopRenderer.plannedNotes() == 1326,
                "every Shop music note resolves to a native sample (1326/1326)");
          check(!shopSong.value.bank.empty() && shopSong.value.bank.articulationCount() > 0,
                "Shop SEQ_4 bakes a non-empty PSX AkaoBank");
          {
            const std::array<std::uint8_t, 8> kTransparentAdsr{1, 15, 15, 127, 0, 4, 0, 4};
            std::size_t loopedCount = 0;
            std::size_t nonTransparentAdsrCount = 0;
            const std::uint32_t bankEnd =
                shopSong.value.bank.spuDest +
                static_cast<std::uint32_t>(shopSong.value.bank.samples.size());
            for (std::size_t ai = 0; ai < shopSong.value.bank.articulations.size(); ++ai) {
              const auto& art = shopSong.value.bank.articulations[ai];
              if (art.adsrFields != kTransparentAdsr) ++nonTransparentAdsrCount;
              std::uint32_t nextStart = bankEnd;
              for (const auto& other : shopSong.value.bank.articulations) {
                if (other.spuStart > art.spuStart && other.spuStart < nextStart) {
                  nextStart = other.spuStart;
                }
              }
              if (art.spuStart >= shopSong.value.bank.spuDest && nextStart > art.spuStart &&
                  nextStart <= bankEnd) {
                const std::size_t byteOff = art.spuStart - shopSong.value.bank.spuDest;
                const std::size_t byteLen = nextStart - art.spuStart;
                check(byteLen % 16 == 0, "Shop SEQ_4 ADPCM sample byte length is a 16-byte block multiple");
                const std::span<const std::uint8_t> adpcmSpan(
                    shopSong.value.bank.samples.data() + byteOff, byteLen);
                const std::vector<std::int16_t> decoded = akseq::play::decodeSpuAdpcm(adpcmSpan);
                check(decoded.size() % 28 == 0,
                      "Shop SEQ_4 decoded PCM sample count is a 28-sample PSX block multiple");
                if (art.spuLoop > art.spuStart && art.spuLoop < nextStart) {
                  ++loopedCount;
                  check((art.spuLoop - art.spuStart) % 16 == 0,
                        "Shop SEQ_4 looped articulation spuLoop is 16-byte ADPCM block-aligned");
                }
              }
            }
            check(loopedCount > 0, "Shop SEQ_4 has looped articulations");
            check(nonTransparentAdsrCount > 0,
                  "Shop SEQ_4 baked articulations carry non-transparent ADSR from envelope_matrix");
          }
          {
            akseq::play::PlayerOptions psxOpts;
            psxOpts.sampleRate = 44100;
            psxOpts.bank = std::make_shared<akseq::play::AkaoBank>(shopSong.value.bank);
            const std::vector<std::int16_t> psxPcm =
                akseq::play::renderPcm(shopSong.value.sequence, psxOpts, 1.5);
            int peak = 0;
            for (const std::int16_t s : psxPcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
            check(peak > 0, "Shop SEQ_4 baked AkaoBank renders non-zero PCM through play::Player");
          }
        }
        auto shopSfx = akseq::codec::wii::importBrsarSong(shopBrsar.value, 0);
        check(shopSfx.ok() && shopSfx.value.bankLabel.find("11 waves, 11 programs") != std::string::npos,
              "a Shop sound-effect document stays on the 11-program bank and its 11-wave archive");
        // THE NEGATIVE HALF OF THE OPEN-GROUP GATE (2026-12-07): the Shop is a Wii JAudio2 set too, and its
        // archive must NOT name a Mega Man title - otherwise every Wii set would be offered the button.
        const std::string shopBrsarName = akseq::codec::wii::wiiSetBrsarName(shopSet.value);
        std::string shopFlat;
        for (const char c : shopBrsarName) {
          if (std::isalnum(static_cast<unsigned char>(c))) {
            shopFlat += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          }
        }
        std::printf("  shop brsar member: %s\n", shopBrsarName.c_str());
        check(!shopBrsarName.empty() && shopFlat.find("rockman") == std::string::npos &&
                  shopFlat.find("megaman") == std::string::npos && shopFlat.find("mm9") == std::string::npos &&
                  shopFlat.find("mm10") == std::string::npos,
              "the Wii Shop archive does not name itself as a Mega Man title");
        // The Shop's documents are named `SEQ_<n>`, so none of them belongs to a channel group: the group
        // lookup must refuse by name rather than invent a group of one document.
        auto shopGroup = akseq::codec::wii::listBrsarGroup(shopBrsar.value, 4);
        check(!shopGroup.ok(), "a document whose name carries no channel suffix is refused as a group");
      }
    }
  }
  return failures == 0 ? 0 : 1;
}
