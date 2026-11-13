#include "akseq/codec/snes/lufia_spc.h"

#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::uint16_t kL1HeaderAddr = 0x2800;
constexpr std::uint16_t kL2HeaderAddr = 0x4400;
constexpr std::uint16_t kL1InstrTable = 0x6100;
constexpr std::uint16_t kL2InstrTable = 0x08D2;
constexpr std::uint16_t kL1PercTable = 0x1F62;
constexpr std::uint16_t kL2PercTable = 0x3C10;

std::uint16_t readLe16(std::span<const std::uint8_t> buf, std::size_t off) noexcept {
  return static_cast<std::uint16_t>(buf[off] | (static_cast<std::uint16_t>(buf[off + 1]) << 8));
}

std::string trimName(std::span<const std::uint8_t> bytes) {
  std::string out;
  for (std::uint8_t b : bytes) {
    if (b == 0) break;
    if (b >= 0x20 && b < 0x7F) {
      out.push_back(static_cast<char>(b));
    } else {
      out.push_back(' ');
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

const char* l1SubopName(std::uint8_t sub) noexcept {
  switch (sub) {
    case 0x00: return "edl";
    case 0x01: return "efb";
    case 0x02: return "fir_preset";
    case 0x03: return "eon_on";
    case 0x04: return "eon_off";
    case 0x0B: return "adsr_ar";
    case 0x0C: return "adsr_dr";
    case 0x0D: return "adsr_sl_buggy";
    case 0x0E: return "adsr_sr_buggy";
    case 0x0F: return "evol_l";
    case 0x10: return "evol_r";
    case 0x11: return "non_on";
    case 0x13: return "pmon_on";
    case 0x14: return "noise_clk";
    case 0x15: return "non_off";
    case 0x16: return "evol_lr";
    case 0x17: return "pmon_off";
    default: return "nop";
  }
}

const char* l2SubopName(std::uint8_t sub) noexcept {
  switch (sub) {
    case 0x00: return "edl";
    case 0x01: return "efb";
    case 0x02: return "fir_preset";
    case 0x03: return "eon_on";
    case 0x04: return "eon_off";
    case 0x08: return "adsr_ar";
    case 0x09: return "adsr_dr";
    case 0x0A: return "adsr_sl";
    case 0x0B: return "adsr_sr";
    case 0x0C: return "write_07d3";
    case 0x0D: return "evol_lr";
    case 0x0E: return "evol_l";
    case 0x0F: return "evol_r";
    case 0x10: return "noise_clk";
    case 0x11: return "non_on";
    case 0x12: return "non_off";
    case 0x13: return "pmon_on";
    case 0x14: return "pmon_off";
    case 0x15: return "trem_depth";
    case 0x16: return "vib_depth";
    case 0x17: return "trem_rate";
    case 0x18: return "vib_rate";
    case 0x19: return "vphase_inv_l";
    case 0x1A: return "vphase_inv_r";
    case 0x1B: return "vphase_normal";
    case 0x1C: return "ephase_inv_l";
    case 0x1D: return "ephase_inv_r";
    case 0x1E: return "ephase_normal";
    default: return "nop";
  }
}

bool hasValidTrackPointers(std::span<const std::uint8_t> aram, std::uint16_t hdr, bool isL2) {
  int active = 0;
  for (int tr = 0; tr < 8; ++tr) {
    const std::uint8_t entry = aram[hdr + 0x10 + tr];
    if (entry == 0xFF) continue;
    const std::uint16_t raw = readLe16(aram, hdr + 0x20 + tr * 2);
    const std::uint32_t ptr = isL2 ? (hdr + raw) : raw;
    if (ptr < hdr || ptr >= 0x10000) return false;
    ++active;
  }
  return active > 0;
}

}  // namespace

const char* lufiaVersionId(LufiaVersion version) noexcept {
  switch (version) {
    case LufiaVersion::Lufia1: return "lufia1";
    case LufiaVersion::Lufia2: return "lufia2";
    default: return "unknown";
  }
}

const char* lufiaVersionName(LufiaVersion version) noexcept {
  switch (version) {
    case LufiaVersion::Lufia1: return "Lufia & the Fortress of Doom";
    case LufiaVersion::Lufia2: return "Lufia II: Rise of the Sinistrals";
    default: return "Unknown Neverland SNES";
  }
}

LufiaProbe probeLufiaSpc(std::span<const std::uint8_t> aram,
                         std::span<const std::uint8_t> dsp) {
  LufiaProbe out;
  if (aram.size() < 0x10000) {
    out.reason = "ARAM smaller than 64 KiB";
    return out;
  }

  if (aram[kL1HeaderAddr] == 'S' && aram[kL1HeaderAddr + 1] == 'F' &&
      aram[kL1HeaderAddr + 2] == 'C' && hasValidTrackPointers(aram, kL1HeaderAddr, false)) {
    out.isLufia = true;
    out.version = LufiaVersion::Lufia1;
    out.seqHeaderAram = kL1HeaderAddr;
    out.instrTableAram = kL1InstrTable;
    out.percTableAram = kL1PercTable;
    if (aram[0x16C3] == 0x8F || aram[0x16C3] == 0xE5 || aram[0x16C3] == 0xCD) {
      out.loadSongAram = 0x16C3;
    } else {
      out.loadSongAram = 0x16B1;
    }
    out.dirPage = dsp.size() >= 0x5E ? static_cast<std::uint16_t>(dsp[0x5D] << 8) : 0x0400;
    return out;
  }

  if (aram[kL2HeaderAddr] == 'S' && aram[kL2HeaderAddr + 1] == '2' &&
      aram[kL2HeaderAddr + 2] == 'C' && hasValidTrackPointers(aram, kL2HeaderAddr, true)) {
    out.isLufia = true;
    out.version = LufiaVersion::Lufia2;
    out.seqHeaderAram = kL2HeaderAddr;
    out.loadSongAram = 0x356E;
    out.instrTableAram = kL2InstrTable;
    out.percTableAram = kL2PercTable;
    out.dirPage = dsp.size() >= 0x5E ? static_cast<std::uint16_t>(dsp[0x5D] << 8) : 0x0500;
    return out;
  }

  out.reason = "No Neverland SFC ($2800) or S2C ($4400) header found";
  return out;
}

base::Result<LufiaSong> decodeLufiaSpc(std::span<const std::uint8_t> spcBytes) {
  base::Result<LufiaSong> result;
  const auto snap = SpcSnapshot::fromBytes(spcBytes);
  if (!snap.ok()) {
    result.error = snap.error;
    return result;
  }
  const std::span<const std::uint8_t> aram = snap.value.aram();
  const std::span<const std::uint8_t> dsp = snap.value.dsp();

  const LufiaProbe probe = probeLufiaSpc(aram, dsp);
  if (!probe.isLufia) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = probe.reason;
    return result;
  }

  const bool isL2 = (probe.version == LufiaVersion::Lufia2);
  const std::uint16_t hdr = probe.seqHeaderAram;

  LufiaSong& song = result.value;
  song.version = probe.version;
  song.probe = probe;
  song.songName = trimName(aram.subspan(hdr + 4, 12));
  song.initialTimer0 = aram[hdr + 3];
  for (int i = 0; i < 8; ++i) {
    song.trackEntryBytes[i] = aram[hdr + 0x10 + i];
  }

  song.instruments.resize(64);
  for (std::size_t i = 0; i < 64; ++i) {
    const std::size_t base = probe.instrTableAram + i * 4;
    if (base + 4 > aram.size()) break;
    auto& ins = song.instruments[i];
    ins.srcn = static_cast<std::uint8_t>(i);
    ins.adsr1 = aram[base + 0];
    ins.adsr2 = aram[base + 1];
    ins.tuneInt = aram[base + 2];
    ins.tuneFrac = aram[base + 3];
    ins.valid = (ins.adsr1 != 0 || ins.adsr2 != 0 || ins.tuneInt != 0 || ins.tuneFrac != 0);
  }

  // Percussion table: 5 parallel arrays (L1 $1F62: 11 entries spaced by 11; L2 $3C10: 9 entries + $00 terminator).
  const std::size_t percCount = isL2 ? 9 : 11;
  const std::size_t percStride = isL2 ? 9 : 11;
  const std::size_t percDataBase = isL2 ? (probe.percTableAram + 1) : probe.percTableAram;
  song.percussion.resize(percCount);
  for (std::size_t i = 0; i < percCount; ++i) {
    if (percDataBase + percStride * 4 + i >= aram.size()) break;
    auto& p = song.percussion[i];
    p.note = aram[probe.percTableAram + i];
    const std::uint8_t pLo = aram[percDataBase + percStride * 1 + i];
    const std::uint8_t pHi = aram[percDataBase + percStride * 2 + i];
    p.pitch = static_cast<std::uint16_t>(pLo | (static_cast<std::uint16_t>(pHi) << 8));
    p.pan = aram[percDataBase + percStride * 3 + i];
    p.prog = aram[percDataBase + percStride * 4 + i];
    p.valid = (p.note != 0 && p.prog < 64);
  }

  akao::Sequence& seq = song.sequence;
  seq.driver = akao::SourceDriver::LufiaSnes;
  seq.ppqn = 48;
  seq.offset = hdr;
  seq.tracks.resize(8);

  if (dsp.size() >= 0x80) {
    seq.snesEcho.present = true;
    seq.snesEcho.delay = static_cast<std::uint8_t>(dsp[0x7D] & 0x0F);
    seq.snesEcho.feedback = dsp[0x0D];
    seq.snesEcho.volume = static_cast<std::uint8_t>(std::min<int>(dsp[0x2C] & 0x7F, 127));
    for (int i = 0; i < 8; ++i) seq.snesEcho.fir[i] = dsp[0x0F + i * 0x10];
    seq.snesEcho.routingMask = dsp[0x4D];
    seq.snesEcho.enabled = (dsp[0x6C] & 0x20) == 0;
    seq.snesEcho.mainVolume = static_cast<std::uint8_t>(dsp[0x0C] & 0x7F);
    seq.snesEcho.source = isL2 ? "Lufia2 S-DSP echo" : "Lufia1 S-DSP echo";
  }
  if (isL2 && aram[hdr + 0x19] > 0) {
    seq.snesEcho.present = true;
    seq.snesEcho.delay = static_cast<std::uint8_t>(aram[hdr + 0x19] & 0x0F);
  }

  for (int tr = 0; tr < 8; ++tr) {
    if (song.trackEntryBytes[tr] == 0xFF) continue;
    seq.trackBits |= (1ull << tr);
    auto& track = seq.tracks[tr];
    track.offset = readLe16(aram, hdr + 0x20 + tr * 2);
    if ((song.trackEntryBytes[tr] & 0x80) != 0) {
      track.voiceKind = akao::VoiceKind::Percussion;
    }

    const std::uint16_t rawPl = readLe16(aram, hdr + 0x20 + tr * 2);
    std::uint32_t pl = isL2 ? (hdr + rawPl) : rawPl;

    struct SectionRef {
      std::uint16_t addr = 0;
      std::uint8_t transpose = 0;
    };
    std::vector<SectionRef> sections;
    std::set<std::uint32_t> visitedPl;
    std::uint8_t plTranspose = 0;
    while (pl < 0x10000 && !visitedPl.contains(pl)) {
      visitedPl.insert(pl);
      const std::uint8_t b0 = aram[pl];
      if (b0 == 0xFF) break;
      if (b0 >= 0x80) {
        plTranspose = static_cast<std::uint8_t>(b0 & 0x7F);
        ++pl;
        continue;
      }
      if (pl + 1 >= 0x10000) break;
      const std::uint16_t rawSec = static_cast<std::uint16_t>((b0 << 8) | aram[pl + 1]);
      const std::uint16_t sec = isL2 ? static_cast<std::uint16_t>((hdr + rawSec) & 0xFFFF) : rawSec;
      sections.push_back(SectionRef{sec, plTranspose});
      // THE PLAYLIST TRANSPOSE IS ONE-SHOT (measured statically in both drivers: L1 $1B54 and L2 $386F
      // run `MOV A,#0 / MOV transpose[X],A` before reading each playlist entry, so a $80+ byte applies to
      // the NEXT section only and the track returns to 0 afterwards).
      plTranspose = 0;
      pl += 2;
    }

    std::int32_t tick = 0;
    std::uint8_t prevDur = 24;
    std::uint8_t prevGate = 24;
    std::uint8_t prevVel = 0x7F;
    bool trackHalted = false;

    struct LoopFrame {
      std::size_t secIdx = 0;
      std::uint32_t addr = 0;
      std::int32_t tick = 0;
      std::uint8_t transpose = 0;
      std::uint8_t remaining = 0;
      bool active = false;
    };
    std::array<LoopFrame, 2> loopStack{};
    int loopSp = 0;
    std::size_t steps = 0;

    for (std::size_t secIdx = 0;
         secIdx < sections.size() && !trackHalted && steps < akao::kMaxEventsPerTrack; ++secIdx) {
      std::uint32_t pc = sections[secIdx].addr;
      std::uint8_t curTranspose = sections[secIdx].transpose;

      while (pc < 0x10000 && steps < akao::kMaxEventsPerTrack) {
        ++steps;
        const std::uint8_t op = aram[pc];
        akao::Event ev;
        ev.offset = static_cast<std::uint32_t>(pc);
        ev.tick = tick;
        ev.opcode = op;

        if (op < 0x80) {
          if (pc + 3 >= 0x10000) break;
          const std::uint8_t note = static_cast<std::uint8_t>((op + curTranspose) & 0x7F);
          const std::uint8_t dur = aram[pc + 1];
          const std::uint8_t gate = aram[pc + 2];
          const std::uint8_t vel = aram[pc + 3];
          prevDur = dur;
          prevGate = gate;
          prevVel = vel;
          ev.opcode = note;
          ev.operandBytes = 3;
          ev.raw = {dur, gate, vel};
          ev.key = note;
          ev.duration = dur;
          if (gate == 0) {
            ev.category = akao::Category::Rest;
            ev.mnemonic = "rest";
          } else {
            ev.category = akao::Category::Note;
            ev.mnemonic = "note";
          }
          track.events.push_back(std::move(ev));
          tick += dur;
          pc += 4;
        } else if (op < 0xF0) {
          const std::uint8_t note = static_cast<std::uint8_t>(((op & 0x7F) + curTranspose) & 0x7F);
          ev.opcode = static_cast<std::uint8_t>(0x80 | note);
          ev.key = note;
          ev.duration = prevDur;
          if (prevGate == 0) {
            ev.category = akao::Category::Rest;
            ev.mnemonic = "short_rest";
          } else {
            ev.category = akao::Category::Note;
            ev.mnemonic = "short_note";
          }
          track.events.push_back(std::move(ev));
          tick += prevDur;
          pc += 1;
        } else {
          switch (op) {
            case 0xF0: {
              if (pc + 2 >= 0x10000) { pc = 0x10000; break; }
              const std::uint8_t dur = aram[pc + 1];
              const std::uint8_t arg = aram[pc + 2];
              ev.operandBytes = 2;
              ev.raw = {dur, arg, 0};
              ev.duration = dur;
              ev.operand = arg;
              if (isL2) {
                ev.category = akao::Category::Control;
                ev.mnemonic = "lfo_depth";
              } else {
                ev.category = akao::Category::Rest;
                ev.mnemonic = "delay";
              }
              track.events.push_back(std::move(ev));
              tick += dur;
              pc += 3;
              break;
            }
            case 0xF1: {
              if (pc + 2 >= 0x10000) { pc = 0x10000; break; }
              const std::uint8_t dur = aram[pc + 1];
              const std::uint8_t vol = aram[pc + 2];
              ev.operandBytes = 2;
              ev.raw = {dur, vol, 0};
              ev.duration = dur;
              ev.operand = vol;
              ev.category = akao::Category::Control;
              ev.mnemonic = "vol";
              track.events.push_back(std::move(ev));
              tick += dur;
              pc += 3;
              break;
            }
            case 0xF2: {
              if (pc + 2 >= 0x10000) { pc = 0x10000; break; }
              const std::uint8_t dur = aram[pc + 1];
              const std::uint8_t pan = aram[pc + 2];
              ev.operandBytes = 2;
              ev.raw = {dur, pan, 0};
              ev.duration = dur;
              ev.operand = pan;
              ev.category = akao::Category::Control;
              ev.mnemonic = "pan";
              track.events.push_back(std::move(ev));
              tick += dur;
              pc += 3;
              break;
            }
            case 0xF3: {
              if (isL2) {
                if (pc + 1 >= 0x10000) { pc = 0x10000; break; }
                const std::uint8_t dur = aram[pc + 1];
                ev.operandBytes = 1;
                ev.raw = {dur, 0, 0};
                ev.duration = dur;
                ev.category = akao::Category::Rest;
                ev.mnemonic = "rest";
                track.events.push_back(std::move(ev));
                tick += dur;
                pc += 2;
              } else {
                ev.category = akao::Category::Control;
                ev.mnemonic = "nop";
                track.events.push_back(std::move(ev));
                pc += 1;
              }
              break;
            }
            case 0xF4: {
              if (isL2) {
                if (pc + 2 >= 0x10000) { pc = 0x10000; break; }
                const std::uint8_t dur = aram[pc + 1];
                const std::uint8_t t0 = aram[pc + 2];
                ev.operandBytes = 2;
                ev.raw = {dur, t0, 0};
                ev.duration = dur;
                ev.operand = t0;
                ev.category = akao::Category::Tempo;
                ev.mnemonic = "tempo";
                track.events.push_back(std::move(ev));
                tick += dur;
                pc += 3;
              } else {
                ev.category = akao::Category::Control;
                ev.mnemonic = "nop";
                track.events.push_back(std::move(ev));
                pc += 1;
              }
              break;
            }
            case 0xF5:
            case 0xF8:
            case 0xF9:
            case 0xFA: {
              ev.category = akao::Category::Control;
              ev.mnemonic = "nop";
              track.events.push_back(std::move(ev));
              pc += 1;
              break;
            }
            case 0xF6: {
              const std::uint32_t len = isL2 ? 3u : 4u;
              if (pc + len > 0x10000) { pc = 0x10000; break; }
              const std::uint8_t dur = aram[pc + 1];
              const std::uint8_t detune = aram[pc + 2];
              ev.operandBytes = static_cast<std::uint8_t>(len - 1);
              ev.raw = {dur, detune, isL2 ? std::uint8_t{0} : aram[pc + 3]};
              ev.duration = dur;
              ev.operand = detune;
              ev.category = akao::Category::Control;
              ev.mnemonic = "detune";
              track.events.push_back(std::move(ev));
              tick += dur;
              pc += len;
              break;
            }
            case 0xF7: {
              if (pc + 2 >= 0x10000) { pc = 0x10000; break; }
              const std::uint8_t dur = aram[pc + 1];
              const std::uint8_t prog = aram[pc + 2];
              ev.operandBytes = 2;
              ev.raw = {dur, prog, 0};
              ev.duration = dur;
              ev.operand = prog;
              ev.category = akao::Category::Control;
              ev.mnemonic = "prog";
              track.events.push_back(std::move(ev));
              tick += dur;
              pc += 3;
              break;
            }
            case 0xFB: {
              ev.category = akao::Category::Loop;
              ev.mnemonic = "loop_start";
              track.events.push_back(std::move(ev));
              if (loopSp < 2) {
                loopStack[loopSp] = LoopFrame{secIdx, pc + 1, tick, curTranspose, 0, false};
                ++loopSp;
              }
              pc += 1;
              break;
            }
            case 0xFC: {
              if (pc + 1 >= 0x10000) { pc = 0x10000; break; }
              const std::uint8_t cnt = aram[pc + 1];
              ev.operandBytes = 1;
              ev.raw = {cnt, 0, 0};
              ev.operand = cnt;
              ev.category = akao::Category::Loop;
              ev.mnemonic = (cnt == 0) ? "loop_inf" : "loop_end";
              track.events.push_back(std::move(ev));
              if (cnt == 0) {
                if (loopSp > 0) {
                  if (song.loopStartTick < 0) {
                    song.loopStartTick = loopStack[loopSp - 1].tick;
                  }
                  song.loopEndTick = std::max(song.loopEndTick, tick);
                }
                trackHalted = true;
                track.reachedEnd = true;
                pc = 0x10000;
                break;
              }
              if (loopSp > 0) {
                auto& frame = loopStack[loopSp - 1];
                if (!frame.active) {
                  frame.active = true;
                  frame.remaining = cnt;
                }
                if (frame.remaining > 1) {
                  --frame.remaining;
                  secIdx = frame.secIdx;
                  pc = frame.addr;
                  curTranspose = frame.transpose;
                  continue;
                }
                --loopSp;
              }
              pc += 2;
              break;
            }
            case 0xFD: {
              ev.category = akao::Category::End;
              ev.mnemonic = "end_section";
              track.events.push_back(std::move(ev));
              pc = 0x10000;
              break;
            }
            case 0xFE: {
              ev.category = akao::Category::End;
              ev.mnemonic = "end_track";
              track.events.push_back(std::move(ev));
              trackHalted = true;
              track.reachedEnd = true;
              pc = 0x10000;
              break;
            }
            case 0xFF: {
              if (pc + 2 >= 0x10000) { pc = 0x10000; break; }
              const std::uint8_t sub = aram[pc + 1];
              const std::uint8_t arg = aram[pc + 2];
              ev.operandBytes = 2;
              ev.raw = {sub, arg, 0};
              ev.operand = arg;
              ev.category = akao::Category::Control;
              ev.mnemonic = isL2 ? l2SubopName(sub) : l1SubopName(sub);
              track.events.push_back(std::move(ev));
              pc += 3;
              break;
            }
          }
        }
      }
    }
    track.endTick = tick;
  }

  return result;
}

}  // namespace akseq::codec::snes
