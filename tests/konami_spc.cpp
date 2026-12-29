// Tests for Konami proprietary SNES SPC700 driver (V1-V6), Konami LZSS, resident SFX, and
// Contra III ROM route (docs/252-konami-snes-driver.md).

#include "akseq/codec/snes/konami_lzss.h"
#include "akseq/codec/snes/konami_spc.h"
#include "akseq/codec/snes/konami_to_akao.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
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

void testKonamiLzssSynthetic() {
  using namespace akseq::codec::snes;
  // Stream:
  //   0x83 'A' 'B' 'C'     -> literals "ABC"
  //   0xA0 0x55 0x66       -> 2 interleaved pairs: 0x00, 0x55, 0x00, 0x66
  //   0xC1 0x77            -> RLE fill: 3 x 0x77
  //   0xE1                 -> zero fill: 3 x 0x00
  //   0xFF                 -> end
  std::vector<std::uint8_t> stream = {
      0x0D, 0x00,  // compLen = 13 bytes
      0x83, 'A', 'B', 'C',
      0xA0, 0x55, 0x66,
      0xC1, 0x77,
      0xE1,
      0xFF,
  };
  auto res = konamiDecompressLzss(stream, 0);
  check(res.ok(), "lzss synthetic decode ok");
  const std::vector<std::uint8_t> expect = {
      'A', 'B', 'C', 0x00, 0x55, 0x00, 0x66, 0x77, 0x77, 0x77, 0x00, 0x00, 0x00};
  check(res.value == expect, "lzss synthetic exact bytes match");

  // Truncated refusal
  auto bad = konamiDecompressLzss(std::span<const std::uint8_t>(stream.data(), 5), 0);
  check(!bad.ok(), "lzss truncated header refused");

  // LoROM address conversion
  check(konamiLoRomToFileOffset(0x8000, 0x1D) == 0xE8000u, "LoROM $1D:8000 -> 0xE8000");
  check(konamiLoRomToFileOffset(0x8000, 0x9F) == 0xF8000u, "LoROM $9F:8000 -> 0xF8000");
}

void testRefusalsAndCurves() {
  using namespace akseq::codec::snes;
  // Tiny buffer refused
  std::vector<std::uint8_t> tiny(100, 0);
  check(!decodeKonamiSnesSpc(tiny).ok(), "tiny buffer refused");
  std::vector<std::uint8_t> blank(0x10180, 0);
  check(!probeKonamiSnesSpc(std::span<const std::uint8_t>(blank.data() + 0x100, 0x10000)).isKonami,
        "blank ARAM rejected");

  // Curves & tempo math
  check(std::abs(konamiBpmFor(KonamiSnesVersion::V1, 0xFF) - 311.279) < 0.5, "V1 tempo FF BPM");
  check(std::abs(konamiBpmFor(KonamiSnesVersion::V6, 0xFF) - 155.640) < 0.5, "V6 tempo FF BPM");
  check(konamiSnesVolumeScalar(KonamiSnesVersion::V1, 64) == 64, "V1 volume linear");
  check(konamiSnesVolumeScalar(KonamiSnesVersion::V6, 64) == 9, "V6 volume table[64]==9");
  check(konamiSnesMidiPan(KonamiSnesVersion::V1, 10) == 64, "V1 centre pan == 64");
  check(konamiSnesMidiPan(KonamiSnesVersion::V6, 20) == 64, "V6 centre pan == 64");
  check(konamiSnesMidiPan(KonamiSnesVersion::V6, 40) == 0, "V6 pan 40 == hard left (0)");
  check(konamiSnesMidiPan(KonamiSnesVersion::V6, 0) == 127, "V6 pan 0 == hard right (127)");
  check(konamiNoteDurRateMax(KonamiSnesVersion::V1) == 101u, "V1 durRateMax == 101 (0x65)");
}

int testCorpus(const std::filesystem::path& dir) {
  using namespace akseq;
  using namespace akseq::codec::snes;

  int c3Count = 0, c3Sfx = 0;
  std::size_t c3Notes = 0;
  int dxCount = 0, dxSfx = 0;
  std::size_t dxNotes = 0;
  bool checkedC3Sfx = false, checkedDxSfx = false;

  std::vector<std::filesystem::path> spcs;
  std::filesystem::path c3RomPath;
  for (const auto& ent : std::filesystem::recursive_directory_iterator(dir)) {
    if (!ent.is_regular_file()) continue;
    if (ent.path().extension() == ".spc") {
      spcs.push_back(ent.path());
    } else if (ent.path().extension() == ".sfc" &&
               ent.path().filename().string().find("Contra III") != std::string::npos) {
      c3RomPath = ent.path();
    }
  }
  std::sort(spcs.begin(), spcs.end());

  for (const auto& p : spcs) {
    const auto bytes = readFile(p);
    if (bytes.size() < 0x10180) continue;
    std::string game(reinterpret_cast<const char*>(bytes.data() + 0x4E), 32);
    game.erase(game.find('\0') == std::string::npos ? game.size() : game.find('\0'));
    const bool isC3 = game.find("Contra III") != std::string::npos;
    const bool isDx = game.find("Dracula X") != std::string::npos;
    if (!isC3 && !isDx) continue;

    auto res = decodeKonamiSnesSpc(bytes);
    check(res.ok(), p.filename().string() + ": decode ok (" + res.error.detail + ")");
    if (!res.ok()) continue;

    if (isC3) {
      ++c3Count;
      c3Notes += res.value.sequence.noteCount;
      check(res.value.probe.version == KonamiSnesVersion::V1, p.filename().string() + ": V1");
    } else {
      ++dxCount;
      dxNotes += res.value.sequence.noteCount;
      check(res.value.probe.version == KonamiSnesVersion::V6, p.filename().string() + ": V6");
    }

    // Determinism check on first file of each game.
    if ((isC3 && c3Count == 1) || (isDx && dxCount == 1)) {
      auto res2 = decodeKonamiSnesSpc(bytes);
      check(res2.ok() && res2.value.sequence.noteCount == res.value.sequence.noteCount,
            p.filename().string() + ": deterministic decode");
    }

    // Bank + bridge + hub check.
    std::vector<std::int32_t> progMap, percMap;
    std::string bankDetail;
    auto bank = play::buildKonamiSnesSpcBankForImport(bytes, res.value, &progMap, &percMap, &bankDetail);
    check(bank != nullptr && !bank->articulations.empty(),
          p.filename().string() + ": bank built (" + bankDetail + ")");

    hub::DocumentProjectionOptions opts;
    opts.sourceDriver = "konamisnes";
    opts.sourceName = res.value.songName;
    auto proj = hub::projectDocument(res.value.sequence, bank.get(), opts);
    check(proj.projected && !proj.score.tracks.empty(), p.filename().string() + ": hub projected");

    // Dracula X 4-issue regressions:
    const std::string fn = p.filename().string();
    if (isDx && fn == "dx-03.spc") {
      // Issue #1: $F6/$F7 volta repeats must not truncate dx-03 (was 213 notes / 768 ticks).
      check(res.value.sequence.noteCount > 2000,
            "dx-03 noteCount > 2000 (got " + std::to_string(res.value.sequence.noteCount) + ")");
      std::int32_t maxEnd = 0;
      for (const auto& tr : res.value.sequence.tracks) maxEnd = std::max(maxEnd, tr.endTick);
      check(maxEnd >= 5184, "dx-03 endTick >= 5184 (got " + std::to_string(maxEnd) + ")");
      // Issue #3: curved VOL_TABLE amplitude under $FC 64 15 (chanVol=100) must be <= 0.10.
      bool sawCurvedLowNote = false;
      bool sawEnvelopes = false;
      for (const auto& tr : proj.score.tracks) {
        if (!tr.envelopes.empty()) sawEnvelopes = true;
        for (const auto& n : tr.notes) {
          if (n.velocity > 0.0 && n.velocity <= 0.10) sawCurvedLowNote = true;
        }
      }
      check(sawCurvedLowNote, "dx-03 has curved low-amplitude note (<= 0.10)");
      check(sawEnvelopes, "dx-03 $FC ProgramChangeVol populates track envelopes");
      // Issue #4: All 12 real drum rows (0..11) with drumUnityKey set and negative rootKey preserved.
      int drumRows = 0;
      bool drum0NegRoot = false;
      for (const auto& art : bank->articulations) {
        if (art.drumUnityKey >= 0) {
          ++drumRows;
          if (art.drumUnityKey == 0) {
            const double rateSemis =
                art.storedRateHz > 0 ? 12.0 * std::log2(static_cast<double>(art.storedRateHz) / 44100.0) : 0.0;
            const int effRoot = art.unityKey + static_cast<int>(std::lround(rateSemis));
            if (effRoot < 0) drum0NegRoot = true;
          }
        }
      }
      check(drumRows == 12, "dx-03 has 12 drum rows (got " + std::to_string(drumRows) + ")");
      check(drum0NegRoot, "dx-03 drum 0 preserves negative effective rootKey (-6)");
      bool badUnrouted = false;
      for (const auto& line : proj.report) {
        if (line.find("unrouted") != std::string::npos &&
            line.find("0 unrouted") == std::string::npos) {
          badUnrouted = true;
        }
      }
      check(!badUnrouted, "dx-03 drums routed without unrouted hits");
      // Verify all hub drum program changes actually point to a drum instrument in the score.
      std::size_t routedDrumHits = 0;
      std::size_t unroutedDrumHits = 0;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& pc : tr.programs) {
          if (pc.instrumentId.empty()) continue;
          for (const auto& inst : proj.score.instruments) {
            if (inst.id == pc.instrumentId && inst.kind == hub::HubInstrument::Kind::Drum) {
              ++routedDrumHits;
              break;
            }
          }
        }
      }
      for (const auto& line : proj.report) {
        if (line.find("drum hits") != std::string::npos &&
            line.find("unrouted=") != std::string::npos &&
            line.find("unrouted=0") == std::string::npos) {
          ++unroutedDrumHits;
        }
      }
      check(routedDrumHits > 0 && unroutedDrumHits == 0,
            "dx-03 drum hits routed=" + std::to_string(routedDrumHits) +
                " unrouted=" + std::to_string(unroutedDrumHits));
      // Render brief stereo audio slice via SdspEngine and verify finite non-silent output.
      play::SdspEngineConfig ecfg;
      ecfg.sampleRate = 32000;
      play::SdspEngine engine;
      std::string err;
      const auto plan = play::scheduleFromHub(proj.score);
      // Load raw BRR sample sources from the SPC ARAM for native playback check.
      const auto aramSpan = std::span<const std::uint8_t>(bytes.data() + 0x100u, 0x10000u);
      for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
        const auto src = play::sdspSampleFromAram(
            aramSpan, res.value.probe.dirPage, static_cast<int>(bank->articulations[i].sourceDirSlot));
        if (src.has_value()) {
          ecfg.samples.push_back(*src);
        } else {
          ecfg.samples.push_back(play::SdspSampleSource{});
        }
      }
      if (engine.configure(ecfg, plan, &err)) {
        std::vector<float> left(32000, 0.0f);
        std::vector<float> right(32000, 0.0f);
        engine.render(left.data(), right.data(), 32000);
        bool finite = true;
        float peak = 0.0f;
        for (float s : left) {
          if (!std::isfinite(s)) finite = false;
          peak = std::max(peak, std::abs(s));
        }
        for (float s : right) {
          if (!std::isfinite(s)) finite = false;
          peak = std::max(peak, std::abs(s));
        }
        check(finite && peak > 1e-4f,
              "dx-03 SdspEngine renders finite non-silent audio (peak=" + std::to_string(peak) + ")");
      }
      // Verify $F3 PitchSlide events survived without Event::raw overflow into Category.
      std::size_t rawSlides = 0, hubSlides = 0;
      for (const auto& tr : res.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xF3u) {
            check(ev.category == akseq::codec::akao::Category::Control, "dx-03 $F3 keeps Category::Control");
            ++rawSlides;
          }
        }
      }
      for (const auto& tr : proj.score.tracks) hubSlides += tr.slides.size();
      check(rawSlides >= 20 && hubSlides >= 20,
            "dx-03 $F3 pitch slides preserved raw=" + std::to_string(rawSlides) +
                " hub=" + std::to_string(hubSlides));
      // Verify dx-03 trk 0 t=384 ($FA DF C2 D8, SR=2) uses -60 dB decay (~84.88 s, > 80 s),
      // and inst 23 (ADSR 8F F3, SR=19) uses ~1.768 s (> 1.5 s).
      double trk0t384Sd = 0.0;
      if (!proj.score.tracks.empty()) {
        for (const auto& env : proj.score.tracks[0].envelopes) {
          if (env.tick == 384) { trk0t384Sd = env.sustainDecaySeconds; break; }
        }
      }
      check(trk0t384Sd > 80.0,
            "dx-03 trk0 t=384 SR=2 sustainDecaySeconds > 80 s (got " + std::to_string(trk0t384Sd) + ")");
      bool sawInst23Sr19 = false;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& env : tr.envelopes) {
          if (env.sustainDecaySeconds > 1.5 && env.sustainDecaySeconds < 2.0) {
            sawInst23Sr19 = true;
            break;
          }
        }
        if (sawInst23Sr19) break;
      }
      check(sawInst23Sr19, "dx-03 SR=19 envelope uses -60 dB decay (> 1.5 s, ~1.768 s)");
    } else if (isDx && fn == "dx-05.spc") {
      std::size_t slurCount = 0;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& n : tr.notes) {
          if (n.slurred) ++slurCount;
        }
      }
      check(slurCount > 0, "dx-05 projects slurred/legato notes (got " + std::to_string(slurCount) + ")");
      // Verify Ch 3 (trk 2) t=300 cymbal swell ($FA E0 E2 D2).
      bool sawSlowCymbal = false;
      if (proj.score.tracks.size() > 2) {
        for (const auto& env : proj.score.tracks[2].envelopes) {
          if (env.tick == 300) {
            sawSlowCymbal = env.attackSeconds > 3.0 && !env.linearRelease && env.releaseSeconds > 1.0;
          }
        }
      }
      check(sawSlowCymbal, "dx-05 ch3 t=300 has slow attack (>3s) + exp release (>1s)");
      // Verify drum 0 (hihat, srcn=8, filter=2 shift=11 chaotic loop) renders noisy hihat
      // (max autocorrelation < 0.45 vs tonal 0.755 without persistent p1/p2 loop unroll)
      // and right-biased pan (pan=16 -> rmsR > rmsL).
      bool checkedDrum0 = false;
      std::string drum0InstId;
      for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
        if (bank->articulations[i].drumUnityKey == 0) {
          const std::string suffix = ":" + std::to_string(i);
          for (const auto& inst : proj.score.instruments) {
            for (const auto& reg : inst.regions) {
              if (reg.sample.ends_with(suffix)) {
                drum0InstId = inst.id;
                break;
              }
            }
            if (drum0InstId.empty()) {
              for (const auto& rec : inst.drumRecords) {
                if (rec.sample.ends_with(suffix)) {
                  drum0InstId = inst.id;
                  break;
                }
              }
            }
            if (!drum0InstId.empty()) break;
          }
          break;
        }
      }
      if (!drum0InstId.empty() && proj.score.tracks.size() > 5) {
        const auto& tr5 = proj.score.tracks[5];
        int hitTick = -1;
        hub::HubNote hitNote;
        std::string curInst;
        std::size_t pIdx = 0;
        for (const auto& n : tr5.notes) {
          while (pIdx < tr5.programs.size() && tr5.programs[pIdx].tick <= n.startTick) {
            curInst = tr5.programs[pIdx].instrumentId;
            ++pIdx;
          }
          if (curInst == drum0InstId) {
            hitTick = n.startTick;
            hitNote = n;
            break;
          }
        }
        if (hitTick >= 0) {
          hub::HubScore mini = proj.score;
          mini.tracks.clear();
          hub::HubTrack mt;
          mt.id = 5;
          mt.name = tr5.name;
          mt.programs.push_back(hub::HubProgramChange{0, -1, drum0InstId});
          hub::HubNote mn = hitNote;
          mn.startTick = 0;
          mn.durationTicks = std::max<std::int32_t>(hitNote.durationTicks, 192);
          mn.velocity = 1.0;
          mt.notes.push_back(mn);
          for (const auto& c : tr5.controls) {
            if (c.tick <= hitTick) {
              if (c.param == hub::HubLevelParam::Pan || c.param == hub::HubLevelParam::Volume) {
                hub::HubControlPoint mc = c;
                mc.tick = 0;
                mc.fadeTicks = 0;
                mt.controls.push_back(mc);
              }
            }
          }
          for (const auto& env : tr5.envelopes) {
            if (env.tick <= hitTick) {
              hub::HubAdsrLane me = env;
              me.tick = 0;
              mt.envelopes.push_back(me);
            }
          }
          mini.tracks.push_back(std::move(mt));
          play::SdspEngineConfig ecfg;
          ecfg.sampleRate = 32000;
          const auto aramSpan = std::span<const std::uint8_t>(bytes.data() + 0x100u, 0x10000u);
          for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
            const auto src = play::sdspSampleFromAram(
                aramSpan, res.value.probe.dirPage, static_cast<int>(bank->articulations[i].sourceDirSlot));
            ecfg.samples.push_back(src.has_value() ? *src : play::SdspSampleSource{});
          }
          play::SdspEngine eng;
          std::string eerr;
          if (eng.configure(ecfg, play::scheduleFromHub(mini), &eerr)) {
            constexpr std::size_t kFrames = 4800;  // 150 ms
            std::vector<float> l(kFrames, 0.0f), r(kFrames, 0.0f);
            eng.render(l.data(), r.data(), kFrames);
            double sumL = 0.0, sumR = 0.0;
            std::vector<double> mono(kFrames, 0.0);
            for (std::size_t i = 0; i < kFrames; ++i) {
              sumL += static_cast<double>(l[i]) * l[i];
              sumR += static_cast<double>(r[i]) * r[i];
              mono[i] = 0.5 * (static_cast<double>(l[i]) + r[i]);
            }
            const double rmsL = std::sqrt(sumL / kFrames);
            const double rmsR = std::sqrt(sumR / kFrames);
            const std::size_t s0 = 640, s1 = 2560;  // 20ms..80ms
            double denom = 0.0;
            for (std::size_t i = s0; i < s1; ++i) denom += mono[i] * mono[i];
            double maxAc = 0.0;
            if (denom > 1e-12) {
              for (std::size_t lag = 12; lag <= 80; ++lag) {
                double acc = 0.0;
                for (std::size_t i = s0; i + lag < s1; ++i) acc += mono[i] * mono[i + lag];
                maxAc = std::max(maxAc, acc / denom);
              }
            }
            check(denom > 1e-10 && maxAc < 0.45,
                  "dx-05 ch6 drum 0 renders chaotic hihat (max_ac=" + std::to_string(maxAc) + " < 0.45)");
            check(rmsR > rmsL,
                  "dx-05 ch6 drum 0 pan=16 renders right-biased (rmsL=" + std::to_string(rmsL) +
                      " rmsR=" + std::to_string(rmsR) + ")");
            checkedDrum0 = true;
          }
        }
      }
      check(checkedDrum0, "dx-05 ch6 drum 0 render check ran");
    } else if (isC3 && fn == "01 Red Falcon's Revenge.spc") {
      int ch2Fade = 0, ch2Delay = 0, ch4Fade = 0;
      if (proj.score.tracks.size() > 3) {
        for (const auto& v : proj.score.tracks[1].vibratos) {
          if (v.depthCents > 0.0) { ch2Fade = v.fadeTicks; ch2Delay = v.delayTicks; }
        }
        for (const auto& v : proj.score.tracks[3].vibratos) {
          if (v.depthCents > 0.0) { ch4Fade = v.fadeTicks; }
        }
      }
      check(ch2Delay == 100, "c3_01 ch2 vibrato delayTicks == 100 (got " + std::to_string(ch2Delay) + ")");
      check(ch2Fade == 50, "c3_01 ch2 vibrato fadeTicks == 50 (got " + std::to_string(ch2Fade) + ")");
      check(ch4Fade == 50, "c3_01 ch4 vibrato fadeTicks == 50 (got " + std::to_string(ch4Fade) + ")");
    } else if (isC3 && fn == "04 Tearing Up the Turnpike.spc") {
      // V1 durRate=100 is NOT slurred (slur threshold is 101 / $65), so trk4 t=1674 jet note
      // must NOT slur into t=1776 bass, and t=1872 brass must NOT slur into t=1890.
      bool found1776 = false, slurred1776 = true;
      bool found1890 = false, slurred1890 = true;
      double trk4t0Rate = 0.0;
      if (proj.score.tracks.size() > 4) {
        for (const auto& n : proj.score.tracks[4].notes) {
          if (n.startTick == 1776) { found1776 = true; slurred1776 = n.slurred; }
          if (n.startTick == 1890) { found1890 = true; slurred1890 = n.slurred; }
        }
        for (const auto& v : proj.score.tracks[4].vibratos) {
          if (v.tick == 0 && v.depthCents > 0.0) { trk4t0Rate = v.rateHz; break; }
        }
      }
      check(found1776 && !slurred1776,
            "c3_04 trk4 t=1776 bass after dr=100 jet note is NOT slurred");
      check(found1890 && !slurred1890,
            "c3_04 trk4 t=1890 brass after dr=100 note is NOT slurred");
      check(trk4t0Rate > 35.0,
            "c3_04 trk4 t=0 $E4 14 AA 50 uses unsigned rate (~36.3 Hz, got " +
                std::to_string(trk4t0Rate) + ")");
    } else if (isC3 && fn == "07 Nesting in the Sands.spc") {
      int ch2Fade = 0;
      if (proj.score.tracks.size() > 1) {
        for (const auto& v : proj.score.tracks[1].vibratos) {
          if (v.depthCents > 0.0) ch2Fade = v.fadeTicks;
        }
      }
      check(ch2Fade == 15, "c3_07 ch2 vibrato fadeTicks == 15 (got " + std::to_string(ch2Fade) + ")");
    } else if (isC3 && fn == "15 Cease Fire.spc") {
      double ch2Rate = 0.0;
      if (proj.score.tracks.size() > 1) {
        for (const auto& v : proj.score.tracks[1].vibratos) {
          if (v.depthCents > 0.0) { ch2Rate = v.rateHz; break; }
        }
      }
      check(std::abs(ch2Rate - 2.594) < 0.05,
            "c3_15 ch2 vibrato uses tempo 0x44 (rateHz ~= 2.594, got " + std::to_string(ch2Rate) + ")");
    } else if (isDx && fn == "dx-09.spc") {
      check(res.value.sequence.noteCount > 1600,
            "dx-09 noteCount > 1600 (got " + std::to_string(res.value.sequence.noteCount) + ")");
      std::size_t vibCount = 0, slideCount = 0, fadeCount = 0;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& v : tr.vibratos) {
          if (v.depthCents > 0.0 && v.rateHz > 0.0) ++vibCount;
        }
        slideCount += tr.slides.size();
        for (const auto& c : tr.controls) {
          if (c.param == hub::HubLevelParam::Volume && c.fadeTicks > 0) ++fadeCount;
        }
      }
      check(vibCount > 0, "dx-09 projects vibrato points (got " + std::to_string(vibCount) + ")");
      check(slideCount > 0, "dx-09 projects pitch slides (got " + std::to_string(slideCount) + ")");
      check(fadeCount > 0, "dx-09 projects $EF volume fades (got " + std::to_string(fadeCount) + ")");
    } else if (isDx && fn == "dx-10.spc") {
      check(res.value.sequence.noteCount > 1800,
            "dx-10 noteCount > 1800 (got " + std::to_string(res.value.sequence.noteCount) + ")");
    }

    KonamiSnesTargetOptions topts;
    topts.programMap = progMap;
    topts.percMap = percMap;
    topts.percPan.assign(0x60, -1);
    for (const auto& pi : res.value.percussion) {
      if (pi.note < topts.percPan.size()) {
        topts.percPan[pi.note] =
            static_cast<std::int16_t>(konamiSnesMidiPan(res.value.probe.version, pi.instr.pan));
      }
    }
    topts.version = res.value.probe.version;
    topts.headTempoPeriod = konamiSnesTempoPeriodFor(res.value.probe.version, res.value.headTempo);
    auto bridged = konamiSnesToAkao(res.value.sequence, topts);
    check(bridged.sequence.noteCount > 0, p.filename().string() + ": bridged has notes");

    // Regression: PSF bridge/bank contract for Konami SNES (drums < 128, key 60, identity map,
    // normalized drum unityKey, no melodic collision on compactBankForExport).
    const std::string bfn = p.filename().string();
    if (bfn == "dx-03.spc" || bfn == "02 Ground Zero.spc") {
      check(bank->programMapIsSourceDialect, bfn + ": raw bank marks programMapIsSourceDialect");
      check(bank->sampleSize == bank->samples.size(), bfn + ": bank.sampleSize populated");
      check(bank->percussionRows > 0, bfn + ": bank.percussionRows > 0");

      std::set<int> expectedRows;
      std::set<int> expectedDrumRows;
      for (const auto& tr : res.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.category == codec::akao::Category::Control && ev.mnemonic != nullptr) {
            const std::string_view mn(ev.mnemonic);
            if (mn == "ProgramChange" && ev.operandBytes >= 1 &&
                ev.raw[0] < progMap.size() && progMap[ev.raw[0]] >= 0) {
              expectedRows.insert(progMap[ev.raw[0]]);
            } else if (mn == "ProgramChangeVol" && ev.operandBytes >= 2 &&
                       ev.raw[1] < progMap.size() && progMap[ev.raw[1]] >= 0) {
              expectedRows.insert(progMap[ev.raw[1]]);
            }
          } else if (ev.category == codec::akao::Category::Note && ev.mnemonic != nullptr &&
                     std::string_view(ev.mnemonic) == "Percussion") {
            if (ev.key >= 0 && static_cast<std::size_t>(ev.key) < percMap.size() &&
                percMap[static_cast<std::size_t>(ev.key)] >= 0) {
              const int r = percMap[static_cast<std::size_t>(ev.key)];
              expectedRows.insert(r);
              expectedDrumRows.insert(r);
            }
          }
        }
      }
      for (const int r : expectedRows) {
        check(r >= 0 && r < 128, bfn + ": used row " + std::to_string(r) + " < 128");
      }
      check(!expectedDrumRows.empty(), bfn + ": has used drum rows");

      std::set<int> bridgedA1;
      int maxA1 = -1;
      for (std::size_t ti = 0; ti < bridged.sequence.tracks.size(); ++ti) {
        const auto& tr = bridged.sequence.tracks[ti];
        int curProg = -1;
        for (const auto& ev : tr.events) {
          if (ev.category == codec::akao::Category::Control && ev.opcode == 0xA1 &&
              ev.operandBytes >= 1) {
            curProg = static_cast<int>(ev.raw[0]);
            bridgedA1.insert(curProg);
            maxA1 = std::max(maxA1, curProg);
          } else if (ev.category == codec::akao::Category::Note &&
                     expectedDrumRows.count(curProg) != 0) {
            check(ev.key == 60, bfn + ": drum note emitted at key 60 (got " +
                                    std::to_string(ev.key) + ")");
          }
        }
      }
      for (const int r : expectedRows) {
        check(bridgedA1.count(r) != 0,
              bfn + ": bridged sequence emits 0xA1 for row " + std::to_string(r));
      }

      const auto bridgedBank = play::bankForBridgedAkao(*bank, /*normalizeLowDrumUnityTo60=*/true);
      check(!bridgedBank->programMapIsSourceDialect, bfn + ": bridged bank clears source-dialect flag");
      for (const int r : expectedDrumRows) {
        const std::size_t resolved = bridgedBank->articulationForProgram(r);
        check(resolved == static_cast<std::size_t>(r),
              bfn + ": bridged bank maps drum 0xA1 " + std::to_string(r) + " to itself");
        const auto& art = bridgedBank->articulations[resolved];
        check(art.drumUnityKey == 60, bfn + ": bridged drum unityKey normalized (drumUnityKey=60)");
        check(art.unityKey >= 0 && art.unityKey <= 127,
              bfn + ": bridged drum unityKey in [0,127] (got " + std::to_string(art.unityKey) + ")");
      }
      const std::size_t span = static_cast<std::size_t>(std::max(maxA1, 0) + 1);
      const auto compact = play::compactBankForExport(*bridgedBank, span);
      check(!compact.empty(), bfn + ": compactBankForExport succeeds for span " + std::to_string(span));
      for (const int r : expectedDrumRows) {
        const std::size_t cArt = compact.articulationForProgram(r);
        check(cArt < compact.articulations.size() &&
                  compact.articulations[cArt].drumUnityKey == 60,
              bfn + ": compact bank preserves drum row " + std::to_string(r));
      }
    }

    // Resident SFX check (once per game).
    const auto aram = std::span<const std::uint8_t>(bytes.data() + 0x100, 0x10000);
    if (isC3 && !checkedC3Sfx) {
      checkedC3Sfx = true;
      auto sfxs = scanKonamiSnesSfx(aram, res.value.probe);
      c3Sfx = static_cast<int>(sfxs.size());
      check(c3Sfx >= 90, "Contra III resident SFX count >= 90 (got " + std::to_string(c3Sfx) + ")");
      if (!sfxs.empty()) {
        auto sfxSpc = buildKonamiSnesSfxSpc(bytes, sfxs.front().headerAram);
        check(sfxSpc.ok() && decodeKonamiSnesSpc(sfxSpc.value).ok(), "Contra III SFX[0] decodes");
      }
    }
    if (isDx && !checkedDxSfx) {
      checkedDxSfx = true;
      auto sfxs = scanKonamiSnesSfx(aram, res.value.probe);
      dxSfx = static_cast<int>(sfxs.size());
      check(dxSfx >= 70, "Dracula X resident SFX count >= 70 (got " + std::to_string(dxSfx) + ")");
      if (!sfxs.empty()) {
        auto sfxSpc = buildKonamiSnesSfxSpc(bytes, sfxs.front().headerAram);
        check(sfxSpc.ok() && decodeKonamiSnesSpc(sfxSpc.value).ok(), "Dracula X SFX[0] decodes");
      }
    }
  }

  // Contra III ROM check.
  if (!c3RomPath.empty() && std::filesystem::exists(c3RomPath)) {
    const auto rom = readFile(c3RomPath);
    check(isKonamiSnesRom(rom), "Contra III ROM probed");
    auto songs = scanKonamiRomSongs(rom);
    check(songs.ok() && songs.value.size() >= 10,
          "Contra III ROM songs >= 10 (got " + (songs.ok() ? std::to_string(songs.value.size()) : songs.error.detail) + ")");
    if (songs.ok() && !songs.value.empty()) {
      auto spc = buildKonamiRomSongSpc(rom, 0);
      check(spc.ok() && decodeKonamiSnesSpc(spc.value).ok(), "Contra III ROM song 0 builds & decodes");
      std::set<std::string> titles;
      for (const auto& s : songs.value) titles.insert(s.title);
      check(titles.count("Point of Entry / Tearing Up the Turnpike") == 1,
            "Contra III ROM titles include Point of Entry / Tearing Up the Turnpike");
      check(titles.count("No Man's Land") == 1 && titles.count("The Final Gauntlet") == 1 &&
                titles.count("Mission Accomplished") == 1 && titles.count("Cease Fire") == 1,
            "Contra III ROM titles include No Man's Land, Final Gauntlet, Mission Accomplished, Cease Fire");
    }
    auto sfxs = locateKonamiRomSfx(rom);
    check(sfxs.ok() && sfxs.value.size() >= 90,
          "Contra III ROM SFX >= 90 (got " + (sfxs.ok() ? std::to_string(sfxs.value.size()) : sfxs.error.detail) + ")");
    if (sfxs.ok() && !sfxs.value.empty()) {
      auto sfxSpc = buildKonamiRomSfxSpc(rom, sfxs.value.front().headerAram);
      check(sfxSpc.ok() && decodeKonamiSnesSpc(sfxSpc.value).ok(), "Contra III ROM SFX[0] decodes");
    }
  }

  std::printf("konami_spc corpus: Contra3=%d SPCs (%zu notes, %d SFX), DraculaX=%d SPCs (%zu notes, %d SFX)\n",
              c3Count, c3Notes, c3Sfx, dxCount, dxNotes, dxSfx);
  check(c3Count == 15, "expected 15 Contra III SPCs");
  check(dxCount == 20, "expected 20 Dracula X SPCs");
  return gFailures == 0 ? 0 : 1;
}

}  // namespace

int main() {
  testKonamiLzssSynthetic();
  testRefusalsAndCurves();
#ifdef AKSEQ_KONAMI_DIR
  const std::filesystem::path dir = AKSEQ_KONAMI_DIR;
#else
  const std::filesystem::path dir = "KonamiSNES";
#endif
  if (!std::filesystem::is_directory(dir)) {
    if (gFailures != 0) return 1;
    std::printf("SKIP: KonamiSNES/ fixture directory not present\n");
    return 3;
  }
  return testCorpus(dir);
}
