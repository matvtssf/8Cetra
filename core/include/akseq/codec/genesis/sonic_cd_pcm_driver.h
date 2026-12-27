#pragma once

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/sonic1_driver.h"

namespace akseq::codec::genesis {

struct SonicCdPcmRunReport {
  int updates = 0;
  int driverCalls = 0;
  int pcmRegisterWrites = 0;
  int notes = 0;
  int samples = 0;
  int capturedSamples = 0;
  bool looped = false;
  bool ended = false;
  int loopStartSample = 0;
  int loopEndSample = 0;
  bool completed = false;
};

struct SonicCdPcmBankInfo {
  const char* fileName;
  const char* title;
};

// The nine SNCBNK files on the supplied Sonic CD disc, in disc order.  The
// titles are the stage/boss names from the game/disassembly (the banks
// themselves store only "SNCBNKnn.S28" tags and numeric ids).
[[nodiscard]] std::vector<SonicCdPcmBankInfo> sonicCdPcmBanks();

// A SNCBNK*.BIN file from the Sonic CD data disc (also the bank format used
// by the Sega CD SMPS-PCM driver): 16-byte bank tag at 0x40000, the original
// 68k driver origin at 0x40010, variables at 0x40018, then the song/sample
// tables and sample bytes.
[[nodiscard]] bool isSonicCdPcmBank(std::span<const std::uint8_t> bank) noexcept;

// Executes the bank's original SMPS-PCM 68k driver on its own track variables
// and converts the notes it schedules into reusable RF5C164 sample rows.  The
// driver's own sample pointer/size/loop are read at each note-on, so streamed
// samples retain their full waveform instead of a transient 8 KiB window.
[[nodiscard]] base::Result<driver::ImportedSong> importSonicCdPcmSound(
    std::span<const std::uint8_t> bank, int soundId, double maxSeconds = 8.0,
    SonicCdPcmRunReport* report = nullptr);

[[nodiscard]] std::vector<int> sonicCdPcmMusicIds();
[[nodiscard]] std::vector<int> sonicCdPcmSfxIds();
// The SFX ids whose SFXIndex row in THIS bank has real track data (the
// placeholder "Unknown" FE record and blank F2 Bumper rows are omitted).
[[nodiscard]] std::vector<int> sonicCdPcmBankSfxIds(std::span<const std::uint8_t> bank);

}  // namespace akseq::codec::genesis
