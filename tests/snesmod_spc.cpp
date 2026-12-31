// SNESMOD (Impulse Tracker -> Super Famicom SPC700) decoder / bank / bridge / hub-projection tests.
//
// Synthetic cases always run.  The real corpus is optional: the test exits 3 (SKIP) when
// AKSEQ_SNESMOD_DIR has no SNESMOD SPCs, like the other fixture-gated driver tests.

#include "akseq/codec/snes/snesmod_spc.h"
#include "akseq/codec/snes/snesmod_to_akao.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/chip/spu_adpcm.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/play/player.h"
#include "akseq/play/session_build.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    ++gFailures;
  }
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

double toneMagnitude(const std::vector<float>& audio, std::size_t begin, std::size_t end,
                     double frequency, double sampleRate) {
  if (begin >= end || end > audio.size() || sampleRate <= 0.0) return 0.0;
  const double pi = 3.14159265358979323846;
  const std::size_t count = end - begin;
  double real = 0.0;
  double imag = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double window =
        count > 1 ? 0.5 - 0.5 * std::cos(2.0 * pi * static_cast<double>(i) /
                                         static_cast<double>(count - 1))
                  : 1.0;
    const double angle = 2.0 * pi * frequency * static_cast<double>(begin + i) / sampleRate;
    real += static_cast<double>(audio[begin + i]) * window * std::cos(angle);
    imag += static_cast<double>(audio[begin + i]) * window * std::sin(angle);
  }
  return std::sqrt(real * real + imag * imag) / static_cast<double>(count);
}

int countCategory(const akseq::codec::akao::Sequence& sequence,
                  akseq::codec::akao::Category category) {
  int n = 0;
  for (const akseq::codec::akao::Track& track : sequence.tracks) {
    for (const akseq::codec::akao::Event& event : track.events) {
      if (event.category == category) ++n;
    }
  }
  return n;
}

bool hasMnemonic(const akseq::codec::akao::Sequence& sequence, const char* wanted) {
  for (const akseq::codec::akao::Track& track : sequence.tracks) {
    for (const akseq::codec::akao::Event& event : track.events) {
      if (event.mnemonic != nullptr && std::string_view(event.mnemonic) == wanted) return true;
    }
  }
  return false;
}

// Decode one bank row's SPU-ADPCM bytes. The row runs to the next distinct start or the section end,
// the same rule the Samples view uses.
std::vector<std::int16_t> bankRowDecodedPcm(const akseq::play::AkaoBank& bank, std::size_t row) {
  std::vector<std::int16_t> pcm;
  if (row >= bank.articulations.size()) return pcm;
  const akseq::play::AkaoArticulation& art = bank.articulations[row];
  const akseq::play::AkaoSampleCollection* coll = bank.collectionForArticulation(row);
  const std::uint8_t* bytes = coll ? coll->samples.data() : bank.samples.data();
  const std::size_t size = coll ? coll->samples.size() : bank.samples.size();
  const std::uint32_t dest = coll ? coll->spuDest : bank.spuDest;
  if (art.spuStart < dest) return pcm;
  const std::size_t offset = art.spuStart - dest;
  if (offset >= size) return pcm;
  std::size_t extent = size - offset;
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    if (i == row) continue;
    if (bank.collectionForArticulation(i) != coll) continue;
    const std::uint32_t other = bank.articulations[i].spuStart;
    if (other <= art.spuStart || other < dest) continue;
    extent = std::min<std::size_t>(extent, other - art.spuStart);
  }
  akseq::chip::spu::History history;
  for (std::size_t at = 0; at + akseq::chip::spu::kBlockBytes <= extent;
       at += akseq::chip::spu::kBlockBytes) {
    akseq::chip::spu::Block block;
    akseq::chip::spu::decodeBlock(bytes + offset + at, block, history);
    pcm.insert(pcm.end(), block.samples.begin(), block.samples.end());
  }
  return pcm;
}

// The peak absolute sample of one bank row. Zero means the row's bytes are absent or entirely silent.
int bankRowDecodedPeak(const akseq::play::AkaoBank& bank, std::size_t row) {
  const std::vector<std::int16_t> pcm = bankRowDecodedPcm(bank, row);
  int peak = 0;
  for (std::int16_t sample : pcm) peak = std::max(peak, std::abs(static_cast<int>(sample)));
  return peak;
}

}  // namespace

int main() {
  using namespace akseq::codec::snes;

  check(std::abs(snesModBpmFor(125, kSnesModModifiedTickNumerator) - 125.79) < 0.2,
        "timer law: modified numerator, tempo 125 -> about 125.8 BPM at 24 PPQN");
  check(std::abs(snesModBpmFor(250, kSnesModUpstreamTickNumerator) - 246.91) < 0.2,
        "timer law: upstream numerator, tempo 250 -> about 246.9 BPM");
  check(std::abs(snesModBpmFor(1, kSnesModModifiedTickNumerator) - 78.125) < 0.001,
        "timer law: DIV $4E00/$01 leaves a zero low byte, written as a 256-clock period (78.125 BPM)");
  check(std::abs(snesModBpmFor(255, kSnesModModifiedTickNumerator) - 256.41) < 0.05,
        "timer law: tempo 255 yields the 78-clock target (about 256.4 BPM)");
  check(snesModTempoAfterCommand(0x40, 0x00) == 0x50,
        "T00 is in the down branch and raises a tempo below the corpus $50 floor to $50");
  check(snesModTempoAfterCommand(0x50, 0x00) == 0x50,
        "T00 leaves a tempo at or above the floor unchanged");
  check(snesModTempoAfterCommand(0x63, 0x23) == 0x50,
        "Txx 0x20..0x4F becomes the $50 floor in the corpus driver");
  check(snesModTempoAfterCommand(0x63, 0x63) == 0x63,
        "T63 is kept when the driver's floor is $50");
  check(snesModTempoAfterCommand(0x63, 0xEF) == 0xEF,
        "TEF stays 0xEF; the driver has no 200 ceiling");
  check(snesModTempoAfterCommand(0x80, 0x13) == 0x83,
        "T10..T1F adds the low nibble to the current tempo");
  check(snesModTempoAfterCommand(0x55, 0x05) == 0x50,
        "T01..T0F subtracts with the $50 floor");
  check(snesModTempoAfterCommand(0x63, 0x63, 0x80) == 0x80,
        "a $80-floor driver build clamps T63 to $80");
  check(snesModTempoAfterCommand(0x85, 0x05, 0x80) == 0x80,
        "a $80-floor driver build subtracts with an $80 floor");
  check(snesModPitchSlideUnits(0x05, 0) == 0 && snesModPitchSlideUnits(0x05, 1) == 20,
        "E/F normal slide moves xx*4 on ticks > 0 only");
  check(snesModPitchSlideUnits(0xF5, 0) == 20 && snesModPitchSlideUnits(0xF5, 1) == 0,
        "fine E/F slide moves xy*4 on tick 0 only");
  check(snesModPitchSlideUnits(0xE5, 0) == 5 && snesModPitchSlideUnits(0xE5, 1) == 0,
        "extra-fine E/F slide moves xy units on tick 0 only");

  const std::filesystem::path corpus(AKSEQ_SNESMOD_DIR);
  const std::filesystem::path testSpc = corpus / "test.spc";
  if (!std::filesystem::exists(testSpc)) {
    std::fprintf(stderr, "SKIP: no SNESMOD fixture directory at %s\n", corpus.string().c_str());
    return 3;
  }

  {
    const std::vector<std::uint8_t> bytes = readFile(testSpc);
    const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
    check(song.ok(), "test.spc decodes as SNESMOD");
    if (song.ok()) {
      const SnesModSong& s = song.value;
      std::printf("test.spc: %zu tracks, %zu notes, %zu instruments\n", s.sequence.tracks.size(),
                  s.sequence.noteCount, s.instruments.size());
      for (const std::string& line : s.report) std::printf("  %s\n", line.c_str());
      check(s.sequence.tracks.size() == 8u, "SNESMOD is 8 channels");
      check(s.sequence.noteCount > 0u, "test.spc has notes");
      check(s.sequence.driver == akseq::codec::akao::SourceDriver::SnesMod,
            "SourceDriver::SnesMod is stamped");
      check(s.sequence.ppqn == kSnesModModelPpqn, "PPQN is 24");
      check(countCategory(s.sequence, akseq::codec::akao::Category::Note) > 0,
            "notes are Category::Note");
      check(hasMnemonic(s.sequence, "ProgramChange"), "instrument changes land as ProgramChange");
      check(hasMnemonic(s.sequence, "Volume"), "the computed GAIN value lands as Volume controls");

      // S07/S08 ("all voices") expand to one control event per voice.  test.spc has one S05
      // command; patch only that parameter in an in-memory copy and check the decoded fan-out.
      const std::vector<std::uint8_t> needle{0x88u, 0x13u, 0x05u};
      const auto found = std::search(bytes.begin() + 0x100, bytes.end(), needle.begin(), needle.end());
      check(found != bytes.end(), "test.spc contains the S05 cell used for the all-voices check");
      if (found != bytes.end()) {
        const std::size_t parameterIndex = static_cast<std::size_t>(found - bytes.begin()) + 2u;
        for (const std::uint8_t value : {std::uint8_t{7}, std::uint8_t{8}}) {
          std::vector<std::uint8_t> patched = bytes;
          patched[parameterIndex] = value;
          const akseq::base::Result<SnesModSong> allSong = decodeSnesModSpc(patched);
          check(allSong.ok(), "patched S0x module decodes");
          if (!allSong.ok()) continue;
          int onPerTrack[8] = {};
          int offPerTrack[8] = {};
          for (int tr = 0; tr < 8; ++tr) {
            for (const auto& ev : allSong->sequence.tracks[static_cast<std::size_t>(tr)].events) {
              if (ev.mnemonic == nullptr) continue;
              if (std::string_view(ev.mnemonic) == "PitchModOn") ++onPerTrack[tr];
              if (std::string_view(ev.mnemonic) == "PitchModOff") ++offPerTrack[tr];
            }
          }
          bool allEight = true;
          for (int tr = 0; tr < 8; ++tr) {
            allEight = allEight &&
                       (value == 7u ? onPerTrack[tr] > 0 : offPerTrack[tr] > 0);
          }
          check(allEight, value == 7u ? "S07 expands PMON-on to all eight voices"
                                      : "S08 expands PMON-off to all eight voices");
        }
      }
    }
  }

  {
    const std::vector<std::uint8_t> bytes = readFile(corpus / "firtest.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "firtest.spc decodes");
      if (song.ok()) {
        const SnesModSong& s = song.value;
        std::printf("firtest.spc: %zu notes, echo EDL %u EFB %d EVOL %d/%d EON 0x%02X\n",
                    s.sequence.noteCount, unsigned(s.echo.delay), int(s.echo.feedback),
                    int(s.echo.volumeLeft), int(s.echo.volumeRight), unsigned(s.echo.enableMask));
        for (const std::string& line : s.report) std::printf("  %s\n", line.c_str());
        check(s.echo.delay == 5u, "firtest header echo delay is 5");
        check(static_cast<int>(s.echo.feedback) == 80, "firtest header echo feedback is 0x50 (80)");
        check(s.echo.enableMask == 0x03u, "firtest header EON is channels 0 and 1");
        check(hasMnemonic(s.sequence, "SetZMode"), "firtest's S99/S97 ZMODE commands are preserved");
        check(hasMnemonic(s.sequence, "MasterVolume"), "firtest's ZMODE master-volume command lands");
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, s, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "firtest builds a playable bank: " + detail);
      }
    }
  }

  {
    const std::vector<std::uint8_t> bytes = readFile(corpus / "Completed" / "33_BOSS_SonicK_Sandopolis_1.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Sandopolis decodes");
      if (song.ok()) {
        const SnesModSong& s = song.value;
        std::printf("Sandopolis: %zu notes, wavetable=%d, ADSR commands=%d, envelopes=%d\n",
                    s.sequence.noteCount, int(s.wavetableCycleEnabled), int(s.hasAdsrCommands),
                    int(s.hasVolumeEnvelope));
        for (const std::string& line : s.report) std::printf("  %s\n", line.c_str());
        check(s.wavetableCycleEnabled, "Sandopolis S48 wavetable cycle flag is set");
        check(s.sequence.noteCount == 842u,
              "Sandopolis delayed notes stay single-started and Qxy adds its 5 retriggers (842 note starts)");
        check(hasMnemonic(s.sequence, "NoteCut") &&
                  hasMnemonic(s.sequence, "NoteDelay"),
              "Sandopolis carries SCx note-cut and SDx note-delay controls");
        {
          int cutsWithZeroVolume = 0;
          int cutsTotal = 0;
          for (const auto& track : s.sequence.tracks) {
            for (const auto& cut : track.events) {
              if (cut.mnemonic == nullptr || std::string_view(cut.mnemonic) != "NoteCut") continue;
              ++cutsTotal;
              for (const auto& volume : track.events) {
                if (volume.tick == cut.tick && volume.mnemonic != nullptr &&
                    std::string_view(volume.mnemonic) == "Volume" && volume.operandBytes >= 1 &&
                    volume.raw[0] == 0) {
                  ++cutsWithZeroVolume;
                  break;
                }
              }
            }
          }
          check(cutsTotal > 0 && cutsWithZeroVolume == cutsTotal,
                "every SCx cut carries a Volume-zero point at its cut tick");
          int delaysTotal = 0;
          int delayedNotesMatched = 0;
          for (const auto& track : s.sequence.tracks) {
            for (const auto& delay : track.events) {
              if (delay.mnemonic == nullptr || std::string_view(delay.mnemonic) != "NoteDelay" ||
                  delay.operandBytes < 1) {
                continue;
              }
              ++delaysTotal;
              const int delayTicks = delay.raw[0] & 0x0F;
              for (const auto& note : track.events) {
                if (note.tick == delay.tick + delayTicks && note.mnemonic != nullptr &&
                    std::string_view(note.mnemonic) == "Note") {
                  ++delayedNotesMatched;
                  break;
                }
              }
            }
          }
          check(delaysTotal > 0 && delayedNotesMatched == delaysTotal,
                "every SDx delay moves its note event to the delayed tick");
        }
        check(hasMnemonic(s.sequence, "WavetableCycle"), "S48 lands a WavetableCycle control");
        check(s.instruments[6].present && s.instruments[6].envelope.size() == 3u,
              "Sandopolis instrument 6 has its 3-node software envelope");
        check(s.instruments[16].present && s.instruments[16].sampleIndex == 0u,
              "Sandopolis instrument 16 selects wavetable sample 0");
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, s, nullptr, &detail);
        check(bank != nullptr, "Sandopolis builds a source-BRR bank: " + detail);
        if (bank != nullptr) {
          check(bank->pwmPulse.has_value(), "S48 wavetable song carries a PWM pulse model");
          if (bank->pwmPulse.has_value()) {
            const akseq::play::AkaoBank::PwmPulse& pulse = *bank->pwmPulse;
            check(pulse.frames.size() == 31u, "PWM has the CT 31 duty frames");
            check(pulse.dutyMin == 33.0 / 64.0 && pulse.dutyMax == 63.0 / 64.0,
                  "PWM duty range is CT's 33/64..63/64");
            check(pulse.lfoHz == 3.048 && pulse.updateHz == 60.0988,
                  "PWM rate law is CT's 3.048 Hz triangle / 60.0988 Hz update");
            check(pulse.attackBytes == 16u && pulse.loopAddress == pulse.startAddress + 16u,
                  "PWM row has CT's one-block attack and loop");
          }
          check(bank->programMap.size() >= 17u && bank->programMap[16] >= 0,
                "Sandopolis instrument 16 maps to a playable row");
          if (bank->programMap.size() >= 17u && bank->programMap[16] >= 0) {
            const std::size_t pwmRow = static_cast<std::size_t>(bank->programMap[16]);
            check(pwmRow < bank->articulationNames.size() &&
                      bank->articulationNames[pwmRow].find("PWM pulse") != std::string::npos,
                  "instrument 16 maps to the PWM pulse row");
          }
          check(bank->articulations.size() >= 16u && !bank->samples.empty() &&
                    bank->programMapIsSourceDialect,
                "bank carries every source-BRR sample row and the source instrument map");
          bool anySlotted = false;
          for (const akseq::play::AkaoArticulation& art : bank->articulations) {
            if (art.sourceDirSlot != 0xFFFFu) anySlotted = true;
          }
          check(anySlotted, "rows record their S-DSP DIR slot for the native engine");

          // THE HUB PROJECTION: eight tracks, the tracker's own volume/fade/envelope lanes, the S-DSP echo
          // state, and the measured timer law.
          akseq::hub::DocumentProjectionOptions hubOptions;
          hubOptions.sourceDriver = "snesmod";
          hubOptions.sourceName = "Sandopolis";
          hubOptions.loopStartTick = s.loopStartTick;
          hubOptions.loopEndTick = s.loopEndTick;
          hubOptions.loopKind = akseq::hub::HubLoopKind::Infinite;
          const akseq::hub::DocumentProjectionResult projected =
              akseq::hub::projectDocument(s.sequence, bank.get(), hubOptions);
          check(projected.projected, "Sandopolis projects into the hub");
          if (projected.projected) {
            const akseq::hub::HubScore& score = projected.score;
            check(score.tracks.size() == 8u, "hub score has 8 tracks");
            check(score.timing.ticksPerQuarter == 24, "hub keeps the 24 PPQN tracker grid");
            check(!score.timing.tempoMap.empty() && std::abs(score.timing.tempoMap.front().bpm - 140.845) < 0.2,
                  "hub tempo uses the measured timer law (tempo 140 -> about 140.85 BPM)");
            check(score.timing.loop.kind == akseq::hub::HubLoopKind::Infinite &&
                      score.timing.loop.startTick == 768 && score.timing.loop.endTick == 3072,
                  "hub carries the playlist loop (Bxx jump to sequence position 2 at tick 768)");
            std::size_t hubNotes = 0;
            std::size_t volumeControls = 0;
            std::size_t programChanges = 0;
            std::size_t envelopeLanes = 0;
            for (const akseq::hub::HubTrack& track : score.tracks) {
              hubNotes += track.notes.size();
              envelopeLanes += track.envelopes.size();
              programChanges += track.programs.size();
              for (const akseq::hub::HubControlPoint& point : track.controls) {
                if (point.param == akseq::hub::HubLevelParam::Volume) ++volumeControls;
              }
              for (const akseq::hub::HubNote& note : track.notes) {
                check(note.velocity == 1.0, "SNESMOD hub notes carry the fixed velocity 1.0");
              }
            }
            check(hubNotes == static_cast<std::size_t>(s.sequence.noteCount) && hubNotes > 0,
                  "hub projects every decoded note");
            check(volumeControls > 100, "the driver's software GAIN chain lands as Volume controls");
            check(programChanges > 0, "instrument changes resolve to hub program changes");
            check(envelopeLanes > 0, "bank rows seed the hub ADSR envelope lane");
            check(score.echo.has_value(), "the module header echo becomes HubEchoState");
            if (score.echo.has_value()) {
              check(score.echo->delayUnits16Ms == 4, "echo delay is the module header's EDL 4");
              check(score.echo->feedbackSigned == 70, "echo feedback is the module header's signed EFB 70");
            }
          }

          // THE PLAYBACK BRIDGE: AKAO-shaped events with the bank's row numbers, tempo in 0xE8 periods,
          // Volume as Expression and the PWM row reachable through the program map.
          akseq::codec::snes::SnesModTargetOptions bridgeOptions;
          bridgeOptions.programMap = bank->programMap;
          const akseq::codec::snes::SnesModTargetSong bridged =
              akseq::codec::snes::snesModToAkao(s.sequence, bridgeOptions);
          const bool kickRowMapped =
              bank->programMap.size() > 0 && bank->programMap[0] >= 0 &&
              static_cast<std::size_t>(bank->programMap[0]) < bank->articulationNames.size() &&
              bank->articulationNames[static_cast<std::size_t>(bank->programMap[0])] == "Sample 15" &&
              bankRowDecodedPeak(*bank, static_cast<std::size_t>(bank->programMap[0])) > 300;
          check(kickRowMapped, "Sandopolis kick instrument 0 maps to the audible sample-15 row");
          check(bridged.sequence.driver == akseq::codec::akao::SourceDriver::Akao,
                "bridge lands an AKAO-shaped sequence for the Player");
          if (bridged.sequence.tracks.size() > 0) {
            bool saw132 = false, saw198 = false, saw204 = false, saw210 = false, saw228 = false,
                 saw384 = false;
            int slurTuning = 0;
            for (const auto& ev : bridged.sequence.tracks[0].events) {
              if (ev.mnemonic == nullptr) continue;
              const std::string_view mn(ev.mnemonic);
              if (mn == "Tuning" && ev.tick >= 132 && ev.tick < 198) ++slurTuning;
              if (mn != "Note") continue;
              if (ev.tick == 132) saw132 = true;
              if (ev.tick == 198) saw198 = true;
              if (ev.tick == 204) saw204 = true;
              if (ev.tick == 210) saw210 = true;
              if (ev.tick == 228) saw228 = true;
              if (ev.tick == 384) saw384 = true;
            }
            check(!saw132 && slurTuning > 0 && saw198 && saw204 && saw210 && saw228 && saw384,
                  "Sandopolis channel 1 starts the effect-inactive notes after its Gxx row, while the G-active rows remain slurs");
          }
          check(bridged.sequence.tracks.size() == 8u, "bridge keeps 8 tracks");
          check(bridged.sequence.noteCount == s.sequence.noteCount, "bridge keeps the note count");
          bool sawProgram = false, sawExpression = false, sawPan = false, sawTempo = false;
          bool sawPwmProgram = false;
          bool ordered = true;
          const std::int32_t pwmRow = bank->programMap.size() >= 17u ? bank->programMap[16] : -1;
          for (const akseq::codec::akao::Track& track : bridged.sequence.tracks) {
            std::int32_t lastTick = -1;
            for (const akseq::codec::akao::Event& event : track.events) {
              if (event.tick < lastTick) ordered = false;
              lastTick = event.tick;
              const std::string_view mn = event.mnemonic != nullptr ? event.mnemonic : "";
              if (mn == "ProgramChange") {
                sawProgram = true;
                if (pwmRow >= 0 && event.operand == pwmRow) sawPwmProgram = true;
              }
              if (mn == "Expression") sawExpression = true;
              if (mn == "Pan") sawPan = true;
              if (mn == "Tempo" && event.category == akseq::codec::akao::Category::Tempo) sawTempo = true;
            }
            check(!track.events.empty() &&
                      track.events.back().category == akseq::codec::akao::Category::End,
                  "bridge track ends with an AKAO End event");
          }
          check(ordered, "bridge events stay in nondecreasing tick order");
          check(sawProgram && sawExpression && sawPan && sawTempo,
                "bridge emits ProgramChange / Expression / Pan / Tempo");
          check(sawPwmProgram, "bridge routes an S48 instrument to the PWM pulse row");

          // THE PLAYER PATH MUST ACTUALLY SOUND.  The user reported "no sound upon playback" while the
          // samples auditioned: render the bridged sequence against the bridged bank and demand a non-zero
          // signal, so a silent bridge (wrong program map, all-zero Volume lane, missing notes) fails here.
          {
            const std::shared_ptr<const akseq::play::AkaoBank> playerBank =
                akseq::play::bankForBridgedAkao(*bank, false);
            akseq::play::PlayerOptions options;
            options.sampleRate = 44100;
            options.bank = playerBank;
            options.loop = true;
            options.hardwareVoices = 8;
            options.snesEchoFromModel = true;
            options.pitchRange = akseq::play::PitchRange::WrapSnes;
            akseq::play::Player player(bridged.sequence, options);
            std::vector<std::int16_t> pcm(44100u * 2u * 2u, 0);
            player.render(pcm.data(), 44100u * 2u);
            std::int32_t peak = 0;
            for (std::int16_t sample : pcm) peak = std::max(peak, std::abs(static_cast<int>(sample)));
            std::printf("Sandopolis Player render peak: %d\n", static_cast<int>(peak));
            check(peak > 300, "bridged SNESMOD Player render is audible (not silent)");
            {
              akseq::play::Player solo(bridged.sequence, options);
              solo.setMutedTracks(0xFFull ^ (1ull << 5));
              std::vector<std::int16_t> kickPcm(44100u * 2u * 2u, 0);
              solo.render(kickPcm.data(), 44100u * 2u);
              std::int32_t kickPeak = 0;
              double kickEnergy = 0.0;
              for (std::int16_t sample : kickPcm) {
                kickPeak = std::max(kickPeak, std::abs(static_cast<int>(sample)));
                kickEnergy += static_cast<double>(sample) * sample;
              }
              check(kickPeak > 300 && kickEnergy > 0.0,
                    "the kick track renders through the bridged Player");
            }
          }

          // A SYNTHETIC ADSR / ECHO MZ COMMAND SEQUENCE: M80-FF and Zxx must produce hub ADSR lanes from the
          // raw S-DSP registers, EchoVolume must produce an EVOL automation point, and EchoOn must reach
          // the per-track ReverbSend lane.
          akseq::codec::akao::Sequence synth;
          synth.driver = akseq::codec::akao::SourceDriver::SnesMod;
          synth.ppqn = 24;
          synth.snesEcho.present = true;
          synth.snesEcho.delay = 3;
          synth.snesEcho.feedback = static_cast<std::uint8_t>(static_cast<std::int8_t>(-90));
          synth.snesEcho.volume = 40;
          synth.snesEcho.enabled = true;
          synth.snesEcho.routingMask = 1;
          synth.snesEcho.source = "synthetic ADSR test";
          synth.tracks.resize(1);
          auto& events = synth.tracks[0].events;
          auto addControl = [&](std::int32_t tick, std::uint8_t opcode, const char* mnemonic,
                                std::initializer_list<std::uint8_t> raw) {
            akseq::codec::akao::Event e;
            e.tick = tick;
            e.opcode = opcode;
            e.category = akseq::codec::akao::Category::Control;
            e.mnemonic = mnemonic;
            e.operandBytes = static_cast<std::uint8_t>(raw.size());
            std::size_t i = 0;
            for (std::uint8_t value : raw) {
              if (i < 3u) e.raw[i++] = value;
            }
            if (e.operandBytes >= 1u) e.operand = e.raw[0];
            events.push_back(e);
          };
          addControl(0, 0xA1u, "ProgramChange", {0u});
          addControl(0, 0xB1u, "Adsr1", {0x8Fu});
          addControl(0, 0xBDu, "Adsr2", {0xE0u});
          addControl(0, 0xAAu, "Pan", {64u});
          addControl(0, 0xA8u, "Volume", {100u});
          addControl(0, 0xC2u, "EchoOn", {1u});
          addControl(0, 0xC5u, "EchoVolume", {0xE8u, 0x18u});
          akseq::codec::akao::Event synthNote;
          synthNote.tick = 0;
          synthNote.opcode = 0x01u;
          synthNote.category = akseq::codec::akao::Category::Note;
          synthNote.mnemonic = "Note";
          synthNote.operandBytes = 1;
          synthNote.raw[0] = 60;
          synthNote.operand = 60;
          synthNote.key = 72;
          synthNote.deltaTime = 24;
          synthNote.duration = 24;
          events.push_back(synthNote);
          synth.tracks[0].endTick = 24;

          akseq::hub::DocumentProjectionOptions synthOptions;
          synthOptions.sourceDriver = "snesmod";
          const akseq::hub::DocumentProjectionResult synthProjected =
              akseq::hub::projectDocument(synth, bank.get(), synthOptions);
          check(synthProjected.projected, "synthetic ADSR/echo document projects");
          if (synthProjected.projected && !synthProjected.score.tracks.empty()) {
            const akseq::hub::HubTrack& track = synthProjected.score.tracks[0];
            check(!track.envelopes.empty(), "Adsr1 + Adsr2 upsert a hub ADSR envelope lane");
            if (!track.envelopes.empty()) {
              const akseq::hub::HubAdsrLane& lane = track.envelopes.front();
              check(lane.attackSeconds > 0.0 && lane.decaySeconds >= 0.0 && lane.sustainLevel > 0.0 &&
                        lane.releaseSeconds > 0.0,
                    "the ADSR lane carries the S-DSP register times");
            }
            check(track.notes.size() == 1u && std::abs(track.notes.front().pitch - 72.0) < 1e-6 &&
                      track.notes.front().velocity == 1.0,
                  "synthetic note keeps its key and fixed velocity");
            bool sawVolume = false, sawSynthPan = false, sawReverb = false, sawEchoVolume = false;
            for (const akseq::hub::HubControlPoint& point : track.controls) {
              if (point.param == akseq::hub::HubLevelParam::Volume &&
                  std::abs(point.value - 100.0 / 127.0) < 1e-6) {
                sawVolume = true;
              }
              if (point.param == akseq::hub::HubLevelParam::Pan && std::abs(point.value - 1.0 / 127.0) < 0.02) {
                sawSynthPan = true;
              }
              if (point.param == akseq::hub::HubLevelParam::ReverbSend && point.value == 1.0) {
                sawReverb = true;
              }
            }
            check(sawVolume && sawSynthPan && sawReverb,
                  "Volume, Pan and EchoOn reach the hub control lanes");
            check(synthProjected.score.echo.has_value(), "synthetic header echo becomes HubEchoState");
            if (synthProjected.score.echo.has_value()) {
              const akseq::hub::HubEchoState& echo = *synthProjected.score.echo;
              check(echo.delayUnits16Ms == 3 && echo.feedbackSigned == -90,
                    "header echo keeps EDL and the signed EFB");
              check(echo.volumePoints.size() == 1u && echo.volumePoints.front().tick == 0,
                    "an EchoVolume command lands as an EVOL automation point");
              if (!echo.volumePoints.empty()) {
                sawEchoVolume = std::abs(echo.volumePoints.front().volume - 24.0 / 127.0) < 0.02;
              }
            }
            check(sawEchoVolume, "EchoVolume automation carries the signed-EVOL magnitude (24/127)");
          }
        }
      }
    }
  }

  {
    const std::vector<std::uint8_t> bytes = readFile(corpus / "sdrel.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "sdrel.spc decodes");
      if (song.ok()) {
        std::printf("sdrel.spc: %zu notes, noise=%d\n", song->sequence.noteCount,
                    int(song->hasNoise));
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "sdrel.spc builds a playable bank: " + detail);
        int noiseOn = 0;
        int noiseOff = 0;
        int noiseClock = 0;
        for (const auto& trk : song->sequence.tracks) {
          for (const auto& ev : trk.events) {
            if (ev.mnemonic == nullptr) continue;
            const std::string_view mn = ev.mnemonic;
            if (mn == "NoiseOn") ++noiseOn;
            else if (mn == "NoiseOff") ++noiseOff;
            else if (mn == "NoiseClock") ++noiseClock;
          }
        }
        std::printf("sdrel.spc events: NoiseOn=%d NoiseOff=%d NoiseClock=%d\n", noiseOn, noiseOff,
                    noiseClock);
        check(noiseOn > 0, "S09 lands a standard NoiseOn event (S09 enables NON on this channel)");
        check(noiseClock > 0, "S1x/S2x noise frequency lands a standard NoiseClock event");
        akseq::hub::DocumentProjectionOptions noiseOptions;
        noiseOptions.sourceDriver = "snesmod";
        const akseq::hub::DocumentProjectionResult noiseProjected =
            akseq::hub::projectDocument(song->sequence, bank.get(), noiseOptions);
        check(noiseProjected.projected, "sdrel hub projects");
        check(noiseProjected.score.noise.has_value(), "sdrel carries a hub S-DSP noise state");
        if (noiseProjected.score.noise.has_value()) {
          const akseq::hub::HubNoiseState& noise = *noiseProjected.score.noise;
          std::printf("sdrel.spc noise lane: mask %u (%zu point(s)), clock %u (%zu point(s))\n",
                      unsigned(noise.voiceMask), noise.maskPoints.size(), unsigned(noise.clock),
                      noise.clockPoints.size());
          check(!noise.clockPoints.empty(), "the noise frequency command lands a clock point");
        }
        {
          // S09 is the polarity gate.  The IT pattern has S09 on channel 4 at row 0, a note on
          // channel 4 at row 3, and S2F..S21 over the following rows.  Our render must keep sounding
          // noise-like energy after the note's own short envelope, as the spcplay reference does
          // (its noise runs for the whole 186-second capture).  Reset the hub noise lane for the
          // control render; the two renders must differ.
          const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
              akseq::codec::snes::loadSpc(bytes);
          if (loaded.ok() && noiseProjected.score.noise.has_value() && bank != nullptr) {
            akseq::play::SdspSessionRequest request;
            request.plan.hubCarrier = &noiseProjected.score;
            request.plan.bank = bank.get();
            request.plan.sourceDriverId = "snesmod";
            request.material.aram = loaded.value.aram;
            request.material.directoryPage = song->probe.directoryPage;
            request.material.dspRegisters.assign(loaded.value.dsp.begin(), loaded.value.dsp.end());
            request.sampleRate = 44100.0;
            request.targetDriverId = "snesmod";
            akseq::play::SdspSessionBuild withNoise = akseq::play::buildSdspSession(request);
            akseq::hub::HubScore withoutNoiseScore = noiseProjected.score;
            withoutNoiseScore.noise.reset();
            request.plan.hubCarrier = &withoutNoiseScore;
            akseq::play::SdspSessionBuild withoutNoise = akseq::play::buildSdspSession(request);
            check(withNoise.refusal.empty(), "sdrel noise session builds: " + withNoise.refusal);
            check(withoutNoise.refusal.empty(),
                  "sdrel no-noise control session builds: " + withoutNoise.refusal);
            if (withNoise.renderer != nullptr && withoutNoise.renderer != nullptr) {
              constexpr std::size_t kFrames = 44100u * 4u;
              std::vector<float> leftA(kFrames, 0.0f), rightA(kFrames, 0.0f);
              std::vector<float> leftB(kFrames, 0.0f), rightB(kFrames, 0.0f);
              withNoise.renderer->render(leftA.data(), rightA.data(), kFrames);
              withoutNoise.renderer->render(leftB.data(), rightB.data(), kFrames);
              double diffEnergy = 0.0;
              double tailEnergyA = 0.0;
              const std::size_t tail = 44100u * 2u;
              for (std::size_t i = 0; i < kFrames; ++i) {
                const double dl = static_cast<double>(leftA[i] - leftB[i]);
                const double dr = static_cast<double>(rightA[i] - rightB[i]);
                diffEnergy += dl * dl + dr * dr;
                if (i >= tail) {
                  tailEnergyA += static_cast<double>(leftA[i]) * leftA[i] +
                                 static_cast<double>(rightA[i]) * rightA[i];
                }
              }
              const double diffRms = std::sqrt(diffEnergy / static_cast<double>(kFrames * 2u));
              const double tailRmsA =
                  std::sqrt(tailEnergyA / static_cast<double>((kFrames - tail) * 2u));
              std::printf("sdrel noise render: difference RMS=%.6f, tail RMS=%.6f\n", diffRms,
                          tailRmsA);
              check(diffRms > 1e-4, "sdrel's S09 noise lane changes the native render");
              check(tailRmsA > 1e-4, "sdrel's S09 noise remains audible after the short note tail");
            }
          }
        }
      }
    }
  }

  {
    // S-DSP NOISE GENERATOR, POSITIVE CASE: Lava Reef's Super SNESMOD driver enables NON on voices early
    // (NoiseOn at tick 22) and sweeps FLG.NCK.  Render the same snapshot twice through the native session, with and
    // without the hub noise lane; the noise lane must CHANGE the audio (a wiring that only decoded the
    // events but never reached the engine would leave the two renders identical).
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "34_BOSS_SonicK_Lava_Reef_1.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Lava Reef decodes");
      if (song.ok()) {
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "Lava Reef builds a playable bank: " + detail);
        akseq::hub::DocumentProjectionOptions options;
        options.sourceDriver = "snesmod";
        const akseq::hub::DocumentProjectionResult projected =
            akseq::hub::projectDocument(song.value.sequence, bank.get(), options);
        check(projected.projected, "Lava Reef projects into the hub");
        check(projected.score.noise.has_value(), "Lava Reef carries a hub S-DSP noise state");
        if (projected.score.noise.has_value()) {
          const akseq::hub::HubNoiseState& noise = *projected.score.noise;
          std::printf("Lava Reef noise lane: initial mask %u clock %u; %zu mask point(s), %zu clock point(s)",
                      unsigned(noise.voiceMask), unsigned(noise.clock), noise.maskPoints.size(),
                      noise.clockPoints.size());
          if (!noise.maskPoints.empty()) {
            std::printf(", first mask tick %d -> %u", noise.maskPoints.front().tick,
                        unsigned(noise.maskPoints.front().voiceMask));
          }
          if (!noise.clockPoints.empty()) {
            std::printf(", first clock tick %d -> %u", noise.clockPoints.front().tick,
                        unsigned(noise.clockPoints.front().clock));
          }
          std::printf("\n");
          check(!noise.maskPoints.empty(), "the song's NoiseOn commands land NON mask points");
          check(!noise.clockPoints.empty(), "the song's noise clock commands land FLAG.NCK points");
        }
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
        if (loaded.ok() && bank != nullptr) {
          akseq::play::SdspSessionRequest request;
          request.plan.document = &song.value.sequence;
          request.plan.bank = bank.get();
          request.plan.sourceDriverId = "snesmod";
          request.material.aram = loaded.value.aram;
          request.material.directoryPage = song.value.probe.directoryPage;
          request.material.dspRegisters.assign(loaded.value.dsp.begin(), loaded.value.dsp.end());
          request.sampleRate = 44100.0;
          request.targetDriverId = "snesmod";
          const akseq::play::SdspSessionBuild withNoise = akseq::play::buildSdspSession(request);
          check(withNoise.refusal.empty(), "Lava Reef noise session builds: " + withNoise.refusal);
          akseq::hub::HubScore withoutNoiseScore = projected.score;
          withoutNoiseScore.noise.reset();
          akseq::play::SdspSessionRequest noNoiseRequest = request;
          noNoiseRequest.plan.document = nullptr;
          noNoiseRequest.plan.hubCarrier = &withoutNoiseScore;
          const akseq::play::SdspSessionBuild withoutNoise =
              akseq::play::buildSdspSession(noNoiseRequest);
          check(withoutNoise.refusal.empty(),
                "Lava Reef no-noise control session builds: " + withoutNoise.refusal);
          if (withNoise.renderer != nullptr && withoutNoise.renderer != nullptr) {
            constexpr std::size_t kFrames = 44100u * 8u;
            std::vector<float> leftA(kFrames, 0.0f), rightA(kFrames, 0.0f);
            std::vector<float> leftB(kFrames, 0.0f), rightB(kFrames, 0.0f);
            withNoise.renderer->render(leftA.data(), rightA.data(), kFrames);
            withoutNoise.renderer->render(leftB.data(), rightB.data(), kFrames);
            double diffEnergy = 0.0;
            float peakA = 0.0f, peakB = 0.0f;
            for (std::size_t i = 0; i < kFrames; ++i) {
              peakA = std::max(peakA, std::max(std::abs(leftA[i]), std::abs(rightA[i])));
              peakB = std::max(peakB, std::max(std::abs(leftB[i]), std::abs(rightB[i])));
              const double dl = static_cast<double>(leftA[i] - leftB[i]);
              const double dr = static_cast<double>(rightA[i] - rightB[i]);
              diffEnergy += dl * dl + dr * dr;
            }
            const double diffRms = std::sqrt(diffEnergy / static_cast<double>(kFrames * 2u));
            std::printf("Lava Reef noise render: peak with=%.5f without=%.5f; difference RMS=%.6f\n",
                        static_cast<double>(peakA), static_cast<double>(peakB), diffRms);
            check(peakA > 0.0005f, "Lava Reef native render is audible");
            check(diffRms > 1e-4, "the S-DSP noise generator changes the Lava Reef audio");
          }
        }
      }
    }
  }

  {
    // A REAL SONG WITH THE DRIVER'S Zxx SUSTAIN-RATE/LEVEL COMMANDS (ADSR2): the decoder must flag it
    // rather than leave every Zxx to the ZMODE special-feature path.
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "16_BOSS_Sonic2_Mystic_Cave.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Sonic 2 Mystic Cave decodes");
      if (song.ok()) {
        std::printf("Mystic Cave: %zu notes, ADSR commands=%d, echo commands=%d\n",
                    song->sequence.noteCount, int(song->hasAdsrCommands), int(song->hasEchoCommands));
        check(song->hasAdsrCommands, "Mystic Cave's Zxx ADSR2 commands are recognised");
        check(hasMnemonic(song->sequence, "Adsr2"), "Zxx lands an Adsr2 control event");
        check(song->sequence.noteCount == 1278u,
              "Mystic Cave delayed notes land once (1278 audible note starts)");
        check(hasMnemonic(song->sequence, "Glissando") &&
                  hasMnemonic(song->sequence, "NoteDelay") &&
                  hasMnemonic(song->sequence, "NoteCut"),
              "Mystic Cave carries Gxx slurs, SDx delays and SCx cuts");
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "Mystic Cave builds a playable bank: " + detail);
        if (bank != nullptr) {
          akseq::hub::DocumentProjectionOptions options;
          options.sourceDriver = "snesmod";
          const akseq::hub::DocumentProjectionResult projected =
              akseq::hub::projectDocument(song->sequence, bank.get(), options);
          check(projected.projected, "Mystic Cave projects into the hub");
          std::size_t totalSlides = 0;
          for (const auto& track : projected.score.tracks) totalSlides += track.slides.size();
          std::printf("Mystic Cave hub pitch slides: %zu\n", totalSlides);
          check(totalSlides > 100, "Mystic Cave's Gxx slurs reach the hub pitch-slide lane");
        }
      }
    }
  }

  {
    // S05-S08 (PMON): Sonic Boom's Super SNESMOD driver toggles the pitch-modulation register.  The
    // native S-DSP engine used to read PMON only once from the all-zero snapshot, so these changes
    // vanished.  The hub lane must carry the mask changes, and the engine must sound a different mix
    // when the lane is present.
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "21_BOSS_SonicCD_Sonic_Boom.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Sonic Boom decodes");
      if (song.ok()) {
        int pmonEvents = 0;
        for (std::size_t ti = 0; ti < song->sequence.tracks.size(); ++ti) {
          for (const auto& ev : song->sequence.tracks[ti].events) {
            if (ev.mnemonic == nullptr) continue;
            const std::string_view mn = ev.mnemonic;
            if (mn == "PitchModOn" || mn == "PitchModOff") {
              ++pmonEvents;
            }
          }
        }
        check(pmonEvents > 0, "S05-S08 land PitchModOn/Off control events");
        check(hasMnemonic(song->sequence, "MuteChannel") &&
                  hasMnemonic(song->sequence, "UnmuteChannel"),
              "Sonic Boom's S92/S93 land MuteChannel and UnmuteChannel controls");
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "Sonic Boom builds a playable bank: " + detail);
        akseq::hub::DocumentProjectionOptions options;
        options.sourceDriver = "snesmod";
        const akseq::hub::DocumentProjectionResult projected =
            akseq::hub::projectDocument(song->sequence, bank.get(), options);
        check(projected.projected, "Sonic Boom projects into the hub");
        if (projected.score.pitchModulation.has_value()) {
          const akseq::hub::HubPitchModState& pmon = *projected.score.pitchModulation;
          std::printf("Sonic Boom PMON lane: mask %u, %zu point(s)\n", unsigned(pmon.voiceMask),
                      pmon.maskPoints.size());
          check(!pmon.maskPoints.empty(), "S05-S08 become hub PMON mask points");
          std::string jsonError;
          const auto json = akseq::hub::hubScoreToJson(projected.score, &jsonError);
          const auto reparsed = json ? akseq::hub::hubScoreFromJson(*json, &jsonError) : std::nullopt;
          check(reparsed.has_value() && reparsed->pitchModulation.has_value() &&
                    reparsed->pitchModulation->maskPoints.size() == pmon.maskPoints.size(),
                "the hub PMON lane survives a hub JSON round trip");
        } else {
          check(false, "Sonic Boom carries a hub PMON state");
        }
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
        if (loaded.ok() && bank != nullptr) {
          akseq::play::SdspSessionRequest request;
          request.plan.hubCarrier = &projected.score;
          request.plan.bank = bank.get();
          request.plan.sourceDriverId = "snesmod";
          request.material.aram = loaded.value.aram;
          request.material.directoryPage = song->probe.directoryPage;
          request.material.dspRegisters.assign(loaded.value.dsp.begin(), loaded.value.dsp.end());
          request.sampleRate = 44100.0;
          request.targetDriverId = "snesmod";
          akseq::play::SdspSessionBuild withPmon = akseq::play::buildSdspSession(request);
          akseq::hub::HubScore withoutPmonScore = projected.score;
          withoutPmonScore.pitchModulation.reset();
          request.plan.hubCarrier = &withoutPmonScore;
          akseq::play::SdspSessionBuild withoutPmon = akseq::play::buildSdspSession(request);
          check(withPmon.refusal.empty(), "Sonic Boom PMON session builds: " + withPmon.refusal);
          check(withoutPmon.refusal.empty(),
                "Sonic Boom no-PMON control session builds: " + withoutPmon.refusal);
          if (withPmon.renderer != nullptr && withoutPmon.renderer != nullptr) {
            constexpr std::size_t kFrames = 44100u * 8u;
            std::vector<float> leftA(kFrames, 0.0f), rightA(kFrames, 0.0f);
            std::vector<float> leftB(kFrames, 0.0f), rightB(kFrames, 0.0f);
            withPmon.renderer->render(leftA.data(), rightA.data(), kFrames);
            withoutPmon.renderer->render(leftB.data(), rightB.data(), kFrames);
            double diffEnergy = 0.0;
            for (std::size_t i = 0; i < kFrames; ++i) {
              const double dl = static_cast<double>(leftA[i] - leftB[i]);
              const double dr = static_cast<double>(rightA[i] - rightB[i]);
              diffEnergy += dl * dl + dr * dr;
            }
            const double diffRms = std::sqrt(diffEnergy / static_cast<double>(kFrames * 2u));
            std::printf("Sonic Boom PMON render: difference RMS=%.6f\n", diffRms);
            check(diffRms > 1e-4, "the dynamic PMON lane changes the native render");
          }
        }
      }
    }
  }

  {
    // S92/S93 MUTE + PMON TOGETHER: Continue Earned mutes tracks 2/4/6 with S92 and enables PMON on
    // tracks 3/5/7 with S05.  The muted modulator voices must still feed PMON (the S-DSP takes the
    // pre-volume envelope output), otherwise the carriers have no modulation and the audio is
    // identical with the PMON lane removed.
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "12_BOSS_Sonic123K_Continue_Earned.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Continue Earned decodes");
      if (song.ok()) {
        check(hasMnemonic(song->sequence, "MuteChannel"),
              "S92 lands a MuteChannel control");
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(),
              "Continue Earned builds a playable bank: " + detail);
        akseq::hub::DocumentProjectionOptions options;
        options.sourceDriver = "snesmod";
        const akseq::hub::DocumentProjectionResult projected =
            akseq::hub::projectDocument(song->sequence, bank.get(), options);
        check(projected.projected, "Continue Earned projects into the hub");
        if (projected.score.tracks.size() > 7) {
          std::size_t detunedNoteStarts = 0;
          std::size_t matchedDetuneSlides = 0;
          for (std::size_t ti : {std::size_t{4}, std::size_t{5}, std::size_t{6}, std::size_t{7}}) {
            for (const auto& note : projected.score.tracks[ti].notes) {
              ++detunedNoteStarts;
              for (const auto& slide : projected.score.tracks[ti].slides) {
                if (slide.tick == note.startTick &&
                    std::abs(slide.endPitch - (note.pitch - 4.0 / 64.0)) < 1e-4) {
                  ++matchedDetuneSlides;
                  break;
                }
              }
            }
          }
          check(detunedNoteStarts == 40 && matchedDetuneSlides == detunedNoteStarts,
                "Continue Earned re-applies EF1's -4/64-semitone detune at every note start");
        }
        check(projected.score.pitchModulation.has_value(),
              "Continue Earned carries a hub PMON state");
        if (projected.score.pitchModulation.has_value()) {
          const auto& pmon = *projected.score.pitchModulation;
          std::uint8_t tickZeroMask = 0;
          for (const auto& point : pmon.maskPoints) {
            if (point.tick == 0) tickZeroMask = point.voiceMask;
          }
          check(!pmon.maskPoints.empty() && pmon.maskPoints.front().tick == 0 &&
                    (tickZeroMask & 0xA8u) == 0xA8u,
                "S05 on tracks 3/5/7 lands PMON bits 3/5/7 at tick zero");
        }
        int mutedVolumeZero = 0;
        for (std::size_t ti : {std::size_t{2}, std::size_t{4}, std::size_t{6}}) {
          if (ti >= projected.score.tracks.size()) continue;
          for (const auto& control : projected.score.tracks[ti].controls) {
            if (control.param == akseq::hub::HubLevelParam::Volume && control.value == 0.0) {
              ++mutedVolumeZero;
              break;
            }
          }
        }
        check(mutedVolumeZero == 3, "S92 zeroes the three muted tracks' Volume lanes");
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
        if (loaded.ok() && bank != nullptr) {
          akseq::play::SdspSessionRequest request;
          request.plan.hubCarrier = &projected.score;
          request.plan.bank = bank.get();
          request.plan.sourceDriverId = "snesmod";
          request.material.aram = loaded.value.aram;
          request.material.directoryPage = song->probe.directoryPage;
          request.material.dspRegisters.assign(loaded.value.dsp.begin(), loaded.value.dsp.end());
          request.sampleRate = 44100.0;
          request.targetDriverId = "snesmod";
          akseq::play::SdspSessionBuild withPmon = akseq::play::buildSdspSession(request);
          akseq::hub::HubScore withoutPmonScore = projected.score;
          withoutPmonScore.pitchModulation.reset();
          request.plan.hubCarrier = &withoutPmonScore;
          akseq::play::SdspSessionBuild withoutPmon = akseq::play::buildSdspSession(request);
          check(withPmon.refusal.empty(), "Continue Earned PMON session builds: " + withPmon.refusal);
          check(withoutPmon.refusal.empty(),
                "Continue Earned no-PMON control session builds: " + withoutPmon.refusal);
          if (withPmon.renderer != nullptr && withoutPmon.renderer != nullptr) {
            constexpr std::size_t kFrames = 44100u * 8u;
            std::vector<float> leftA(kFrames, 0.0f), rightA(kFrames, 0.0f);
            std::vector<float> leftB(kFrames, 0.0f), rightB(kFrames, 0.0f);
            withPmon.renderer->render(leftA.data(), rightA.data(), kFrames);
            withoutPmon.renderer->render(leftB.data(), rightB.data(), kFrames);
            double diffEnergy = 0.0;
            for (std::size_t i = 0; i < kFrames; ++i) {
              const double dl = static_cast<double>(leftA[i] - leftB[i]);
              const double dr = static_cast<double>(rightA[i] - rightB[i]);
              diffEnergy += dl * dl + dr * dr;
            }
            const double diffRms = std::sqrt(diffEnergy / static_cast<double>(kFrames * 2u));
            std::printf("Continue Earned mute+PMON render: difference RMS=%.6f\n", diffRms);
            check(diffRms > 1e-4,
                  "muted modulator tracks still pitch-modulate through the PMON lane");
          }
          // PMON's pitch register uses the S-DSP's 14-bit unity 0x1000 (step32k * 4096), not
          // 0x4000.  Solo the carrier track so the modulator is silent, then demand that its
          // second note (76, above sample root 72) sounds at 659 Hz rather than clamping to C5.
          request.plan.hubCarrier = &projected.score;
          akseq::play::SdspSessionBuild pmonSolo = akseq::play::buildSdspSession(request);
          check(pmonSolo.refusal.empty(),
                "Continue Earned solo PMON session builds: " + pmonSolo.refusal);
          if (pmonSolo.renderer != nullptr) {
            pmonSolo.renderer->setMutedTracks(0xFFull ^ (1ull << 3));
            constexpr std::size_t kSoloFrames = 44100u;
            std::vector<float> soloLeft(kSoloFrames, 0.0f), soloRight(kSoloFrames, 0.0f);
            pmonSolo.renderer->render(soloLeft.data(), soloRight.data(), kSoloFrames);
            const std::uint64_t noteStart = pmonSolo.renderer->frameAtTick(8);
            const std::uint64_t noteEnd = pmonSolo.renderer->frameAtTick(16);
            const std::size_t begin = static_cast<std::size_t>(noteStart + 1000);
            const std::size_t end = static_cast<std::size_t>(
                noteEnd > 500 ? noteEnd - 500 : noteEnd);
            const double rootPower =
                toneMagnitude(soloLeft, begin, end, 523.2511306, 44100.0);
            const double fourthPower =
                toneMagnitude(soloLeft, begin, end, 659.2551138, 44100.0);
            std::printf("Continue Earned PMON solo note 76: 523Hz=%.6f 659Hz=%.6f\n",
                        rootPower, fourthPower);
            check(fourthPower > rootPower * 2.0,
                  "PMON keeps notes above the root key at their written pitch (no 0x3FFF clamp)");
          }
        }
      }
    }
  }

  {
    // SIGNED PITCH BASE: Act Clear has a sample whose C5Speed is below the 8363 Hz reference, so the
    // driver stores its pitchBase as a negative 16-bit value (0xFF4E = -178).  Reading it as unsigned
    // made c5Hz astronomically large and the bank row's unity key nonsense, which is how a whole
    // instrument ends up "randomly" off pitch.  The bank row's unity key must stay in the playable
    // range and its cents must remain a small correction.
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "06_BOSS_Sonic12_Act_Clear.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Act Clear decodes");
      if (song.ok()) {
        const auto& samples = song->samples;
        const auto negIt = std::find_if(samples.begin(), samples.end(), [](const SnesModSample& sample) {
          return sample.present && sample.pitchBase < 0;
        });
        check(negIt != samples.end(), "Act Clear carries a sample with a negative pitch base");
        int instrumentForNegative = -1;
        if (negIt != samples.end()) {
          const int sampleIndex = static_cast<int>(negIt - samples.begin());
          for (std::size_t i = 0; i < song->instruments.size(); ++i) {
            if (song->instruments[i].present && song->instruments[i].sampleIndex == sampleIndex) {
              instrumentForNegative = static_cast<int>(i);
              break;
            }
          }
        }
        check(instrumentForNegative >= 0, "the negative-pitch sample is assigned to an instrument");
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "Act Clear builds a playable bank: " + detail);
        if (bank != nullptr) {
          bool saneKeys = true;
          for (std::size_t row = 0; row < bank->articulations.size(); ++row) {
            const akseq::play::AkaoArticulation& art = bank->articulations[row];
            if (art.unityKey < 0 || art.unityKey > 127 || std::abs(art.fineTuneCents) > 1200) {
              saneKeys = false;
              std::printf("Act Clear out-of-range row %zu: unityKey=%d fine=%d\n", row,
                          int(art.unityKey), int(art.fineTuneCents));
            }
          }
          check(saneKeys, "every Act Clear bank row has a sane unity key and fine tuning");
          if (instrumentForNegative >= 0 &&
              static_cast<std::size_t>(instrumentForNegative) < bank->programMap.size()) {
            const std::int32_t row = bank->programMap[static_cast<std::size_t>(instrumentForNegative)];
            check(row >= 0 && static_cast<std::size_t>(row) < bank->articulations.size(),
                  "the negative-pitch instrument resolves to a bank row");
            if (row >= 0 && static_cast<std::size_t>(row) < bank->articulations.size()) {
              const akseq::play::AkaoArticulation& art =
                  bank->articulations[static_cast<std::size_t>(row)];
              std::printf("Act Clear negative-pitch row: unityKey=%d fineTuneCents=%d storedRate=%u\n",
                          int(art.unityKey), int(art.fineTuneCents), unsigned(art.storedRateHz));
              check(art.unityKey >= 90 && art.unityKey <= 106 && std::abs(art.fineTuneCents) < 300,
                    "a negative pitch base maps to a playable unity key in the expected range");
            }
          }
        }
      }
    }
  }

  {
    // THE UNITY-KEY CENTS SIGN.  Star Light's square-lead sample 6 has an exact unity key between
    // semitones (the old builder added +44.7c where the rounded key needed -44.7c, doubling the
    // error to about +89c).  Check the row against the exact law recomputed from the module sample.
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "05_BOSS_Sonic1_Star_Light.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Star Light decodes");
      if (song.ok() && song->samples.size() > 6u && song->samples[6].present) {
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "Star Light builds a playable bank: " + detail);
        int instrument = -1;
        for (std::size_t i = 0; i < song->instruments.size(); ++i) {
          if (song->instruments[i].present && song->instruments[i].sampleIndex == 6u) {
            instrument = static_cast<int>(i);
            break;
          }
        }
        if (bank != nullptr && instrument >= 0 &&
            static_cast<std::size_t>(instrument) < bank->programMap.size()) {
          const std::int32_t row = bank->programMap[static_cast<std::size_t>(instrument)];
          if (row >= 0 && static_cast<std::size_t>(row) < bank->articulations.size()) {
            const akseq::play::AkaoArticulation& art =
                bank->articulations[static_cast<std::size_t>(row)];
            const double c5Hz =
                8363.0 * std::pow(2.0, static_cast<double>(song->samples[6].pitchBase) / 768.0);
            const double unityBase = 72.0 - 12.0 * std::log2(c5Hz / 32000.0);
            const int unityRound = static_cast<int>(std::llround(unityBase));
            const akseq::play::RateTuningShift shift =
                akseq::play::rateTuningShift(static_cast<double>(art.storedRateHz));
            const int expectedUnity = unityRound - shift.semitones;
            const int expectedFine =
                static_cast<int>(std::lround((static_cast<double>(unityRound) - unityBase) * 100.0)) +
                shift.cents + art.loopPitchCorrectionCents;
            std::printf("Star Light sample 6 tuning: unityKey=%d fineTuneCents=%d (expected %d/%d)\n",
                        int(art.unityKey), int(art.fineTuneCents), expectedUnity, expectedFine);
            check(art.unityKey == expectedUnity,
                  "Star Light sample 6 uses the rounded unity key");
            check(std::abs(art.fineTuneCents - expectedFine) <= 1,
                  "the fine tuning is the residual from the ROUNDED unity key back to the exact key");
          }
        }
      }
    }
  }

  {
    // Gxx GLISSANDO: Drowning uses Gxy throughout.  Gxy is a per-tick pull of the persistent pitch
    // toward the current note's base (the driver runs it only on ticks > 0), so a Glissando row must
    // produce nonzero Tuning events and those must reach the hub as pitch slides.  Without the Gxy
    // command implemented the decoder would emit only the initial zero tuning and the lane would be
    // empty.
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "08_BOSS_Sonic12_Drowning.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Drowning decodes");
      if (song.ok()) {
        std::array<bool, 256> tempoBytes{};
        for (const auto& trk : song->sequence.tracks) {
          for (const auto& ev : trk.events) {
            if (ev.category == akseq::codec::akao::Category::Tempo && ev.operandBytes >= 1) {
              tempoBytes[ev.raw[0]] = true;
            }
          }
        }
        check(tempoBytes[0x63] && tempoBytes[0x83] && tempoBytes[0x94] && tempoBytes[0xAA] &&
                  tempoBytes[0xB5],
              "Drowning's T63/T83/T94/TAA/TB5 commands land the corpus driver's $50-floor tempo bytes");
        std::size_t glissandoTrack = song->sequence.tracks.size();
        std::size_t glissandoEvents = 0;
        for (std::size_t ti = 0; ti < song->sequence.tracks.size(); ++ti) {
          int count = 0;
          for (const auto& ev : song->sequence.tracks[ti].events) {
            if (ev.mnemonic != nullptr && std::string_view(ev.mnemonic) == "Glissando") ++count;
          }
          if (count > static_cast<int>(glissandoEvents)) {
            glissandoEvents = static_cast<std::size_t>(count);
            glissandoTrack = ti;
          }
        }
        check(glissandoEvents > 0, "Drowning lands Glissando effect events");
        if (glissandoTrack < song->sequence.tracks.size()) {
          int nonzeroTuning = 0;
          for (const auto& ev : song->sequence.tracks[glissandoTrack].events) {
            if (ev.mnemonic == nullptr) continue;
            const std::string_view mn = ev.mnemonic;
            if (mn == "Tuning" && ev.operandBytes >= 2) {
              const int value = static_cast<std::int16_t>(ev.raw[0] | (ev.raw[1] << 8));
              if (value != 0) ++nonzeroTuning;
            }
          }
          check(nonzeroTuning > 0,
                "Gxy moves the persistent pitch and emits nonzero per-tick Tuning events");
          std::string detail;
          const std::shared_ptr<const akseq::play::AkaoBank> bank =
              akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
          check(bank != nullptr && !bank->empty(), "Drowning builds a playable bank: " + detail);
          if (bank != nullptr) {
            akseq::hub::DocumentProjectionOptions options;
            options.sourceDriver = "snesmod";
            const akseq::hub::DocumentProjectionResult projected =
                akseq::hub::projectDocument(song->sequence, bank.get(), options);
            check(projected.projected, "Drowning projects into the hub");
            check(song->probe.tempoFloor == 0x50u,
                  "Drowning's driver has the corpus $50 tempo floor");
            bool tempo63 = false, tempo83 = false, tempo94 = false, tempoAa = false,
                 tempoB5 = false, tempoBack = false;
            for (const auto& point : projected.score.timing.tempoMap) {
              if (point.tick == 128 && std::abs(point.bpm - 131.579) < 0.05) tempo83 = true;
              if (point.tick == 256 && std::abs(point.bpm - 149.254) < 0.05) tempo94 = true;
              if (point.tick == 384 && std::abs(point.bpm - 170.940) < 0.05) tempoAa = true;
              if (point.tick == 512 && std::abs(point.bpm - 181.818) < 0.05) tempoB5 = true;
              if (point.tick == 0 && std::abs(point.bpm - 99.502) < 0.05) tempo63 = true;
              if (point.tick == 640 && std::abs(point.bpm - 99.502) < 0.05) tempoBack = true;
            }
            check(tempo63 && tempo83 && tempo94 && tempoAa && tempoB5 && tempoBack,
                  "Drowning's T63/T83/T94/TAA/TB5/T63 changes land at ticks 0/128/256/384/512/640 with the $50-floor values");
            if (glissandoTrack < projected.score.tracks.size()) {
              const auto& hubTrack = projected.score.tracks[glissandoTrack];
              std::printf("Drowning glissando hub lane: track %zu has %zu pitch slide(s), %d nonzero tuning point(s)\n",
                          glissandoTrack, hubTrack.slides.size(), nonzeroTuning);
              check(hubTrack.slides.size() >= 2, "Gxy tuning reaches the hub pitch lane");
            }
          }
        }
      }
    }
  }

  {
    // A REAL NON-S48 SONG ON THE NATIVE S-DSP PATH (the open path's normal route).
    const std::vector<std::uint8_t> bytes =
        readFile(corpus / "Completed" / "02_BOSS_Sonic1_Green_Hill.spc");
    if (!bytes.empty()) {
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      check(song.ok(), "Sonic 1 Green Hill decodes");
      if (song.ok()) {
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
        check(bank != nullptr && !bank->empty(), "Green Hill builds a playable bank: " + detail);
        {
          akseq::hub::DocumentProjectionOptions debugOptions;
          debugOptions.sourceDriver = "snesmod";
          const akseq::hub::DocumentProjectionResult dbg =
              akseq::hub::projectDocument(song.value.sequence, bank.get(), debugOptions);
          if (dbg.projected && !dbg.score.tracks.empty()) {
            check(dbg.score.tracks[0].slides.size() > 100,
                  "Green Hill vibrato/arpeggio/slide tuning becomes hub pitch slides");
            check(!dbg.score.tracks[0].notes.empty() &&
                      std::abs(dbg.score.tracks[0].notes.front().pitch - 81.0) < 1e-6,
                  "SNESMOD note pitch stays on its pattern key; transient tuning lives in the pitch lane");
          }
        }
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
        // SAMPLE CONTENT CHECK: for every one-shot row, decode the SOURCE BRR from the snapshot and the
        // bank's SPU-ADPCM row and compare them sample for sample. If the bank transcoder or the DIR-slot
        // mapping were wrong, the waveform would be garbage even though the row count is right.
        if (bank != nullptr) {
          const akseq::base::Result<akseq::codec::snes::SpcFile> greenLoaded =
              akseq::codec::snes::loadSpc(bytes);
          if (greenLoaded.ok()) {
            const std::uint32_t dirBase = static_cast<std::uint32_t>(song->probe.directoryPage) << 8;
            const std::vector<std::uint8_t>& aram = greenLoaded.value.aram;
            for (std::size_t row = 0; row < bank->articulations.size(); ++row) {
              const akseq::play::AkaoArticulation& art = bank->articulations[row];
              const std::size_t at = dirBase + 4u * art.sourceDirSlot;
              if (at + 2u > aram.size()) continue;
              const std::uint32_t start =
                  static_cast<std::uint32_t>(aram[at]) | (static_cast<std::uint32_t>(aram[at + 1u]) << 8);
              if (start >= aram.size()) continue;
              const akseq::play::BrrStream src =
                  akseq::play::decodeBrr(std::span<const std::uint8_t>(aram.data() + start, aram.size() - start));
              const std::vector<std::int16_t> pcm = bankRowDecodedPcm(*bank, row);
              // The loop rows may be resampled from the S-DSP's 32000 Hz to the stored rate; bring the
              // source to the same rate with simple linear interpolation before comparing.
              std::vector<std::int16_t> reference;
              const double ratio = static_cast<double>(art.storedRateHz) / 32000.0;
              if (std::abs(ratio - 1.0) < 1e-6) {
                reference = src.pcm;
              } else {
                const std::size_t outN =
                    static_cast<std::size_t>(std::ceil(static_cast<double>(src.pcm.size()) * ratio));
                reference.resize(outN);
                for (std::size_t i = 0; i < outN; ++i) {
                  const double pos = static_cast<double>(i) / ratio;
                  const std::size_t i0 = static_cast<std::size_t>(pos);
                  if (i0 + 1 >= src.pcm.size()) {
                    reference[i] = src.pcm.empty() ? 0 : src.pcm.back();
                    continue;
                  }
                  const double f = pos - static_cast<double>(i0);
                  reference[i] = static_cast<std::int16_t>(std::llround(
                      (1.0 - f) * src.pcm[i0] + f * src.pcm[i0 + 1]));
                }
              }
              const std::size_t n = std::min(reference.size(), pcm.size());
              double sumA = 0, sumB = 0, sumAB = 0, sumAA = 0, sumBB = 0;
              for (std::size_t i = 0; i < n; ++i) {
                const double a = static_cast<double>(reference[i]);
                const double b = static_cast<double>(pcm[i]);
                sumA += a;
                sumB += b;
                sumAB += a * b;
                sumAA += a * a;
                sumBB += b * b;
              }
              const double meanA = n > 0 ? sumA / static_cast<double>(n) : 0.0;
              const double meanB = n > 0 ? sumB / static_cast<double>(n) : 0.0;
              const double cov = n > 0 ? sumAB / static_cast<double>(n) - meanA * meanB : 0.0;
              const double varA = n > 0 ? sumAA / static_cast<double>(n) - meanA * meanA : 0.0;
              const double varB = n > 0 ? sumBB / static_cast<double>(n) - meanB * meanB : 0.0;
              const double corr = (varA > 0.0 && varB > 0.0) ? cov / std::sqrt(varA * varB) : 0.0;
              std::printf("Green Hill row %zu: looped=%d storedRate=%u source BRR %zu samples, bank %zu "
                          "samples, peak %d, corr %.4f\n",
                          row, int(art.spuLoop != art.spuStart), art.storedRateHz, src.pcm.size(),
                          pcm.size(), bankRowDecodedPeak(*bank, row), corr);
              check(corr > 0.95, "Green Hill bank row " + std::to_string(row) +
                                     " matches the source BRR sample (corr " + std::to_string(corr) + ")");
            }
          }
        }
        if (bank != nullptr && loaded.ok()) {
          akseq::play::SdspSessionRequest request;
          request.plan.document = &song->sequence;
          request.plan.bank = bank.get();
          request.plan.sourceDriverId = "snesmod";
          request.plan.requireTempo = true;
          request.material.aram = loaded.value.aram;
          request.material.directoryPage = song->probe.directoryPage;
          request.material.dspRegisters.assign(loaded.value.dsp.begin(), loaded.value.dsp.end());
          request.sampleRate = 44100.0;
          request.targetDriverId = "snesmod";
          akseq::play::SdspSessionBuild built = akseq::play::buildSdspSession(request);
          check(built.refusal.empty(), "Green Hill native S-DSP session builds: " + built.refusal);
          check(built.renderer != nullptr, "Green Hill native S-DSP renderer exists");
          if (built.renderer != nullptr) {
            built.renderer->reset();
            std::vector<float> left(44100u * 2u, 0.0f);
            std::vector<float> right(44100u * 2u, 0.0f);
            built.renderer->render(left.data(), right.data(), left.size());
            float peak = 0.0f;
            for (std::size_t i = 0; i < left.size(); ++i) {
              peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
            }
            std::printf("Green Hill native S-DSP render peak: %.5f (notes %zu, with sample %zu, "
                        "sample rows %zu, resolved %zu)\n",
                        static_cast<double>(peak), built.planNotes, built.planNotesWithSample,
                        built.sampleRows, built.dirSamples);
            check(peak > 0.0005f, "Green Hill native S-DSP render is audible (not silent)");
          }
        }
      }
    }
  }

  {
    // A FAILURE-NAMED CORPUS SWEEP: every SNESMOD SPC under the fixture directory must probe, decode and
    // build a source-BRR bank.  The sweep reports the first file that fails rather than only a count.
    int swept = 0;
    int failed = 0;
    std::size_t totalRows = 0;
    std::size_t silentRows = 0;
    std::size_t emptyRows = 0;
    std::size_t outOfRangeTuning = 0;
    std::size_t tuningLawMismatches = 0;
    int silentSongs = 0;
    std::string firstFailure;
    std::string firstSilent;
    std::string firstBadTuning;
    std::string firstSilentSong;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(corpus, ec), end;
         !ec && it != end; it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      if (it->path().extension() != ".spc") continue;
      ++swept;
      const std::vector<std::uint8_t> bytes = readFile(it->path());
      const akseq::base::Result<SnesModSong> song = decodeSnesModSpc(bytes);
      if (!song.ok()) {
        ++failed;
        if (firstFailure.empty()) {
          firstFailure = it->path().filename().string() + ": " + song.error.detail;
        }
        continue;
      }
      std::string detail;
      const std::shared_ptr<const akseq::play::AkaoBank> bank =
          akseq::play::buildSnesModSpcBankForImport(bytes, song.value, nullptr, &detail);
      if (bank == nullptr || bank->empty()) {
        ++failed;
        if (firstFailure.empty()) {
          firstFailure = it->path().filename().string() + ": " + detail;
        }
        continue;
      }
      std::size_t mappedInstruments = 0;
      for (std::int32_t row : bank->programMap) {
        if (row >= 0) ++mappedInstruments;
      }
      (void)mappedInstruments;
      // THE PLAYBACK SWEEP: the same two routes the application picks between. A bank that decodes
      // correctly proves nothing if the song renders silence through the native engine or the bridge.
      float playbackPeak = 0.0f;
      int playbackPeakInt = 0;
      if (song.value.wavetableCycleEnabled) {
        akseq::codec::snes::SnesModTargetOptions bridgeOptions;
        bridgeOptions.programMap = bank->programMap;
        const akseq::codec::snes::SnesModTargetSong bridged =
            akseq::codec::snes::snesModToAkao(song.value.sequence, bridgeOptions);
        akseq::play::PlayerOptions options;
        options.sampleRate = 44100;
        options.bank = akseq::play::bankForBridgedAkao(*bank, false);
        options.loop = true;
        options.hardwareVoices = 8;
        options.snesEchoFromModel = true;
        options.pitchRange = akseq::play::PitchRange::WrapSnes;
        akseq::play::Player player(bridged.sequence, options);
        std::vector<std::int16_t> pcm(44100u * 2u * 2u, 0);
        player.render(pcm.data(), 44100u * 2u);
        for (std::int16_t sample : pcm) playbackPeakInt = std::max(playbackPeakInt, std::abs(static_cast<int>(sample)));
      } else {
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
        if (loaded.ok()) {
          akseq::play::SdspSessionRequest request;
          request.plan.document = &song.value.sequence;
          request.plan.bank = bank.get();
          request.plan.sourceDriverId = "snesmod";
          request.plan.requireTempo = true;
          request.material.aram = loaded.value.aram;
          request.material.directoryPage = song.value.probe.directoryPage;
          request.material.dspRegisters.assign(loaded.value.dsp.begin(), loaded.value.dsp.end());
          request.sampleRate = 44100.0;
          request.targetDriverId = "snesmod";
          akseq::play::SdspSessionBuild built = akseq::play::buildSdspSession(request);
          if (built.renderer != nullptr) {
            std::vector<float> left(44100u * 2u, 0.0f);
            std::vector<float> right(44100u * 2u, 0.0f);
            built.renderer->render(left.data(), right.data(), left.size());
            for (std::size_t i = 0; i < left.size(); ++i) {
              playbackPeak = std::max(playbackPeak, std::max(std::abs(left[i]), std::abs(right[i])));
            }
          }
        }
      }
      if (playbackPeak <= 0.0005f && playbackPeakInt <= 300) {
        ++silentSongs;
        if (firstSilentSong.empty()) firstSilentSong = it->path().filename().string();
      }
      for (std::size_t row = 0; row < bank->articulations.size(); ++row) {
        ++totalRows;
        if (bankRowDecodedPeak(*bank, row) == 0) {
          ++silentRows;
          if (firstSilent.empty()) {
            firstSilent = it->path().filename().string() + " row " + std::to_string(row) + " (" +
                          bank->nameForArticulation(row) + ")";
          }
        }
        if (bank->articulations[row].spuStart >= bank->spuDest + bank->samples.size()) ++emptyRows;
        const akseq::play::AkaoArticulation& art = bank->articulations[row];
        if (art.unityKey < 0 || art.unityKey > 127 || std::abs(art.fineTuneCents) > 1200) {
          ++outOfRangeTuning;
          if (firstBadTuning.empty()) {
            firstBadTuning = it->path().filename().string() + " row " + std::to_string(row) +
                             " unityKey=" + std::to_string(int(art.unityKey)) +
                             " fine=" + std::to_string(int(art.fineTuneCents));
          }
        }
        // Every sample row must use the exact residual sign: the rounded key plus its cents
        // correction is the exact unity key computed from the module's signed pitchBase.
        if (bank->articulationNames[row].rfind("Sample ", 0) == 0) {
          const std::string sampleNumberText = bank->articulationNames[row].substr(7);
          int namedSample = -1;
          if (!sampleNumberText.empty() && sampleNumberText.size() <= 3u &&
              std::all_of(sampleNumberText.begin(), sampleNumberText.end(),
                          [](char ch) { return ch >= '0' && ch <= '9'; })) {
            namedSample = std::stoi(sampleNumberText);
          }
          const SnesModSample* matchedSample =
              namedSample >= 0 && static_cast<std::size_t>(namedSample) < song.value.samples.size() &&
                      song.value.samples[static_cast<std::size_t>(namedSample)].present
                  ? &song.value.samples[static_cast<std::size_t>(namedSample)]
                  : nullptr;
          if (matchedSample != nullptr) {
            const double c5Hz =
                8363.0 * std::pow(2.0, static_cast<double>(matchedSample->pitchBase) / 768.0);
            const double unityBase = 72.0 - 12.0 * std::log2(c5Hz / 32000.0);
            const int unityRound = static_cast<int>(std::llround(unityBase));
            const akseq::play::RateTuningShift shift =
                akseq::play::rateTuningShift(static_cast<double>(art.storedRateHz));
            const int expectedUnity = unityRound - shift.semitones;
            const int expectedFine =
                static_cast<int>(std::lround((static_cast<double>(unityRound) - unityBase) * 100.0)) +
                shift.cents + art.loopPitchCorrectionCents;
            if (art.unityKey != expectedUnity || std::abs(art.fineTuneCents - expectedFine) > 1) {
              ++tuningLawMismatches;
              if (firstBadTuning.empty()) {
                firstBadTuning = it->path().filename().string() + " row " + std::to_string(row) +
                                 " tuning " + std::to_string(int(art.unityKey)) + "/" +
                                 std::to_string(int(art.fineTuneCents)) + " expected " +
                                 std::to_string(expectedUnity) + "/" + std::to_string(expectedFine);
              }
            }
          }
        }
      }
    }
    std::printf("corpus sweep: %d SPC(s), %d failure(s), %zu bank row(s), %zu silent row(s), "
                "%zu out-of-range row(s), %zu out-of-range tuning row(s), %d silent song(s)%s%s%s%s%s%s%s%s\n",
                swept, failed, totalRows, silentRows, emptyRows, outOfRangeTuning, silentSongs,
                firstFailure.empty() ? "" : "; first: ", firstFailure.c_str(),
                firstSilent.empty() ? "" : "; first silent row: ", firstSilent.c_str(),
                firstSilentSong.empty() ? "" : "; first silent song: ", firstSilentSong.c_str(),
                firstBadTuning.empty() ? "" : "; first out-of-range tuning: ", firstBadTuning.c_str());
    check(swept >= 4, "the fixture directory holds the expected SNESMOD SPC corpora");
    check(failed == 0, "every SNESMOD SPC decodes and builds a bank");
    check(outOfRangeTuning == 0,
          "every SNESMOD bank row has an in-range unity key and fine tuning (signed pitch base)");
    check(tuningLawMismatches == 0,
          "every SNESMOD sample row carries the exact rounded-key cents correction");
  }

  {
    // REFUSALS: a non-SNESMOD ARAM must not be claimed, and a truncated file is a named container error.
    std::vector<std::uint8_t> empty;
    const akseq::base::Result<SnesModSong> tiny = decodeSnesModSpc(empty);
    check(!tiny.ok(), "a zero-length file is refused");
    std::vector<std::uint8_t> randomAram(0x10000, 0);
    for (std::size_t i = 0; i < randomAram.size(); ++i) randomAram[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xFFu);
    const SnesModProbe refused = probeSnesModSpc(randomAram);
    check(!refused.isSnesMod, "random ARAM is not claimed as SNESMOD");
  }

  {
    const std::filesystem::path extraDir("I:/Music Work/spc");
    if (std::filesystem::exists(extraDir)) {
      int spcFiles = 0, snesModFiles = 0;
      int decodeFailures = 0, emptySongs = 0, bankFailures = 0;
      std::error_code extraEc;
      for (std::filesystem::directory_iterator it(extraDir, extraEc), end;
           !extraEc && it != end; it.increment(extraEc)) {
        if (!it->is_regular_file(extraEc) || it->path().extension() != ".spc") continue;
        ++spcFiles;
        const std::vector<std::uint8_t> bytes = readFile(it->path());
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
        if (!loaded.ok()) continue;
        const SnesModProbe probe = probeSnesModSpc(loaded.value.aram, loaded.value.dsp);
        if (!probe.isSnesMod) continue;
        ++snesModFiles;
        const akseq::base::Result<SnesModSong> decoded = decodeSnesModSpc(bytes);
        if (!decoded.ok()) {
          ++decodeFailures;
          continue;
        }
        if (decoded.value.sequence.noteCount == 0u) ++emptySongs;
        std::string detail;
        const std::shared_ptr<const akseq::play::AkaoBank> bank =
            akseq::play::buildSnesModSpcBankForImport(bytes, decoded.value, nullptr, &detail);
        if (!bank || bank->articulations.empty()) ++bankFailures;
        if (it->path().filename() == "b61hm6.spc") {
          // This 2022 Super SNESMOD file's driver uses hint-free pattern rows.  Reading it with the
          // old hint-reader produced 292 notes and a 1264-tick song (garbage effects and audio);
          // the real stream has 2045 note events over 6912 ticks with loop point 256.
          check(decoded.value.sequence.noteCount >= 1900u,
                "b61hm6.spc uses the hint-free Super SNESMOD pattern layout (not the old 292-note misparse)");
          check(!decoded.value.sequence.tracks.empty() &&
                    decoded.value.sequence.tracks.front().endTick == 6912,
                "b61hm6.spc decodes to its real 6912-tick arrangement");
          check(decoded.value.loopStartTick == 256,
                "b61hm6.spc decodes to its real loop start at tick 256");
        }
        if (it->path().filename() == "lttp_8.spc") {
          check(decoded.value.sequence.noteCount >= 1390u,
                "lttp_8.spc Qxy rows add all 45 retrigger note starts (1390 total)");
        }
      }
      std::printf("optional SNESMOD library: %d SPC file(s), %d SNESMOD, %d decode failure(s), "
                  "%d silent, %d bank failure(s)\n",
                  spcFiles, snesModFiles, decodeFailures, emptySongs, bankFailures);
      check(decodeFailures == 0, "every detected SNESMOD file in the optional library decodes");
      check(emptySongs == 0, "no detected SNESMOD file decodes to zero notes");
      check(bankFailures == 0, "every detected SNESMOD file builds a playable SNESMOD bank");
    }
  }

  if (gFailures != 0) {
    std::fprintf(stderr, "%d failure(s)\n", gFailures);
    return 1;
  }
  std::printf("snesmod_spc: all checks passed\n");
  return 0;
}
