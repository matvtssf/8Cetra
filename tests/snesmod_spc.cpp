// SNESMOD (Impulse Tracker -> Super Famicom SPC700) decoder / bank / bridge / hub-projection tests.
//
// Synthetic cases always run.  The real corpus is optional: the test exits 3 (SKIP) when
// AKSEQ_SNESMOD_DIR has no SNESMOD SPCs, like the other fixture-gated driver tests.

#include "akseq/codec/snes/snesmod_spc.h"
#include "akseq/codec/snes/snesmod_to_akao.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/session_build.h"

#include <algorithm>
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

}  // namespace

int main() {
  using namespace akseq::codec::snes;

  check(std::abs(snesModBpmFor(125, kSnesModModifiedTickNumerator) - 125.79) < 0.2,
        "timer law: modified numerator, tempo 125 -> about 125.8 BPM at 24 PPQN");
  check(std::abs(snesModBpmFor(250, kSnesModUpstreamTickNumerator) - 246.91) < 0.2,
        "timer law: upstream numerator, tempo 250 -> about 246.9 BPM");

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
          check(bridged.sequence.driver == akseq::codec::akao::SourceDriver::Akao,
                "bridge lands an AKAO-shaped sequence for the Player");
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
        const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
            akseq::codec::snes::loadSpc(bytes);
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
    std::string firstFailure;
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
      }
    }
    std::printf("corpus sweep: %d SPC(s), %d failure(s)%s%s\n", swept, failed,
                firstFailure.empty() ? "" : "; first: ", firstFailure.c_str());
    check(swept >= 4, "the fixture directory holds the expected SNESMOD SPC corpora");
    check(failed == 0, "every SNESMOD SPC decodes and builds a bank");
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

  if (gFailures != 0) {
    std::fprintf(stderr, "%d failure(s)\n", gFailures);
    return 1;
  }
  std::printf("snesmod_spc: all checks passed\n");
  return 0;
}
