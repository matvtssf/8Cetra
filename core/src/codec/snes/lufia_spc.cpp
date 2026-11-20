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
constexpr std::uint16_t kL1FirPresetTable = 0x1F25;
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
    out.firPresetTableAram = kL1FirPresetTable;
    if (aram[0x16C3] == 0x8F || aram[0x16C3] == 0xE5 || aram[0x16C3] == 0xCD) {
      out.loadSongAram = 0x16C3;
    } else {
      // THE RELOCATED DRIVER IMAGE (docs/183 section 7 item 7): "27 Underground Market.spc" runs the same
      // code and tables 0x12 bytes lower in ARAM. Every $1Fxx driver table base moves; the SFC header, the
      // playlists, the instrument table at $6100 and the driver's RAM variables do not. The relocated
      // loader's first byte ($16B1 = $8F, `MOV $08,#$10`) is the signature; a snapshot with neither marker
      // keeps the standard bases (a synthetic image has no driver bytes at all).
      out.loadSongAram = 0x16B1;
      if (aram[0x16B1] == 0x8F) out.driverShift = -0x12;
    }
    // THE RELOCATED TABLES, MEASURED IN "27 Underground Market.spc": the percussion/pitch/KON/FIR tables in
    // the driver's $1Fxx data region move -0x12, but the instrument table at $6100 and the driver's absolute
    // RAM variables ($02xx/$03xx) do NOT - the relocated code still loads `ADC #$61` (address $1ED4 in that
    // snapshot), and its echo-init block writes the same $039x addresses (docs/183 section 7 item 7).
    out.instrTableAram = kL1InstrTable;
    out.percTableAram = static_cast<std::uint16_t>(kL1PercTable + out.driverShift);
    out.firPresetTableAram = static_cast<std::uint16_t>(kL1FirPresetTable + out.driverShift);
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
    out.firPresetTableAram = 0x3FDD;  // $356E's load routine installs preset 0 from here ($3FC2)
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

  // ---- THE SONG'S ECHO STATE COMES FROM THE DRIVER'S OWN SHADOWS, NOT FROM THE CAPTURED DSP REGISTERS --------
  //
  // A Lufia `.spc` snapshot is taken as the song starts: the captured 128-byte S-DSP block is what the DRIVER'S
  // LOAD ROUTINE left behind, and the echo service has not run yet. Measured across the whole corpus, the
  // captured EON/EVOL registers are 0 in 30+ of the 35 Lufia 1 snapshots and EVOL is 0 in 60+ of the 63 Lufia 2
  // ones, while the ARAM shadows below hold the state the driver installs within a few ticks. Decoding the DSP
  // registers therefore dropped the echo entirely (the user's "echo is missing on Lufia 1" / Lufia 2's driver
  // settings never reaching playback).
  //
  // Lufia 1 (init $16A5-$16C2, echo service $1FAD): $0390 MVOL, $0392/$0393 EVOL L/R, $039A EON (init 0xFF with
  // every header entry whose bit 7 is set - the percussion tracks AND the disabled 0xFF slots - cleared via the
  // $1F99 bit table), $039B EFB, $039D EDL, $039E FLG, $03A3 FIR preset; the four 8-tap presets are at $1F25.
  // Lufia 2 (load song $356E, per-track init $3F30, echo reset $42C4, service $40C2): $08C3 MVOL, $08C5/$08C6
  // EVOL L/R (already `arg * MVOL / 128`), $08C8 EFB, $08C9 EDL (header +$19 at load), $08C7 FIR preset (table
  // $3FDD, same bytes as Lufia 1's), $08CE FLG, EON = `$A3 & $A7` for the eight music tracks ($A4 is the SFX
  // half), and the service scales EVOL by `$08CA/256`.
  //
  // A SYNTHESIZED IMAGE HAS NO DRIVER STATE. The ROM route (`buildLufiaSpcFromRom` / `buildLufiaSfxSpcFromRom`)
  // assembles ARAM from the cartridge but NEVER RUNS the driver's init, so this shadow block is all zero there.
  // Reading that as "MVOL 0, EVOL 0" made the ROM route render SILENT - the user's 2026-11-12 "Lufia 1 is now
  // silent" - because the Player's dry gain is MVOL/127. A real snapshot always has the block populated (the
  // load routine writes MVOL $48/$70 and EVOL $40/$49 before the game can run), so an all-zero block is the
  // synthesized-image case and takes the drivers' own song-start constants instead:
  //   L1 ($1664-$16C2): MVOL $48, EVOL $40/$40, EFB $30, EDL 4, FIR preset 3, FLG enabled, EON = $FF minus every
  //                     bit-7 header entry;
  //   L2 ($42C4 + $35E2): MVOL $70, EVOL base $49, EFB $50, EDL header+$19, FIR preset 0, FLG enabled, EON 0.
  static constexpr std::uint16_t kL2FirPresetTable = 0x3FDD;
  const std::uint16_t firTableAram = probe.firPresetTableAram != 0
                                         ? probe.firPresetTableAram
                                         : (isL2 ? kL2FirPresetTable : kL1FirPresetTable);
  const auto firPreset = [&](std::uint16_t table, std::uint8_t preset) {
    std::array<std::uint8_t, 8> taps{};
    const std::size_t base = static_cast<std::size_t>(table) + (preset & 0x03u) * 8u;
    for (std::size_t i = 0; i < 8 && base + i < aram.size(); ++i) taps[i] = aram[base + i];
    return taps;
  };
  bool shadowsInitialized = false;
  if (isL2) {
    for (std::uint16_t a = 0x08C3; a <= 0x08CE && !shadowsInitialized; ++a) {
      shadowsInitialized = aram[a] != 0;
    }
  } else {
    for (std::uint16_t a = 0x0390; a <= 0x03A3 && !shadowsInitialized; ++a) {
      shadowsInitialized = aram[a] != 0;
    }
  }
  {
    seq.snesEcho.present = true;
    if (isL2) {
      const std::uint8_t mvol =
          shadowsInitialized ? static_cast<std::uint8_t>(aram[0x08C3] & 0x7F) : std::uint8_t{0x70};
      const std::uint8_t eon =
          shadowsInitialized ? static_cast<std::uint8_t>(aram[0x00A3] & aram[0x00A7]) : std::uint8_t{0};
      const std::uint8_t scale = aram[0x08CA];
      const std::uint8_t evolL =
          shadowsInitialized
              ? static_cast<std::uint8_t>((static_cast<std::uint16_t>(aram[0x08C5]) * scale) >> 8)
              : std::uint8_t{0x49};
      const std::uint8_t evolR =
          shadowsInitialized
              ? static_cast<std::uint8_t>((static_cast<std::uint16_t>(aram[0x08C6]) * scale) >> 8)
              : std::uint8_t{0x49};
      seq.snesEcho.delay = shadowsInitialized
                               ? static_cast<std::uint8_t>(aram[0x08C9] & 0x0F)
                               : static_cast<std::uint8_t>(aram[hdr + 0x19] & 0x0F);
      seq.snesEcho.feedback = shadowsInitialized ? aram[0x08C8] : std::uint8_t{0x50};
      seq.snesEcho.fir = firPreset(firTableAram, shadowsInitialized ? aram[0x08C7] : std::uint8_t{0});
      seq.snesEcho.routingMask = eon;
      seq.snesEcho.volume = static_cast<std::uint8_t>(std::min<int>(std::max(evolL, evolR), 127));
      seq.snesEcho.mainVolume = mvol;
      seq.snesEcho.enabled = shadowsInitialized ? (aram[0x08CE] & 0x20) == 0 : true;
      seq.snesEcho.source = shadowsInitialized ? "Lufia2 driver echo shadows"
                                               : "Lufia2 song-start constants (synthesized image)";
    } else {
      // EON's init value is the driver's own loop over the header entry bytes: every entry with bit 7 set
      // (percussion tracks AND the disabled 0xFF slots) has its voice cleared from 0xFF via the $1F99 table.
      std::uint8_t eon = 0xFF;
      for (int i = 0; i < 8; ++i) {
        if ((song.trackEntryBytes[i] & 0x80) != 0) {
          eon = static_cast<std::uint8_t>(eon & ~(1u << i));
        }
      }
      if (shadowsInitialized) eon = aram[0x039A];
      seq.snesEcho.delay =
          shadowsInitialized ? static_cast<std::uint8_t>(aram[0x039D] & 0x0F) : std::uint8_t{4};
      seq.snesEcho.feedback = shadowsInitialized ? aram[0x039B] : std::uint8_t{0x30};
      seq.snesEcho.fir = firPreset(firTableAram, shadowsInitialized ? aram[0x03A3] : std::uint8_t{3});
      seq.snesEcho.routingMask = eon;
      // THE EVOL SHADOW TRAVELS EVEN WHEN NO TRACK ROUTES TO THE ECHO YET: the driver's service keeps
      // $0392/$0393 at 0x40 and writes it the first tick an EON bit appears, so an eon_on later in the
      // stream must find the level already in place.
      seq.snesEcho.volume =
          shadowsInitialized ? static_cast<std::uint8_t>(aram[0x0392] & 0x7F) : std::uint8_t{0x40};
      seq.snesEcho.mainVolume =
          shadowsInitialized ? static_cast<std::uint8_t>(aram[0x0390] & 0x7F) : std::uint8_t{0x48};
      seq.snesEcho.enabled = shadowsInitialized ? (aram[0x039E] & 0x20) == 0 : true;
      seq.snesEcho.source = shadowsInitialized ? "Lufia1 driver echo shadows"
                                               : "Lufia1 song-start constants (synthesized image)";
    }
  }

  // Per-track $FB..$FC 00 regions, indexed by track id, recorded by the walk below (-1 = never loops).
  std::array<std::pair<std::int32_t, std::int32_t>, 8> trackLoops{};
  trackLoops.fill({-1, -1});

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
    // THE TRACK'S OWN $FB..$FC 00 REGION, recorded when the infinite loop halts the walk (below). The driver
    // repeats this section forever; the decode expands it to the song's length after all tracks have walked.
    std::int32_t trackLoopStart = -1;
    std::int32_t trackLoopEnd = -1;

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
          // THE SHORT NOTE REUSES `prevDur, prevGate, prevVel` ($1A32: the handler reads $0268/$0270 and leaves
          // $0248 = the velocity cell untouched). The projection needs all three on the event (the gate is the
          // KOFF length and the velocity is the per-note level), so the reused state is materialised in `raw`
          // exactly as a long note stores it.
          ev.operandBytes = 3;
          ev.raw = {prevDur, prevGate, prevVel};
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
              // $F7 operand order on BOTH Lufia 1 ($1A3E -> CALL $1D65 -> [$08]+Y into $30+X, then [$08]+Y+1 into
              // $0238+X / CALL $1EC9) and Lufia 2 ($37BA -> CALL $3B12 -> [$18]+Y into $1D+X, then [$18]+Y+1 into
              // $0713+X / CALL $420F): byte 1 (`raw[0]`) is the tick wait counter (`dur`), byte 2 (`raw[1]`) is the
              // instrument/SRCN index (`prog`). Verified against live Mesen S-DSP registers on L2 103 (`F7 C0 20` ->
              // SRCN $20, `F7 00 12` -> SRCN $12) and L1 01 (`F7 0C 14` -> SRCN $14, `F7 0C 11` -> SRCN $11).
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
                  if (trackLoopStart < 0) {
                    trackLoopStart = loopStack[loopSp - 1].tick;
                    trackLoopEnd = tick;
                  }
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
    // THE MODEL'S OWN DELTA FIELD (2026-11-20, the input-driver edit audit). `edit/source_notes.cpp` reads
    // `Event::deltaTime` as a timed event's WRITTEN SPAN (`spanOf`), and this decoder filled `duration` alone.
    // Every Lufia note therefore looked ONE TICK long to `moveSourceNote`/`setSourceNoteDuration` — a drag moved
    // a note's start and then resized it to a single tick, and a group drag's "end held" rule compared spans of
    // 1. The Neverland stream's wait IS the command's own length byte, which is what `duration` already carries
    // for notes, rests and the timed control commands, so the delta is filled from it. The loop copies appended
    // below inherit the field.
    for (akao::Event& timedEvent : track.events) {
      if (timedEvent.duration > 0) timedEvent.deltaTime = timedEvent.duration;
    }
    track.endTick = tick;
    if (trackLoopStart >= 0 && trackLoopEnd > trackLoopStart) {
      trackLoops[static_cast<std::size_t>(tr)] = {trackLoopStart, trackLoopEnd};
    }
  }

  // THE INFINITE LOOP EXPANDS TO THE SONG'S LENGTH (measured 2026-11-15, the 101 Time of Judgement solo A/B):
  // the driver repeats a track's $FB..$FC 00 section forever, but the walk halted at the FC, so every track
  // whose sections ended early went SILENT for the rest of the pass — in the mix the missing tracks read as
  // level defects, and soloed they cut off mid-song (track 3 died at 8 s of a 54 s plan). The song's length is
  // the longest track's halt tick; each looping track repeats its region until it reaches that length, capped
  // by the pass guard and the per-track event limit the same way the N-SPC unroll is (loop markers excluded:
  // the copies carry the region's controls, so the state the section sets re-applies every pass).
  std::int32_t songLength = 0;
  for (const auto& t : seq.tracks) songLength = std::max(songLength, t.endTick);
  for (std::size_t trackIndex = 0; trackIndex < seq.tracks.size(); ++trackIndex) {
    const auto [loopStart, loopEnd] = trackLoops[trackIndex];
    if (loopStart < 0 || loopEnd <= loopStart) continue;
    auto& track = seq.tracks[trackIndex];
    const std::int32_t loopLen = loopEnd - loopStart;
    // The region is a contiguous span (the walk emits events in tick order); snapshot its index range so the
    // copies can append without invalidating the source iteration.
    std::size_t regionFirst = track.events.size();
    std::size_t regionLast = track.events.size();
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (track.events[i].tick < loopStart) continue;
      if (track.events[i].tick >= loopEnd) break;
      if (regionFirst == track.events.size()) regionFirst = i;
      regionLast = i + 1;
    }
    int passes = 0;
    while (track.endTick < songLength && passes < 256 &&
           track.events.size() < static_cast<std::size_t>(akao::kMaxEventsPerTrack)) {
      const std::int32_t shift = loopLen * (passes + 1);
      const std::size_t before = track.events.size();
      for (std::size_t i = regionFirst; i < regionLast; ++i) {
        if (track.events.size() >= static_cast<std::size_t>(akao::kMaxEventsPerTrack)) break;
        const akao::Event& ev = track.events[i];
        if (ev.category == akao::Category::Loop) continue;  // the $FB/$FC markers do not repeat
        akao::Event copy = ev;
        copy.tick = ev.tick + shift;
        track.events.push_back(std::move(copy));
      }
      if (track.events.size() == before) break;  // an empty region cannot advance
      track.endTick += loopLen;
      ++passes;
    }
  }

  // THE DOCUMENT'S NOTE TALLY (2026-11-15). Every other SNES decoder fills `Sequence::noteCount` (`decodeNinSpcSpc`,
  // `decodeSuzukiSpc`, the V3/V4 converters) and this one never did, so a Lufia session's Song Info card and status
  // bar read "0 notes" over a song whose piano roll was full — the user's "Lufia 2's instruments don't load
  // correctly in the sequencer view" round found it beside the instrument-list defect. Counted the same way (every
  // Note event of the final, loop-expanded document), so the number is the events the views draw.
  seq.noteCount = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akao::Category::Note) ++seq.noteCount;
    }
  }
  return result;
}

}  // namespace akseq::codec::snes
