// sdsp_slur_echo — fixtures-free slur pins + the real FF6 snapshot echo routing parity.
//
// THE USER'S REPORT (2026-12-19): "FF6's SPCs ... the slurs and snes echoes aren't playing, but they do when
// played from the rom." The ROM route falls back to the Player (no S-DSP material in the session); a lone
// .spc carries its captured ARAM/DSP and therefore plays through the native SdspEngine. Two facts the
// Player has always honoured were missing from the hub -> plan -> engine path:
//   * HubNote::slurred never reached ScheduleNote, and the engine always started a new attack;
//   * the engine routed echo with the snapshot's captured EON bits only, ignoring the song's 0xD4/0xD5
//     (projected ReverbSend lane) so neither a track switched on later nor a snapshot captured with EON=0
//     could ever sound its echo.
//
// WHAT THIS PINS
//   [1] scheduleFromHub copies slurred.
//   [2] a back-to-back slurred note retunes the sounding voice: one attack, the pitch changes by 7 semitones,
//       the voice survives to the slurred note's own end. A non-slurred control gets two attacks, a slurred
//       first note (nothing to bend) attacks, and a slurred note after a silent gap attacks — the Player's
//       `prevNoteEnd >= tick` law.
//   [3] a synthetic hub with the captured EON bit clear and a ReverbSend lane switching on mid-song emits
//       echo wet energy only when the lane is honoured (dynamic routing, not the static snapshot mask).
//   [4] the real FF6 Awakening snapshot: the projected echo state equals the captured DSP registers, its
//       track 1 echo lane turns on at tick 1512 with EON bit 1 clear in the snapshot, and the engine's wet
//       return with the lane is larger than the same plan with the lane removed.
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/hub/document.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/session_build.h"
#include "akseq/play/sdsp_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace snes = akseq::codec::snes;
namespace hub = akseq::hub;
namespace play = akseq::play;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s\n", what.c_str(), detail.empty() ? "" : (": " + detail).c_str());
  }
  std::fflush(stdout);
}

constexpr double kRate = 44100.0;
constexpr double kBpm = 120.0;
constexpr std::int32_t kPpqn = 48;

hub::HubScore makeHub(bool slurSecond, bool firstSlurred = false,
                      std::int32_t firstEnd = 24, std::int32_t secondStart = 24) {
  hub::HubScore h;
  h.timing.ticksPerQuarter = kPpqn;
  h.timing.lengthTicks = 96;
  h.timing.tempoMap = {{0, kBpm}};
  hub::HubTrack track;
  track.id = 0;
  track.endTick = 96;
  track.programs = {{0, 0, "psx:art:0"}};
  hub::HubNote a;
  a.startTick = 0;
  a.durationTicks = firstEnd;
  a.pitch = 60.0;
  a.velocity = 1.0;
  a.slurred = firstSlurred;
  hub::HubNote b;
  b.startTick = secondStart;
  b.durationTicks = 24;
  b.pitch = 67.0;
  b.velocity = 1.0;
  b.slurred = slurSecond;
  track.notes.push_back(a);
  track.notes.push_back(b);
  h.tracks.push_back(track);
  hub::HubInstrument instrument;
  instrument.id = "psx:art:0";
  instrument.regions = {hub::HubRegion{0, 127, "psx:smp:0", 1.0, 1.0, std::nullopt, std::nullopt}};
  h.instruments.push_back(instrument);
  h.samples.push_back(
      hub::HubSample{"psx:smp:0", "", "brr", 32000, 60, 0, 1024, hub::HubSampleLoop{0, 0, false}, ""});
  return h;
}

struct SineSample {
  std::vector<std::int16_t> pcm;
  play::BrrEncodeResult encoded;
};

SineSample makeSineSample() {
  SineSample out;
  out.pcm.resize(1024);
  for (std::size_t i = 0; i < out.pcm.size(); ++i) {
    out.pcm[i] = static_cast<std::int16_t>(
        std::lround(12000.0 * std::sin(6.283185307179586 * 220.0 * static_cast<double>(i) / 32000.0)));
  }
  out.encoded = play::encodeBrr(out.pcm, 0, true);
  return out;
}

bool configureEngine(play::SdspEngine& engine, const hub::HubScore& score, const SineSample& sample,
                     std::string* error) {
  play::SdspEngineConfig config;
  config.sampleRate = static_cast<unsigned>(kRate);
  config.maxVoices = 8;
  config.masterVolume = 1.0;
  play::SdspSampleSource source;
  source.brr = sample.encoded.blocks;
  source.loopBlock = sample.encoded.loopBlock;
  source.looped = true;
  config.samples.push_back(source);
  return engine.configure(config, play::scheduleFromHub(score), error);
}

struct Render {
  std::vector<float> left;
  std::vector<float> right;
};

Render renderEngine(play::SdspEngine& engine, std::size_t frames) {
  Render out;
  out.left.assign(frames, 0.0f);
  out.right.assign(frames, 0.0f);
  engine.render(out.left.data(), out.right.data(), frames);
  return out;
}

// Zero-crossing frequency estimate (rising crossings, linear interpolation) over [from, to).
double frequency(const std::vector<float>& signal, std::size_t from, std::size_t to) {
  if (to <= from + 2 || to > signal.size()) return 0.0;
  double first = -1.0;
  double last = -1.0;
  int crossings = 0;
  for (std::size_t i = from + 1; i < to; ++i) {
    const float a = signal[i - 1];
    const float b = signal[i];
    if (!(a <= 0.0f && b > 0.0f)) continue;
    const double frac = static_cast<double>(-a) / static_cast<double>(b - a);
    const double at = static_cast<double>(i - 1) + frac;
    if (first < 0.0) first = at;
    last = at;
    ++crossings;
  }
  if (crossings < 3 || last <= first) return 0.0;
  return static_cast<double>(crossings - 1) * kRate / (last - first);
}

double rms(const std::vector<float>& signal, std::size_t from, std::size_t to) {
  if (to <= from || to > signal.size()) return 0.0;
  double sum = 0.0;
  for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(signal[i]) * signal[i];
  return std::sqrt(sum / static_cast<double>(to - from));
}

std::vector<std::uint8_t> readAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), {});
}

}  // namespace

int main() {
  std::printf("sdsp_slur_echo: native S-DSP slur + dynamic echo routing parity\n");
  const SineSample sample = makeSineSample();

  // ---- [1] scheduleFromHub carries HubNote::slurred ------------------------------------------------
  std::printf("\n--- [1] the hub slur flag reaches the plan ---\n");
  {
    const hub::HubScore h = makeHub(/*slurSecond=*/true);
    const play::HubSchedule plan = play::scheduleFromHub(h);
    check(plan.tracks.size() == 1 && plan.tracks[0].notes.size() == 2 &&
              !plan.tracks[0].notes[0].slurred && plan.tracks[0].notes[1].slurred,
          "ScheduleNote::slurred mirrors HubNote::slurred (false, true)");
  }

  // ---- [2] the engine retunes the sounding voice instead of starting a new attack -----------------
  std::printf("\n--- [2] slur = one voice retuned (and the Player's sounding-note law) ---\n");
  {
    const std::size_t frames = static_cast<std::size_t>(kRate * 0.6);
    play::SdspEngine slurEngine;
    std::string error;
    const bool configured = configureEngine(slurEngine, makeHub(true), sample, &error);
    check(configured, "slur plan configures: " + error);
    if (configured) {
      const Render r = renderEngine(slurEngine, frames);
      const double fA = frequency(r.left, static_cast<std::size_t>(kRate * 0.06),
                                  static_cast<std::size_t>(kRate * 0.24));
      const double fB = frequency(r.left, static_cast<std::size_t>(kRate * 0.27),
                                  static_cast<std::size_t>(kRate * 0.47));
      std::printf("  slur render: attacks=%zu fA=%.1f Hz fB=%.1f Hz ratio=%.3f\n", slurEngine.status().notesStarted,
                  fA, fB, fA > 0.0 ? fB / fA : 0.0);
      check(slurEngine.status().notesStarted == 1,
            "a back-to-back slurred pair starts ONE attack (old engine retriggered: 2)",
            std::to_string(slurEngine.status().notesStarted));
      check(fA > 190.0 && fA < 250.0 && fB > 290.0 && fB < 370.0 && fB / fA > 1.4 && fB / fA < 1.6,
            "the sounding voice is retuned +7 semitones (220 Hz -> 329.6 Hz, ratio ~1.498)");
      check(slurEngine.status().activeVoices == 1, "the slurred voice is still sounding at the end");

      // A NON-SLURRED control must still attack twice (the check would fail if the engine slurred blindly).
      play::SdspEngine plainEngine;
      check(configureEngine(plainEngine, makeHub(false), sample, &error),
            "non-slur control configures: " + error);
      const Render plain = renderEngine(plainEngine, frames);
      check(plainEngine.status().notesStarted == 2,
            "the non-slurred control starts two attacks (the slur path is not a blanket tie)",
            std::to_string(plainEngine.status().notesStarted));
      const double fPlainA = frequency(plain.left, static_cast<std::size_t>(kRate * 0.06),
                                       static_cast<std::size_t>(kRate * 0.24));
      const double fPlainB = frequency(plain.left, static_cast<std::size_t>(kRate * 0.27),
                                       static_cast<std::size_t>(kRate * 0.47));
      std::printf("  plain render: attacks=%zu fA=%.1f Hz fB=%.1f Hz ratio=%.3f\n",
                  plainEngine.status().notesStarted, fPlainA, fPlainB,
                  fPlainA > 0.0 ? fPlainB / fPlainA : 0.0);
      check(std::abs(fPlainB / fPlainA - fB / fA) < 0.06,
            "both routes land on the same written pitch (only the attack differs)");

      // A slurred FIRST note has no sounding voice to bend: it must attack, not vanish.
      hub::HubScore firstOnly = makeHub(true, /*firstSlurred=*/true);
      firstOnly.tracks[0].notes.resize(1);
      play::SdspEngine firstEngine;
      check(configureEngine(firstEngine, firstOnly, sample, &error), "first-slur plan configures: " + error);
      (void)renderEngine(firstEngine, static_cast<std::size_t>(kRate * 0.15));
      check(firstEngine.status().notesStarted == 1,
            "a slurred note with no sounding voice attacks normally",
            std::to_string(firstEngine.status().notesStarted));

      // A slur AFTER a gap is not a slur (Player: prevNoteEnd >= tick). Note A ends at tick 12, B at tick 24.
      play::SdspEngine gapEngine;
      check(configureEngine(gapEngine, makeHub(true, false, /*firstEnd=*/12, /*secondStart=*/24), sample,
                            &error),
            "gap-slur plan configures: " + error);
      (void)renderEngine(gapEngine, frames);
      check(gapEngine.status().notesStarted == 2,
            "a slurred note after the previous note ended is a new attack",
            std::to_string(gapEngine.status().notesStarted));
    }
  }

  // ---- [3] dynamic echo routing from the projected ReverbSend lane --------------------------------
  std::printf("\n--- [3] echo routing follows the song's lane, not only the snapshot EON mask ---\n");
  {
    hub::HubScore h = makeHub(false, false, 48, 96);  // one long note
    h.tracks[0].notes.resize(1);
    h.tracks[0].notes[0].startTick = 0;
    h.tracks[0].notes[0].durationTicks = 48;
    hub::HubEchoState echo;
    echo.enabled = true;
    echo.delayUnits16Ms = 4;  // 64 ms
    echo.feedbackSigned = 90;
    echo.volume = 1.0;
    echo.fir = {127, 0, 0, 0, 0, 0, 0, 0};
    echo.routingMask = 0;  // captured with echo off, as 21 FF6 snapshots are
    echo.source = "fixture";
    h.echo = echo;
    // The song switches its echo on halfway through the note.
    h.tracks[0].controls.push_back(hub::HubControlPoint{24, hub::HubLevelParam::ReverbSend, 1.0, 0});
    play::SdspEngine laneEngine;
    std::string error;
    check(configureEngine(laneEngine, h, sample, &error), "lane-routed echo plan configures: " + error);
    (void)renderEngine(laneEngine, static_cast<std::size_t>(kRate * 0.5));
    check(laneEngine.echoWetEnergy() > 0.0,
          "a ReverbSend lane turns echo on when the captured EON bit is clear (wet energy " +
              std::to_string(laneEngine.echoWetEnergy()) + ")");
    hub::HubScore still = h;
    still.tracks[0].controls.clear();
    play::SdspEngine staticEngine;
    check(configureEngine(staticEngine, still, sample, &error), "static-mask echo plan configures: " + error);
    (void)renderEngine(staticEngine, static_cast<std::size_t>(kRate * 0.5));
    check(staticEngine.echoWetEnergy() == 0.0,
          "without the lane (static EON=0) the same plan stays dry - the old behaviour",
          std::to_string(staticEngine.echoWetEnergy()));

    // ECHO VOLUME AUTOMATION: the song's ReverbDepth (0xEA / $F2 EchoVolume) events carried as
    // HubEchoState::volumePoints must reach the EVOL register the same way the Player's setVolumeFromDepth does.
    hub::HubScore quiet = h;
    quiet.tracks[0].notes[0].durationTicks = 96;
    quiet.echo->volume = 0.05;
    play::SdspEngine quietEngine;
    check(configureEngine(quietEngine, quiet, sample, &error), "quiet-echo plan configures: " + error);
    (void)renderEngine(quietEngine, static_cast<std::size_t>(kRate * 0.5));
    hub::HubScore loud = quiet;
    loud.echo->volumePoints.push_back(hub::HubEchoVolumePoint{24, 1.0});
    play::SdspEngine loudEngine;
    check(configureEngine(loudEngine, loud, sample, &error), "echo-volume lane plan configures: " + error);
    (void)renderEngine(loudEngine, static_cast<std::size_t>(kRate * 0.5));
    std::printf("  echo volume lane: quiet=%.3f loud=%.3f\n", quietEngine.echoWetEnergy(),
                loudEngine.echoWetEnergy());
    check(quietEngine.echoWetEnergy() > 0.0 && loudEngine.echoWetEnergy() > quietEngine.echoWetEnergy() * 2.0,
          "a volume point raises the EVOL register mid-song (the lane reaches the engine)");
  }

  // ---- [4] the real FF6 snapshot (the user's Awakening case) ---------------------------------------
  std::printf("\n--- [4] FF6 snapshot: captured echo state + dynamic routing ---\n");
  {
    const std::filesystem::path path = std::filesystem::path(AKSEQ_FF6_DIR) / "103 Awakening.spc";
    const std::vector<std::uint8_t> bytes = readAll(path);
    if (bytes.empty()) {
      std::printf("sdsp_slur_echo: SKIP - %s not present (synthetic checks above: %d/%d)\n",
                  path.string().c_str(), g_checks - g_failures, g_checks);
      return g_failures == 0 ? 3 : 1;
    }
    const auto snap = snes::SpcSnapshot::fromBytes(bytes);
    check(snap.ok(), "Awakening.spc parses as a SpcSnapshot");
    if (snap.ok()) {
      auto seq = snes::decodeFf6SpcToFf7(snap.value);
      check(seq.ok(), "Awakening.spc decodes through the FF6 snapshot reader");
      if (seq.ok()) {
        const auto dsp = snap.value.dsp();
        const auto signedByte = [](std::uint8_t b) { return static_cast<int>(static_cast<std::int8_t>(b)); };
        const auto& captured = seq.value.snesEcho;
        check(captured.present && captured.enabled, "the snapshot's captured echo state is present/enabled");
        check(captured.delay == (dsp[0x7D] & 0x0F) && static_cast<int>(captured.feedback) == signedByte(dsp[0x0D]) &&
                  static_cast<int>(captured.volume) == std::max(signedByte(dsp[0x2C]), signedByte(dsp[0x3C])) &&
                  captured.routingMask == dsp[0x4D],
              "the decoded echo state equals the DSP registers (EDL/EFB/EVOL/EON)");
        check(captured.routingMask == 0xBD && (captured.routingMask & (1u << 1)) == 0u,
              "Awakening's captured EON 0xBD leaves track 1's echo bit CLEAR (the dynamic case)");

        std::string detail;
        auto bank = play::buildSnesSpcSlotBankForImport(bytes, &detail);
        check(bank != nullptr && !bank->empty(), "the slot bank builds from the snapshot: " + detail);
        if (bank != nullptr && !bank->empty()) {
          hub::DocumentProjectionOptions options;
          options.sourceDriver = "ff6";
          options.nativeAnchor = true;
          const hub::DocumentProjectionResult projected = hub::projectDocument(seq.value, bank.get(), options);
          check(projected.projected && projected.score.echo.has_value(),
                "the FF6 document projects to a hub with echo: " + projected.reason);
          if (projected.projected && projected.score.echo.has_value()) {
            const hub::HubEchoState& echo = *projected.score.echo;
            check(echo.enabled && echo.delayUnits16Ms == 5 && echo.feedbackSigned == 70 && echo.routingMask == 0xBD &&
                      std::abs(echo.volume - 25.0 / 127.0) < 0.005 && echo.fir[0] == 127 && echo.fir[1] == 0,
                  "the hub echo states the captured hardware units (EDL 5, EFB 70, EVOL 25/127, EON 0xBD, FIR identity)");
            bool has2016 = false, has2015 = false;
            for (const hub::HubEchoVolumePoint& point : echo.volumePoints) {
              if (std::abs(point.volume - 2016.0 / 10240.0) < 0.001) has2016 = true;
              if (std::abs(point.volume - 2015.0 / 10240.0) < 0.001) has2015 = true;
            }
            check(has2016 && has2015,
                  "the hub echo carries the song's $F2 EchoVolume / 0xEA volume points (" +
                      std::to_string(echo.volumePoints.size()) + " point(s))");
            // Track 1: off at tick 0, on at 1512, off at 3072 (the song's own 0xD4/0xD5 commands).
            const hub::HubTrack* track1 = nullptr;
            for (const hub::HubTrack& t : projected.score.tracks) {
              if (t.id == 1) track1 = &t;
            }
            bool offAtZero = false, onAt1512 = false, offAt3072 = false;
            if (track1 != nullptr) {
              for (const hub::HubControlPoint& c : track1->controls) {
                if (c.param != hub::HubLevelParam::ReverbSend) continue;
                if (c.tick == 0) offAtZero = c.value <= 0.0;
                if (c.tick == 1512) onAt1512 = c.value > 0.0;
                if (c.tick == 3072) offAt3072 = c.value <= 0.0;
              }
            }
            check(track1 != nullptr && offAtZero && onAt1512 && offAt3072,
                  "Awakening track 1's projected echo lane is off -> on at 1512 -> off at 3072");

            std::size_t slurredNotes = 0;
            for (const hub::HubTrack& t : projected.score.tracks) {
              for (const hub::HubNote& n : t.notes) slurredNotes += n.slurred ? 1u : 0u;
            }
            check(slurredNotes >= 13, "Awakening's hub notes carry the source's slur runs (" +
                                          std::to_string(slurredNotes) + " slurred notes)");
            const play::HubSchedule plan = play::scheduleFromHub(projected.score);
            check(plan.echo.has_value() && plan.echo->volumePoints.size() == echo.volumePoints.size(),
                  "scheduleFromHub copies the echo volume lane into the plan");
            std::size_t plannedSlurs = 0;
            for (const play::ScheduleTrack& t : plan.tracks) {
              for (const play::ScheduleNote& n : t.notes) plannedSlurs += n.slurred ? 1u : 0u;
            }
            check(plannedSlurs == slurredNotes, "every hub slur reaches the playback plan (" +
                                                    std::to_string(plannedSlurs) + "/" +
                                                    std::to_string(slurredNotes) + ")");

            auto renderHub = [&](const hub::HubScore& carrier, double* wetOut) -> bool {
              play::SdspSessionRequest request;
              request.plan.hubCarrier = &carrier;
              request.plan.bank = bank.get();
              request.plan.sourceDriverId = "ff6";
              request.targetDriverId = "ff6";
              request.material.aram.assign(snap.value.aram().begin(), snap.value.aram().end());
              request.material.directoryPage = dsp[0x5D];
              request.material.dspRegisters.assign(dsp.begin(), dsp.end());
              request.sampleRate = kRate;
              play::SdspSessionBuild built = play::buildSdspSession(request);
              if (!built.renderer) {
                std::printf("  session build refused: %s\n", built.refusal.c_str());
                return false;
              }
              // Track 1's echo lane turns on at tick 1512 (~25.2 s at 75.12 BPM): render past it.
              const std::size_t frames = static_cast<std::size_t>(kRate) * 32;
              std::vector<float> left(frames, 0.0f), right(frames, 0.0f);
              built.renderer->render(left.data(), right.data(), frames);
              *wetOut = built.renderer->echoWetEnergy();
              return true;
            };
            double laneWet = 0.0;
            const bool laneBuilt = renderHub(projected.score, &laneWet);
            hub::HubScore staticOnly = projected.score;
            for (hub::HubTrack& t : staticOnly.tracks) {
              t.controls.erase(std::remove_if(t.controls.begin(), t.controls.end(),
                                              [](const hub::HubControlPoint& c) {
                                                return c.param == hub::HubLevelParam::ReverbSend;
                                              }),
                               t.controls.end());
            }
            double staticWet = 0.0;
            const bool staticBuilt = renderHub(staticOnly, &staticWet);
            std::printf("  Awakening 32 s echo wet energy: lane=%.3f static-EON-only=%.3f\n", laneWet, staticWet);
            check(laneBuilt && staticBuilt && laneWet > 0.0 && laneWet > staticWet * 1.005,
                  "honouring the echo lane adds the wet return the snapshot's frozen EON mask missed (lane " +
                      std::to_string(laneWet) + " vs static " + std::to_string(staticWet) + ")");
          }
        }
      }
    }
  }

  std::printf("\nsdsp_slur_echo: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
