// Akao Sequencer -- Konami SNES (V1-V6) -> AKAO-shaped playback bridge & curve tables.
// Tables copied from VGMTrans `formats/KonamiSnes/KonamiSnesSeq.cpp` (zlib).

#include "akseq/codec/snes/konami_to_akao.h"

#include "akseq/codec/snes/akao_snes_v1.h"          // kBpmPerPeriod
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6Ff7NoteOpcode

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace akseq::codec::snes {
namespace {

using akao::Category;
using akao::Event;
using akao::Sequence;
using akao::Track;

constexpr std::array<std::uint8_t, 21> kPanLeftV1 = {
    0x00, 0x05, 0x0C, 0x14, 0x1E, 0x28, 0x32, 0x3C, 0x46, 0x50, 0x59,
    0x62, 0x69, 0x6F, 0x74, 0x78, 0x7B, 0x7D, 0x7E, 0x7E, 0x7F};
constexpr std::array<std::uint8_t, 21> kPanRightV1 = {
    0x7F, 0x7E, 0x7E, 0x7D, 0x7B, 0x78, 0x74, 0x6F, 0x69, 0x62, 0x59,
    0x50, 0x46, 0x3C, 0x32, 0x28, 0x1E, 0x14, 0x0C, 0x05, 0x00};

constexpr std::array<std::uint8_t, 21> kPanLeftV2 = {
    0x00, 0x0A, 0x18, 0x28, 0x3C, 0x50, 0x64, 0x78, 0x8C, 0xA0, 0xB2,
    0xC4, 0xD2, 0xDE, 0xE8, 0xF0, 0xF6, 0xFA, 0xFC, 0xFC, 0xFE};
constexpr std::array<std::uint8_t, 21> kPanRightV2 = {
    0xFE, 0xFC, 0xFC, 0xFA, 0xF6, 0xF0, 0xE8, 0xDE, 0xD2, 0xC4, 0xB2,
    0xA0, 0x8C, 0x78, 0x64, 0x50, 0x3C, 0x28, 0x18, 0x0A, 0x00};

constexpr std::array<std::uint8_t, 42> kPanTable = {
    0x00, 0x04, 0x08, 0x0E, 0x14, 0x1A, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x5A,
    0x64, 0x6E, 0x78, 0x82, 0x8C, 0x96, 0xA0, 0xA8, 0xB0, 0xB8, 0xC0, 0xC8, 0xD0, 0xD6,
    0xDC, 0xE0, 0xE4, 0xE8, 0xEC, 0xF0, 0xF4, 0xF6, 0xF8, 0xFA, 0xFC, 0xFE, 0xFE, 0xFE};

constexpr std::array<std::uint8_t, 128> kVolTable = {
    0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02, 0x02,
    0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x04, 0x04,
    0x04, 0x04, 0x04, 0x04, 0x05, 0x05, 0x05, 0x05, 0x06, 0x06, 0x07, 0x07, 0x07, 0x07, 0x08, 0x08,
    0x09, 0x09, 0x0A, 0x0A, 0x0A, 0x0A, 0x0B, 0x0B, 0x0C, 0x0C, 0x0D, 0x0D, 0x0E, 0x0F, 0x10, 0x10,
    0x11, 0x12, 0x13, 0x14, 0x15, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1B, 0x1C, 0x1D, 0x1E, 0x20, 0x22,
    0x23, 0x24, 0x26, 0x28, 0x2A, 0x2C, 0x2D, 0x2F, 0x31, 0x33, 0x35, 0x38, 0x3A, 0x3D, 0x40, 0x43,
    0x46, 0x49, 0x4C, 0x4F, 0x52, 0x56, 0x5A, 0x5E, 0x62, 0x66, 0x6B, 0x6F, 0x73, 0x77, 0x7B, 0x7F};

constexpr std::array<std::uint16_t, 11> kV1Delta = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

[[nodiscard]] int nearestDeltaIndex(int ticks) noexcept {
  int best = 0;
  int bestErr = 1 << 30;
  for (int i = 0; i < 11; ++i) {
    const int err = std::abs(static_cast<int>(kV1Delta[static_cast<std::size_t>(i)]) - ticks);
    if (err < bestErr) {
      bestErr = err;
      best = i;
    }
  }
  return best;
}

}  // namespace

std::uint16_t konamiSnesTempoPeriodFor(KonamiSnesVersion version, std::uint8_t tempo) noexcept {
  const double bpm = konamiBpmFor(version, tempo);
  const double period = bpm / kBpmPerPeriod;
  if (!(period > 0.0) || period > 65535.0) return 0;
  return static_cast<std::uint16_t>(std::llround(period));
}

std::uint8_t konamiSnesVolumeScalar(KonamiSnesVersion version, std::uint8_t vel7) noexcept {
  const std::uint8_t v = std::clamp<std::uint8_t>(vel7 & 0x7Fu, 1u, 127u);
  if (version == KonamiSnesVersion::V1) return v;
  return std::max<std::uint8_t>(kVolTable[v], 1u);
}

void konamiSnesPanGains(KonamiSnesVersion version, std::uint8_t pan,
                        double* leftOut, double* rightOut) noexcept {
  double l = 0.5;
  double r = 0.5;
  if (version == KonamiSnesVersion::V1) {
    const std::size_t idx = std::min<std::size_t>(pan, 20u);
    l = static_cast<double>(kPanLeftV1[idx]) / 127.0;
    r = static_cast<double>(kPanRightV1[idx]) / 127.0;
  } else if (version == KonamiSnesVersion::V2) {
    const std::size_t idx = std::min<std::size_t>(pan, 20u);
    l = static_cast<double>(kPanLeftV2[idx]) / 254.0;
    r = static_cast<double>(kPanRightV2[idx]) / 254.0;
  } else {
    const std::size_t idx = std::min<std::size_t>(pan, 40u);
    l = static_cast<double>(kPanTable[idx]) / 254.0;
    r = static_cast<double>(kPanTable[40u - idx]) / 254.0;
  }
  if (leftOut != nullptr) *leftOut = l;
  if (rightOut != nullptr) *rightOut = r;
}

std::uint8_t konamiSnesMidiPan(KonamiSnesVersion version, std::uint8_t pan) noexcept {
  double l = 0.5;
  double r = 0.5;
  konamiSnesPanGains(version, pan, &l, &r);
  const double sum = l + r;
  if (sum <= 0.0) return 64u;
  return static_cast<std::uint8_t>(std::clamp<int>(static_cast<int>(std::llround(127.0 * r / sum)), 0, 127));
}

KonamiSnesTargetSong konamiSnesToAkao(const Sequence& landed,
                                      const KonamiSnesTargetOptions& options) {
  KonamiSnesTargetSong result;
  if (landed.driver != akao::SourceDriver::KonamiSnes) {
    result.tally.push_back("REFUSED: not a KonamiSnes sequence");
    return result;
  }
  Sequence& out = result.sequence;
  out.driver = akao::SourceDriver::Akao;
  out.ppqn = landed.ppqn;
  out.snesEcho = landed.snesEcho;
  out.tracks.assign(landed.tracks.size(), Track{});

  std::size_t totalNotes = 0;
  std::size_t unmappedPercHits = 0;
  for (std::size_t t = 0; t < landed.tracks.size(); ++t) {
    Track& trk = out.tracks[t];
    std::int32_t tick = 0;
    int octave = -1;
    int curProg = -1;
    int melodicProg = -1;
    int curPan = -1;
    int melodicPan = -1;
    int curExpr = -1;

    auto push = [&](std::uint8_t op, Category cat, const char* mn,
                    std::initializer_list<std::uint8_t> raw, std::int32_t delta = 0,
                    std::int32_t dur = 0, int key = -1) {
      Event e;
      e.opcode = op;
      e.category = cat;
      e.mnemonic = mn;
      e.tick = tick;
      e.deltaTime = delta;
      e.duration = dur;
      e.key = key;
      e.operandBytes = static_cast<std::uint8_t>(raw.size());
      std::size_t k = 0;
      for (std::uint8_t v : raw) {
        if (k < e.raw.size()) e.raw[k++] = v;
      }
      if (e.operandBytes == 1) e.operand = e.raw[0];
      else if (e.operandBytes >= 2) e.operand = e.raw[0] | (static_cast<std::uint32_t>(e.raw[1]) << 8);
      trk.events.push_back(e);
      tick += delta;
    };

    if (t == 0) {
      push(0xFD, Category::Meter, "TimeSignature", {48, 4});
      push(0xFE, Category::Meter, "Measure", {1, 0});
      if (options.headTempoPeriod > 0) {
        push(0xE8, Category::Tempo, "Tempo",
             {static_cast<std::uint8_t>(options.headTempoPeriod & 0xFFu),
              static_cast<std::uint8_t>(options.headTempoPeriod >> 8)});
      }
    }

    for (const Event& src : landed.tracks[t].events) {
      const std::string_view mn = src.mnemonic != nullptr ? std::string_view(src.mnemonic) : std::string_view();
      if (src.category == Category::Note) {
        const bool isPerc = (mn == "Percussion");
        const int vel7 = (src.velocity > 0) ? static_cast<int>(src.velocity) : 127;
        const int expr = static_cast<int>(konamiSnesVolumeScalar(options.version, static_cast<std::uint8_t>(vel7)));
        if (expr != curExpr) {
          push(0xA8, Category::Control, "Expression", {static_cast<std::uint8_t>(expr)});
          curExpr = expr;
        }
        const int span = std::max(1, src.deltaTime);
        int key = std::clamp(src.key, 0, 127);
        if (isPerc) {
          const int targetProg =
              (src.key >= 0 && static_cast<std::size_t>(src.key) < options.percMap.size())
                  ? options.percMap[static_cast<std::size_t>(src.key)]
                  : -1;
          if (targetProg < 0 || targetProg > 0x7F) {
            const int bi = nearestDeltaIndex(span);
            if (span <= 255 && static_cast<int>(kV1Delta[static_cast<std::size_t>(bi)]) != span) {
              push(0xA2, Category::Control, "NextNoteLength", {static_cast<std::uint8_t>(span)});
            }
            push(static_cast<std::uint8_t>(13 * 11 + bi), Category::Rest, "Rest", {}, span);
            ++unmappedPercHits;
            continue;
          }
          if (targetProg != curProg) {
            push(0xA1, Category::Control, "ProgramChange", {static_cast<std::uint8_t>(targetProg)});
            curProg = targetProg;
          }
          if (static_cast<std::size_t>(src.key) < options.percPan.size()) {
            const int pPan = options.percPan[static_cast<std::size_t>(src.key)];
            if (pPan >= 0 && pPan != curPan) {
              push(0xAA, Category::Control, "Pan", {static_cast<std::uint8_t>(std::clamp(pPan, 0, 127))});
              curPan = pPan;
            }
          }
          key = 60;  // Middle C; bankForBridgedAkao normalizes drum unityKey to match
        } else {
          if (melodicProg >= 0 && melodicProg <= 0x7F && melodicProg != curProg) {
            push(0xA1, Category::Control, "ProgramChange", {static_cast<std::uint8_t>(melodicProg)});
            curProg = melodicProg;
          }
          if (melodicPan >= 0 && curPan != melodicPan) {
            push(0xAA, Category::Control, "Pan", {static_cast<std::uint8_t>(melodicPan)});
            curPan = melodicPan;
          }
        }
        const int oct = key / 12;
        if (oct != octave) {
          push(0xA5, Category::Control, "Octave", {static_cast<std::uint8_t>(oct)});
          octave = oct;
        }
        const int dur = std::clamp(src.duration, 1, span);
        const int bi = nearestDeltaIndex(dur + 2);
        if (span <= 255 && static_cast<int>(kV1Delta[static_cast<std::size_t>(bi)]) != span) {
          push(0xA2, Category::Control, "NextNoteLength", {static_cast<std::uint8_t>(span)});
        }
        push(ff6Ff7NoteOpcode(key, bi), Category::Note, "Note", {}, span, dur, key);
        ++totalNotes;
      } else if (src.category == Category::Tie) {
        const int span = std::max(1, src.deltaTime);
        const int bi = nearestDeltaIndex(span);
        if (span <= 255 && static_cast<int>(kV1Delta[static_cast<std::size_t>(bi)]) != span) {
          push(0xA2, Category::Control, "NextNoteLength", {static_cast<std::uint8_t>(span)});
        }
        push(static_cast<std::uint8_t>(0x84 + bi), Category::Tie, "Tie", {}, span, span);
      } else if (src.category == Category::Rest) {
        const int span = std::max(1, src.deltaTime);
        const int bi = nearestDeltaIndex(span);
        if (span <= 255 && static_cast<int>(kV1Delta[static_cast<std::size_t>(bi)]) != span) {
          push(0xA2, Category::Control, "NextNoteLength", {static_cast<std::uint8_t>(span)});
        }
        push(static_cast<std::uint8_t>(13 * 11 + bi), Category::Rest, "Rest", {}, span);
      } else if (src.category == Category::Tempo && mn == "Tempo" && src.operandBytes >= 1) {
        const std::uint16_t period = konamiSnesTempoPeriodFor(options.version, src.raw[0]);
        if (period > 0) {
          push(0xE8, Category::Tempo, "Tempo",
               {static_cast<std::uint8_t>(period & 0xFFu), static_cast<std::uint8_t>(period >> 8)});
        }
      } else if (src.category == Category::Control) {
        if (mn == "ProgramChange" && src.operandBytes >= 1) {
          const std::size_t idx = src.raw[0];
          const int mapped = idx < options.programMap.size() ? options.programMap[idx] : -1;
          if (mapped >= 0 && mapped <= 0x7F) {
            melodicProg = mapped;
            if (curProg != mapped) {
              push(0xA1, Category::Control, "ProgramChange", {static_cast<std::uint8_t>(mapped)});
              curProg = mapped;
            }
          }
        } else if (mn == "ProgramChangeVol" && src.operandBytes >= 2) {
          const std::size_t idx = src.raw[1];
          const int mapped = idx < options.programMap.size() ? options.programMap[idx] : -1;
          if (mapped >= 0 && mapped <= 0x7F) {
            melodicProg = mapped;
            if (curProg != mapped) {
              push(0xA1, Category::Control, "ProgramChange", {static_cast<std::uint8_t>(mapped)});
              curProg = mapped;
            }
          }
          push(0xA3, Category::Control, "Volume", {static_cast<std::uint8_t>(src.raw[0] >> 1)});
        } else if (mn == "Volume" && src.operandBytes >= 1) {
          push(0xA3, Category::Control, "Volume", {static_cast<std::uint8_t>(src.raw[0] >> 1)});
        } else if (mn == "Pan" && src.operandBytes >= 1) {
          const int p = static_cast<int>(konamiSnesMidiPan(options.version, src.raw[0]));
          melodicPan = p;
          curPan = p;
          push(0xAA, Category::Control, "Pan", {static_cast<std::uint8_t>(p)});
        } else if (mn == "Echo" && src.operandBytes >= 3) {
          const bool on = src.raw[0] != 0 && t < 8 && ((src.raw[0] >> t) & 1u) != 0;
          push(on ? 0xC2 : 0xC3, Category::Control, on ? "ReverbOn" : "ReverbOff", {});
        }
      }
    }

    push(0xA0, Category::End, "End", {});
    trk.endTick = tick;
    trk.reachedEnd = true;
    trk.voiceKind = landed.tracks[t].voiceKind;
    trk.loops = landed.tracks[t].loops;
  }

  if (unmappedPercHits > 0) {
    result.tally.push_back("silenced " + std::to_string(unmappedPercHits) +
                           " unmapped Konami percussion hit(s)");
  }
  out.noteCount = static_cast<int>(totalNotes);
  return result;
}

}  // namespace akseq::codec::snes
