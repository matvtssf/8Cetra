// Akao Sequencer -- Konami proprietary SNES SPC700 driver (V1-V6) reader & ROM route.
//
// Supports VGMTrans `KonamiSnes` generations V1-V6 (docs/252-konami-snes-driver.md §252.4):
//   * V1: Contra III: The Alien Wars (15/15 SPCs + USA LoROM cartridge + 93 resident SFX)
//   * V2: Madara 2, etc.
//   * V3: Pop'n Twinbee
//   * V4: Ganbare Goemon 2, etc.
//   * V5: Ganbare Goemon 3, etc.
//   * V6: Castlevania: Dracula X (20/20 SPCs + 77 resident SFX), Animaniacs, etc.
//
// Note `Event::raw` layout on Category::Note events:
//   raw[0] = durationRate (0..100 for V1, 0..127 for V2-V6)
//   raw[1] = slurred flag (1 if durationRate == max && !percussion)
//   raw[2] = isTieContinuation flag (1 if tied to previous note)
//   velocity = 7-bit velocity (1..127, with loopVolumeDelta already applied)
//   mnemonic = "Percussion" if percussion mode active, else "Note" / "Tie"

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

enum class KonamiSnesVersion : std::uint8_t {
  Unknown = 0,
  V1 = 1,  // Contra III, etc.
  V2 = 2,  // Madara 2, etc.
  V3 = 3,  // Pop'n Twinbee
  V4 = 4,  // Ganbare Goemon 2, etc.
  V5 = 5,  // Ganbare Goemon 3, etc.
  V6 = 6,  // Dracula X, Animaniacs
};

[[nodiscard]] constexpr bool konamiUsesLegacyInstrumentLayout(KonamiSnesVersion v) noexcept {
  return v >= KonamiSnesVersion::V1 && v <= KonamiSnesVersion::V3;
}

[[nodiscard]] constexpr bool konamiUsesLegacyPanRange(KonamiSnesVersion v) noexcept {
  return v == KonamiSnesVersion::V1 || v == KonamiSnesVersion::V2;
}

[[nodiscard]] constexpr bool konamiUsesLegacyVibrato(KonamiSnesVersion v) noexcept {
  return v == KonamiSnesVersion::V1 || v == KonamiSnesVersion::V2;
}

[[nodiscard]] constexpr std::uint8_t konamiNoteDurRateMax(KonamiSnesVersion v) noexcept {
  return v == KonamiSnesVersion::V1 ? 101u : 127u;
}

[[nodiscard]] constexpr double konamiBpmFor(KonamiSnesVersion v, std::uint8_t tempo) noexcept {
  if (tempo == 0) return 1.0;
  const double timerFreq = v == KonamiSnesVersion::V1 ? 32.0 : 64.0;
  return 60000000.0 / (48.0 * 125.0 * timerFreq) * (static_cast<double>(tempo) / 256.0);
}

struct KonamiSnesProbe {
  bool isKonami = false;
  KonamiSnesVersion version = KonamiSnesVersion::Unknown;
  std::string reason;

  bool hasSongList = false;
  std::uint16_t songHeaderAram = 0;
  std::uint16_t songListAram = 0;
  std::uint8_t primarySongIndex = 0;
  std::uint16_t songHeaderCodeOffset = 0;  // GG4 `mov $0a,#lo; mov $0b,#hi` pattern offset

  std::uint16_t vcmdLengthTableAram = 0;
  std::uint8_t vcmdLenItemSize = 1;
  std::uint8_t vcmd6xCount = 0;

  std::uint16_t dirPage = 0;  // DSP $5D page (e.g. 0x50 or 0x04)

  std::uint16_t commonInstrTableAram = 0;
  std::uint16_t bankedInstrTableAram = 0;
  std::uint8_t firstBankedInstr = 0;
  std::uint16_t percInstrTableAram = 0;
  std::uint16_t currentBankAddr = 0;
  std::uint16_t instrBanksTableAram = 0;

  std::uint16_t sfxTableAram = 0;
  std::uint8_t sfxEntryBytes = 0;  // 5 for V1-V3 song-list SFX, 3 for V4-V6 $0CF2 SFX
  std::uint16_t sfxCount = 0;
};

[[nodiscard]] KonamiSnesProbe probeKonamiSnesSpc(std::span<const std::uint8_t> aram,
                                                  std::span<const std::uint8_t> dsp = {});

struct KonamiSnesSong {
  akao::Sequence sequence;  // driver = SourceDriver::KonamiSnes
  KonamiSnesProbe probe;
  std::string songName;

  struct Instrument {
    std::uint8_t srcn = 0;
    std::int8_t rawKey = 0;
    std::int8_t tuning = 0;
    std::uint8_t adsr1 = 0;
    std::uint8_t adsr2 = 0;
    std::uint8_t gain = 0;
    std::uint8_t pan = 0;
    std::uint8_t vol = 0;
    bool valid = false;
  };
  struct PercInstrument {
    std::uint8_t note = 0;  // 0..0x5F
    Instrument instr;
  };

  std::vector<Instrument> instruments;     // indexed by program number 0..N
  std::vector<PercInstrument> percussion;  // populated drumkit slots

  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  std::vector<std::int32_t> trackLoopStartTick;
  std::vector<std::int32_t> trackLoopEndTick;
  double headBpm = 120.0;
  std::uint8_t headTempo = 0xFF;

  std::vector<std::string> report;
};

[[nodiscard]] base::Result<KonamiSnesSong> decodeKonamiSnesSpc(
    std::span<const std::uint8_t> spcBytes);

[[nodiscard]] base::Result<KonamiSnesSong> decodeKonamiSnesAram(
    std::span<const std::uint8_t> aram, std::span<const std::uint8_t> dsp,
    const KonamiSnesProbe& probe, std::uint16_t overrideHeaderAram = 0);

// ---------------------------------------------------------------------------
// Resident SFX scanning & synthetic snapshot builder (Contra III + Dracula X)
// ---------------------------------------------------------------------------

struct KonamiSnesSfx {
  int index = 0;
  std::uint16_t headerAram = 0;
  std::uint8_t flags = 0;
  int trackCount = 0;
};

[[nodiscard]] std::vector<KonamiSnesSfx> scanKonamiSnesSfx(
    std::span<const std::uint8_t> aram, const KonamiSnesProbe& probe);

// Patch `baseSpc`'s active song header pointer so `decodeKonamiSnesSpc` opens the given SFX.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildKonamiSnesSfxSpc(
    std::span<const std::uint8_t> baseSpc, std::uint16_t sfxHeaderAram);

// ---------------------------------------------------------------------------
// Contra III: The Alien Wars (V1) LoROM cartridge route
// ---------------------------------------------------------------------------

struct KonamiRomSong {
  int index = 0;
  std::uint32_t scriptOffset = 0;
  std::uint8_t bankIndex = 0;
  std::string title;
  bool loops = false;
};

[[nodiscard]] bool isKonamiSnesRom(std::span<const std::uint8_t> romBytes);

[[nodiscard]] base::Result<std::vector<KonamiRomSong>> scanKonamiRomSongs(
    std::span<const std::uint8_t> romBytes);

[[nodiscard]] base::Result<std::vector<KonamiSnesSfx>> locateKonamiRomSfx(
    std::span<const std::uint8_t> romBytes);

[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildKonamiRomSongSpc(
    std::span<const std::uint8_t> romBytes, int songIndex);

[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildKonamiRomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint16_t sfxHeaderAram);

}  // namespace akseq::codec::snes
