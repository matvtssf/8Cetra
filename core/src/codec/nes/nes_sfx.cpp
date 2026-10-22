// The NES engines' sound effects — SEE nes_sfx.h FOR THE CONTRACT.
//
// WHAT THIS FILE IS, PER ENGINE (docs/126 carries the byte-level evidence for every claim here):
//
//   * FF1 (docs/36) has NO sound-effect format. Its effects are ad-hoc 6502 routines in the fixed bank
//     ($0F, CPU $C000-$FFFF) and in bank $0B — each one writes the APU registers directly, on its own
//     schedule, often from game state (frame counter, animation counters, a length counter). They are
//     DETECTED here (the game's own labelled routines, each matched by its exact byte signature at its
//     documented address) and LISTED with `verified = false` and `NesSfxKind::EngineCode`; DECODING them
//     is refused with a named reason, because there is no data stream to lift into notes. That is the
//     docs/124 §124.3 rule: "a code-only SFX cannot be claimed as detected".
//
//   * FF2 (docs/37) has TWO kinds. Five sound effects are ordinary entrles of the music track table
//     (track numbers 2, 8, 9, $14, $1E) and decode through the MUSIC decoder unchanged — that is what
//     makes the music list and the effects list agree about them. The other kind is the mini-driver in
//     bank $05: `$BA00-$BB5E` runs a raw-register script player (square 2 + noise), its 33-word pointer
//     table is at `$BB5F` (four ids are null: $12, $1A, $1B, $1E), and each script is a 4-byte header
//     (square-2 stream, noise stream) whose streams are `[duration][4 register bytes]` with `$FF` end,
//     `$FE lo hi` loop and `$00 n` loop-count commands (read out of the driver's own walker at $BA6F;
//     docs/126 §2 quotes the disassembly). The translation below is documented rather than assumed: a
//     duration becomes a note span at one frame per NES tick, `$4004`/`$400C` give voice and volume,
//     `$4006/$4007` and `$400E` give pitch and noise code, and `$4005`'s sweep is landed as the glide
//     the hardware plays (the APU sweep law, §2.5) because most of these effects are sweeps.
//
//   * FF3 (docs/38) has a real SFX format: 97 table entries at `36:92C5`, then 4-byte headers
//     (square-2 stream, noise stream), then streams in the SAME command language as the music. They are
//     decoded by the music decoder itself (`decodeFf3Song`) and landed by the music landing
//     (`ff3ToHub`), with the driver's own volume and pitch envelope tables supplied exactly as the music
//     path supplies them. The 97 rows keep the engine's own ids.
//
// EVERY ROW CARRIES ITS EVIDENCE: the cpu address and ROM file offset of the data (or of the routine,
// for FF1), so a test can pin the address and a reader can find the bytes. NOTHING IS FABRICATED: a ROM
// that does not match one of the signatures returns no rows for that engine (see `listNesSoundEffects`).

#include "akseq/codec/nes/nes_sfx.h"

#include "akseq/codec/nes/nes_bank.h"
#include "akseq/codec/nes/nes_drivers.h"
#include "akseq/codec/nes/nes_ff2.h"
#include "akseq/codec/nes/nes_ff3.h"
#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_song_names.h"
#include "akseq/codec/nes/nes_to_akao.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::nes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;

constexpr std::size_t kINesHeaderSize = 16;

// FF2's bank-$05 SFX script table (docs/126 §2; the driver reads it at `BA4B`/`BA50`:
// `LDA $BB5F,X` with X = 2 * (request & $3F)). 33 entries: docs/37 §1's "33 scripts" is right about the
// TABLE, but four of the 33 ids are null, so the image has 29 scripts.
constexpr std::uint32_t kFf2SfxScriptTableCpu = 0xBB5F;
constexpr int kFf2SfxScriptTableEntries = 33;

// FF3's SFX table (docs/126 §3; `ff3j.asm:31269` "pointers to sound effects", loader at 36/8BED):
// 97 words at 36:92C5, each pointing at a 4-byte header (square-2 stream, noise stream).
constexpr std::uint32_t kFf3SfxTableCpu = 0x92C5;
constexpr int kFf3SfxTableEntries = 97;

// The five FF2 sound effects that are ordinary music-table tracks (docs/37 §1.1's rows 2, 8, 9, $14, $1E).
constexpr int kFf2MusicSfxTrackNumbers[] = {2, 8, 9, 0x14, 0x1E};

// The 2A03's NTSC clock, for the period -> MIDI key law (docs/35 §1.1).
constexpr double kNesCpuClockHz = 1789773.0;

// --- ROM helpers ------------------------------------------------------------------------------
//
// The same bank-image convention `nes_rom.cpp` uses: index 0 is the bank window's first byte, and the
// window is $8000-based for all three games' code/data banks (FF1's fixed bank is $C000-based and is
// handled by `ff1FileOffset`).

[[nodiscard]] std::span<const std::uint8_t> bankImage(std::span<const std::uint8_t> rom,
                                                      std::uint32_t bankFileOffset) noexcept {
  if (bankFileOffset >= rom.size()) return {};
  const std::size_t available = rom.size() - bankFileOffset;
  return rom.subspan(bankFileOffset, std::min<std::size_t>(available, 0x4000));
}

[[nodiscard]] bool matches(std::span<const std::uint8_t> rom, std::size_t at,
                           const std::uint8_t* bytes, std::size_t length) noexcept {
  if (at + length > rom.size()) return false;
  for (std::size_t i = 0; i < length; ++i) {
    if (rom[at + i] != bytes[i]) return false;
  }
  return true;
}

[[nodiscard]] std::uint16_t readWord(std::span<const std::uint8_t> bank, std::size_t offset) noexcept {
  if (offset + 1 >= bank.size()) return 0xFFFF;
  return static_cast<std::uint16_t>(bank[offset] | (bank[offset + 1] << 8));
}

[[nodiscard]] bool bankHas(std::span<const std::uint8_t> bank, std::uint32_t offset,
                           std::size_t bytes) noexcept {
  return offset >= 0x8000 && offset - 0x8000 <= bank.size() &&
         bytes <= bank.size() - (offset - 0x8000);
}

// =============================================================================================
// FF1 — the game's ad-hoc SFX routines, detected by their own bytes (docs/126 §1)
// =============================================================================================
//
// FF1's engine bank is $0D, and its effects are NOT there: they are in the fixed bank $0F (MMC1's last
// 16 KB, CPU $C000-$FFFF, file `$3C010 + addr - $C000`) and in bank $0B (CPU $8000-$BFFF). Each row is a
// routine the disassembly (scratch/ff1dis) labels; the signature is the register-write instruction run
// this file requires to be present at a fixed address, so a modified or foreign image returns no rows.

struct Ff1SfxRoutine {
  const char* title;
  std::uint8_t bank;        // 0x0F (fixed at $C000) or 0x0B (switchable at $8000)
  std::uint16_t routineCpu; // the routine's documented start address, for the evidence line
  std::uint16_t signatureCpu;  // where the signature bytes must be
  const std::uint8_t* signature;
  std::size_t signatureLength;
  const char* writes;       // what the routine writes, for the evidence line
};

// The fixed bank's file base, derived from the registry rather than hard-coded: FF1's engine bank $0D
// sits at `engineBankRomOffset`, and the fixed bank $0F is two 16 KB banks further on.
[[nodiscard]] constexpr std::uint32_t ff1FixedBankFileOffset() noexcept {
  const NesDriverRom& ff1 = kNesDrivers[0];
  return ff1.engineBankRomOffset + (0x0F - ff1.engineBank) * 0x4000;
}

// Bank $0B's file base: two 16 KB banks BEFORE the engine bank.
[[nodiscard]] constexpr std::uint32_t ff1Bank0bFileOffset() noexcept {
  const NesDriverRom& ff1 = kNesDrivers[0];
  return ff1.engineBankRomOffset - (ff1.engineBank - 0x0B) * 0x4000;
}

[[nodiscard]] std::uint32_t ff1FileOffset(const Ff1SfxRoutine& routine) noexcept {
  if (routine.bank == 0x0F) {
    return ff1FixedBankFileOffset() + (routine.routineCpu - 0xC000);
  }
  return ff1Bank0bFileOffset() + (routine.routineCpu - 0x8000);
}

[[nodiscard]] std::size_t ff1SignatureFileOffset(const Ff1SfxRoutine& routine) noexcept {
  if (routine.bank == 0x0F) {
    return ff1FixedBankFileOffset() + (routine.signatureCpu - 0xC000);
  }
  return ff1Bank0bFileOffset() + (routine.signatureCpu - 0x8000);
}

// NOTE ON THE SIGNATURES: they are instruction runs quoted from the routine bodies at the CPU addresses
// named by scratch/ff1dis/bank_0F.asm and scratch/ff1dis/bank_0B.asm, verified byte for byte against
// FF123NES/Final Fantasy (USA).nes in the round's probe (docs/126 §1's table).
constexpr std::uint8_t kFf1DoorSignature[] = {
    0xA9, 0x0C, 0x8D, 0x0C, 0x40, 0xA9, 0x0E, 0x8D, 0x0E, 0x40,
    0xA9, 0x30, 0x8D, 0x0F, 0x40, 0x60};  // LDA #$0C / STA $400C ... RTS (PlayDoorSFX)
constexpr std::uint8_t kFf1TileDamageSignature[] = {
    0xA9, 0x0F, 0x8D, 0x0C, 0x40, 0xA9, 0x0D, 0x8D, 0x0E, 0x40,
    0xA9, 0x00, 0x8D, 0x0F, 0x40};  // the noise part of MapTileDamage
constexpr std::uint8_t kFf1PoisonedSignature[] = {
    0xA9, 0x3A, 0x8D, 0x04, 0x40, 0xA9, 0x81, 0x8D, 0x05, 0x40,
    0xA9, 0x60, 0x8D, 0x06, 0x40, 0x8D, 0x07, 0x40};  // MapPoisonDamage's square-2 writes
constexpr std::uint8_t kFf1ChaosDeathSignature[] = {
    0xC6, 0x9C, 0xA5, 0x9C, 0x8D, 0x0C, 0x40, 0xA9, 0xFF, 0x8D, 0x0D, 0x40,
    0x8D, 0x0F, 0x40, 0xA9, 0x0F, 0x8D, 0x0E, 0x40, 0x60};  // ChaosDeath_FadeNoise
constexpr std::uint8_t kFf1BattleTransitionSignature[] = {
    0xA9, 0x08, 0x8D, 0x15, 0x40, 0xA9, 0x00, 0x85, 0x1C, 0x20, 0x00, 0xFE};
constexpr std::uint8_t kFf1AirshipTransitionSignature[] = {
    0x20, 0x00, 0xFE, 0xA9, 0x02, 0x8D, 0x14, 0x40, 0xA5, 0xF0, 0x18, 0x69, 0x01, 0x85, 0xF0};
constexpr std::uint8_t kFf1OverworldNoiseSignature[] = {
    0xA9, 0x38, 0x8D, 0x0C, 0x40, 0xA5, 0xF0, 0x0A, 0x4C};  // @AirshipSFX in EnterOverworldLoop
constexpr std::uint8_t kFf1ScreenWipeSignature[] = {
    0xA9, 0x01, 0x8D, 0x15, 0x40, 0xA9, 0x38, 0x8D, 0x00, 0x40,
    0xA9, 0x8A, 0x8D, 0x01, 0x40, 0x60};  // StartScreenWipe's tail
constexpr std::uint8_t kFf1AltarSignature[] = {
    0xA5, 0x29, 0x0A, 0x0A, 0x0A, 0x0A, 0x85, 0x1F, 0xA5, 0xFD,
    0x85, 0xFF, 0xA9, 0x00, 0x85, 0x12, 0x85, 0x6C, 0xA9, 0x8A,
    0x85, 0x10, 0xA9, 0x02, 0x85, 0x11, 0xA9, 0x30, 0x8D, 0x0C, 0x40};  // DoAltarEffect

constexpr Ff1SfxRoutine kFf1SfxRoutines[] = {
    {"Door", 0x0F, 0xCF1E, 0xCF1E, kFf1DoorSignature, sizeof(kFf1DoorSignature),
     "noise one-shot: $400C=$0C (slow decay), $400E=$0E, $400F=$30 (length index 6, ~40 frames)"},
    {"Damage tile", 0x0F, 0xC7DE, 0xC7E7, kFf1TileDamageSignature, sizeof(kFf1TileDamageSignature),
     "noise one-shot per frame on a damage tile: $400C=$0F (slowest decay), $400E=$0D, $400F=$00 "
     "(length index 0, ~5 frames) plus a screen flash"},
    {"Poisoned", 0x0F, 0xC7FB, 0xC818, kFf1PoisonedSignature, sizeof(kFf1PoisonedSignature),
     "square 2: $4004=$3A (12.5% duty, volume 10), $4005=$81 (downward sweep), $4006/$4007=$60 "
     "(period $060); the music engine is told square 2 is busy for 6 frames"},
    {"Chaos death rumble", 0x0B, 0xA03D, 0xA03D, kFf1ChaosDeathSignature, sizeof(kFf1ChaosDeathSignature),
     "noise: $400C from a decrementing game variable (volume), $400D/$400F=$FF, $400E=$0F; called once "
     "per animation step, so its level is game state, not data"},
    {"Battle transition", 0x0F, 0xD8CD, 0xD8CD, kFf1BattleTransitionSignature,
     sizeof(kFf1BattleTransitionSignature),
     "the 65-frame \"shhhheeewww\": $400C=$0F every frame, $400E=(counter/2)|3, $400F=0 to re-arm the "
     "length counter; the pitch sequence comes from the game's frame counter"},
    {"Airship transition", 0x0F, 0xE1E1, 0xE1E1, kFf1AirshipTransitionSignature,
     sizeof(kFf1AirshipTransitionSignature),
     "noise propeller: $400C=$38 per frame, $400E=frame counter (pitch sweeps with game timing), $400F=0"},
    {"Overworld vehicle noise", 0x0F, 0xC119, 0xC119, kFf1OverworldNoiseSignature,
     sizeof(kFf1OverworldNoiseSignature),
     "the overworld loop's airship/ship noise: $400C=$38 / $400E=frame counter (airship at $C119), or a "
     "quadratic frame-counter volume with $400E=$0A at $C123 (ship waves); generative, not a stream"},
    {"Screen wipe", 0x0F, 0xD79D, 0xD7AF, kFf1ScreenWipeSignature, sizeof(kFf1ScreenWipeSignature),
     "map-transition wipe: $4015=$01, square 1 $4000=$38 and $4001=$8A; ScreenWipeFrame ($D742) writes "
     "the period from a scanline counter, so the pitch motion is code"},
    {"Altar beam", 0x0F, 0xDA4E, 0xDA4E, kFf1AltarSignature, sizeof(kFf1AltarSignature),
     "altar/orb raster effect: square 2 and noise are started silent ($400C/$4004=$30, $400E=$0E, "
     "$400F=0, square-2 period $500) and their volume is animated across the effect's own frames"},
};

[[nodiscard]] std::string hexAddress(std::uint32_t value, int digits) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%0*X", digits, value);
  return buffer;
}

// =============================================================================================
// FF2 — the five music-table tracks, and the bank-$05 raw-register scripts (docs/126 §2)
// =============================================================================================

struct Ff2SfxCandidate {
  enum class Family : std::uint8_t { MusicTrack = 0, RegisterScript = 1 };
  Family family = Family::MusicTrack;
  int trackNumber = 0;   // MusicTrack: the music track-table index
  int scriptId = 0;      // RegisterScript: the $BB5F table index
  std::uint16_t headerCpu = 0;
  std::uint16_t square2Cpu = 0xFFFF;
  std::uint16_t noiseCpu = 0xFFFF;
};

// One raw-register script event: how many frames the channel waits, then the four bytes the driver
// writes to that channel's registers (docs/126 §2).
struct Ff2RegisterEvent {
  int frames = 0;
  std::array<std::uint8_t, 4> registers{};
};

struct Ff2RegisterChannel {
  bool present = false;
  std::uint16_t cpuAddress = 0xFFFF;
  bool terminated = false;
  bool budgetExhausted = false;
  std::vector<Ff2RegisterEvent> events;
};

// THE DRIVER'S OWN WALK, at $BA6F (docs/126 §2):
//   $FF            end of this channel's script
//   $FE lo hi      decrement the loop counter ($6F67+X); jump to hi:lo while the result is non-zero
//   $00 n          arm the loop counter with n
//   anything else  a duration in frames, then FOUR bytes written to the channel's registers
//                  ($4004/$4005/$4006/$4007 for square 2, $400C/$400D/$400E/$400F for noise)
// A state the walk revisits with the same counter is a script that never ends; the walk refuses it
// rather than unrolling it for ever. The counter starts at 0 (the driver's init does not clear $6F67).
[[nodiscard]] Result<Ff2RegisterChannel> parseFf2RegisterChannel(
    std::span<const std::uint8_t> bank, std::uint16_t startCpu) {
  Ff2RegisterChannel channel;
  channel.present = true;
  channel.cpuAddress = startCpu;
  if (!bankHas(bank, startCpu, 1)) {
    return Result<Ff2RegisterChannel>{
        {}, base::Error{base::Code::TrackOutOfRange, "FF2 bank-$05 SFX script starts outside the bank",
                        startCpu}};
  }
  std::size_t pointer = startCpu - 0x8000;
  int count = 0;
  std::vector<std::pair<std::size_t, int>> visited;
  constexpr std::size_t kBudget = 6000;
  std::size_t steps = 0;
  while (steps++ < kBudget) {
    if (pointer >= bank.size()) {
      return Result<Ff2RegisterChannel>{
          {}, base::Error{base::Code::TrackOutOfRange,
                          "FF2 bank-$05 SFX script ran past the end of the bank", startCpu}};
    }
    // A revisit of (offset, counter) is a state the driver never leaves.
    const std::pair<std::size_t, int> state{pointer, count};
    if (std::find(visited.begin(), visited.end(), state) != visited.end()) {
      return Result<Ff2RegisterChannel>{
          {}, base::Error{base::Code::UnsupportedValue,
                          "FF2 bank-$05 SFX script loops for ever", startCpu}};
    }
    visited.push_back(state);
    const std::uint8_t command = bank[pointer];
    ++pointer;
    if (command == 0xFF) {
      channel.terminated = true;
      return Result<Ff2RegisterChannel>{std::move(channel), {}};
    }
    if (command == 0xFE) {
      if (pointer + 1 >= bank.size()) {
        return Result<Ff2RegisterChannel>{
            {}, base::Error{base::Code::TrackOutOfRange,
                            "FF2 bank-$05 SFX loop command at the end of the bank", startCpu}};
      }
      const std::uint16_t destination = readWord(bank, pointer);
      pointer += 2;
      count = (count - 1) & 0xFF;
      if (count != 0) {
        if (destination < 0x8000) {
          return Result<Ff2RegisterChannel>{
              {}, base::Error{base::Code::TrackOutOfRange,
                              "FF2 bank-$05 SFX loop destination outside the bank", startCpu}};
        }
        pointer = destination - 0x8000;
      }
      continue;
    }
    if (command == 0x00) {
      if (pointer >= bank.size()) {
        return Result<Ff2RegisterChannel>{
            {}, base::Error{base::Code::TrackOutOfRange,
                            "FF2 bank-$05 SFX loop count at the end of the bank", startCpu}};
      }
      count = bank[pointer];
      ++pointer;
      continue;
    }
    if (pointer + 4 > bank.size()) {
      return Result<Ff2RegisterChannel>{
          {}, base::Error{base::Code::TrackOutOfRange,
                          "FF2 bank-$05 SFX register write at the end of the bank", startCpu}};
    }
    Ff2RegisterEvent event;
    event.frames = command;
    for (std::size_t i = 0; i < 4; ++i) event.registers[i] = bank[pointer + i];
    pointer += 4;
    channel.events.push_back(event);
  }
  channel.budgetExhausted = true;
  return Result<Ff2RegisterChannel>{std::move(channel), {}};
}

[[nodiscard]] std::vector<Ff2SfxCandidate> detectFf2Sfx(std::span<const std::uint8_t> rom,
                                                       const NesDriverRom& driver) {
  std::vector<Ff2SfxCandidate> found;
  const auto engineBank = bankImage(rom, driver.engineBankRomOffset);
  if (engineBank.size() < 0x4000) return found;

  // The five music-table entries: docs/37 §1.1's rows. Their headers are three words inside the same
  // bank; a row is only listed when its header really resolves there. The table starts at `$9E0D`
  // (nes_ff2.h's kFf2TrackTableCpu) and its stride is one word.
  for (const int track : kFf2MusicSfxTrackNumbers) {
    const std::size_t tableEntry =
        (kFf2TrackTableCpu - driver.windowBase) + static_cast<std::size_t>(track) * 2;
    const std::uint16_t headerCpu = readWord(engineBank, tableEntry);
    if (headerCpu == 0xFFFF || !bankHas(engineBank, headerCpu, 6)) continue;
    Ff2SfxCandidate candidate;
    candidate.family = Ff2SfxCandidate::Family::MusicTrack;
    candidate.trackNumber = track;
    candidate.headerCpu = headerCpu;
    candidate.square2Cpu = readWord(engineBank, headerCpu - 0x8000);
    candidate.noiseCpu = readWord(engineBank, headerCpu - 0x8000 + 2);
    found.push_back(candidate);
  }

  // The bank-$05 mini-driver's script table. `engineBank` is bank $0D, so the script bank is reached
  // through its own file offset (five 16 KB banks before $0D).
  const std::uint32_t scriptBankFileOffset =
      driver.engineBankRomOffset - (0x0D - 0x05) * 0x4000;
  const auto scriptBank = bankImage(rom, scriptBankFileOffset);
  if (scriptBank.size() < 0x4000) return found;
  for (int id = 0; id < kFf2SfxScriptTableEntries; ++id) {
    const std::uint16_t headerCpu = readWord(scriptBank, kFf2SfxScriptTableCpu - 0x8000 +
                                                             static_cast<std::size_t>(id) * 2);
    // A null entry is a real hole in the game's id space, not a script: not listed.
    if (headerCpu == 0x0000 || headerCpu == 0xFFFF) continue;
    if (!bankHas(scriptBank, headerCpu, 4)) continue;
    Ff2SfxCandidate candidate;
    candidate.family = Ff2SfxCandidate::Family::RegisterScript;
    candidate.scriptId = id;
    candidate.headerCpu = headerCpu;
    candidate.square2Cpu = readWord(scriptBank, headerCpu - 0x8000);
    candidate.noiseCpu = readWord(scriptBank, headerCpu - 0x8000 + 2);
    found.push_back(candidate);
  }
  return found;
}

// =============================================================================================
// FF3 — the 97-entry SFX table in bank $36 (docs/126 §3)
// =============================================================================================

struct Ff3SfxCandidate {
  int tableIndex = 0;
  std::uint16_t headerCpu = 0;
  std::uint16_t square2Cpu = 0xFFFF;
  std::uint16_t noiseCpu = 0xFFFF;
};

[[nodiscard]] std::vector<Ff3SfxCandidate> detectFf3Sfx(std::span<const std::uint8_t> rom,
                                                       const NesDriverRom& driver) {
  std::vector<Ff3SfxCandidate> found;
  const auto bank = bankImage(rom, driver.engineBankRomOffset);
  if (bank.size() < 0x2000) return found;
  const std::size_t tableOffset = kFf3SfxTableCpu - driver.windowBase;
  if (tableOffset + static_cast<std::size_t>(kFf3SfxTableEntries) * 2 > bank.size()) return found;
  for (int index = 0; index < kFf3SfxTableEntries; ++index) {
    const std::uint16_t headerCpu = readWord(bank, tableOffset + static_cast<std::size_t>(index) * 2);
    if (headerCpu == 0x0000 || headerCpu == 0xFFFF) continue;
    // All SFX data is in bank $36's 8 KB $8000-$9FFF window (docs/38 §1): an address outside it would be
    // a different 8 KB bank, so it is not this table's SFX.
    if (headerCpu < driver.windowBase || headerCpu + 4 > 0xA000) continue;
    if (!bankHas(bank, headerCpu, 4)) continue;
    Ff3SfxCandidate candidate;
    candidate.tableIndex = index;
    candidate.headerCpu = headerCpu;
    candidate.square2Cpu = readWord(bank, headerCpu - 0x8000);
    candidate.noiseCpu = readWord(bank, headerCpu - 0x8000 + 2);
    found.push_back(candidate);
  }
  return found;
}

// =============================================================================================
// the register-script landing: raw APU writes -> the model -> AKAO (docs/126 §2)
// =============================================================================================
//
// THE MODEL IS THE SAME ONE THE MUSIC PATH LANDS IN: an `akao::Sequence` with `driver = SourceDriver::Nes`
// whose events carry the canonical categories/mnemonics the model -> AKAO codec reads (`Note`, `Rest`,
// `Volume`, `Instrument`, `NoiseOn`, `NoiseOff`, `TempoBpm`, `End`). The codec is then run unchanged, so a
// sound effect reaches the player through exactly the same path as a song.

[[nodiscard]] Event modelEvent(Category category, const char* mnemonic, std::uint8_t opcode,
                               std::int32_t operand, std::int32_t tick, std::int32_t span) {
  Event event;
  event.category = category;
  event.mnemonic = mnemonic;
  event.opcode = opcode;
  event.operand = operand;
  event.tick = tick;
  if (span != 0) {
    event.deltaTime = span;
    event.duration = span;
  }
  return event;
}

// THE TICK GRID A SOUND EFFECT NEEDS, and why it is not the music path's 2-ticks-per-frame law.
//
// An AKAO note byte carries its delta together with its pitch, so a note's span must be ONE entry of the
// delta table `{192,96,48,24,12,6,3,32,16,8,4}` (docs/10 §10.5): the shortest representable note is 3
// ticks. At the music path's law (one NES tick = two master ticks) a one-frame event is a 2-tick note,
// which the format CANNOT write - and the sound-effect data is full of one-and-a-bit-frame events (FF3's
// SFX streams use length code F = one NES tick, and FF2's register scripts have 1- and 5-frame waits).
// The model -> AKAO codec drops such a span (it tallies `ticksNotRepresentable`), so the decoded effect
// would lose the very notes that make it a sound.
//
// The fix is the exact one: DOUBLE THE GRID. Every event's span is emitted as `frames * 4` master ticks
// and the sequence's tempo is doubled (150 -> 300 BPM), so a master tick lasts half as long and the
// wall-clock timing is unchanged; every span is now a multiple of 4 ticks, and `4 * n` is representable
// for every n (verified by the scaling check in docs/126 §2.4). The sequences say so in their diagnostics;
// the music path's law is untouched.
constexpr int kRegisterTicksPerFrame = 4;
constexpr int kRegisterScriptBpm = 300;

// An FF3 SFX model on the standard 2-ticks-per-frame grid, moved onto the same doubled grid the FF2
// register scripts use: every tick, span and vibrato delay is multiplied by two and every tempo operand by
// two. The FF3 SFX format has a FIXED 150 BPM and must not send `$E0` (docs/38 §1), so a stream usually
// carries no tempo event at all; one is added at tick 0 so the sequence does not fall back to the player's
// default tempo.
// A SEQUENCE NEEDS A TEMPO EVENT, or the player falls back to its default tempo (120 BPM) and the effect
// plays at the wrong speed. The FF2 register landing emits one on the square-2 track, but a script whose
// square-2 channel is absent (id `$00` is noise-only) would have none at all - so the guarantee is made
// explicit here, on the first track that has any events.
void ensureTempoEvent(Sequence& sequence, int bpm) {
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Tempo) return;
    }
  }
  for (Track& track : sequence.tracks) {
    if (track.events.empty()) continue;
    Event tempo = modelEvent(Category::Tempo, "TempoBpm", 0xE0, bpm, 0, 0);
    tempo.raw[0] = static_cast<std::uint8_t>(std::min(bpm, 255));
    track.events.insert(track.events.begin(), tempo);
    return;
  }
}

void doubleSfxModelGrid(Sequence& sequence) {
  // The FF3 SFX format has a FIXED 150 BPM and must not send `$E0` (docs/38 §1), so a stream usually
  // carries no tempo event at all; one is added at the reference tempo before the grid is doubled.
  ensureTempoEvent(sequence, kRegisterScriptBpm / 2);
  for (Track& track : sequence.tracks) {
    for (Event& event : track.events) {
      event.tick *= 2;
      if (event.deltaTime != 0) event.deltaTime *= 2;
      if (event.duration != 0) event.duration *= 2;
      if (event.category == Category::Tempo && event.operand > 0) {
        event.operand *= 2;
        event.raw[0] = static_cast<std::uint8_t>(std::min(event.operand, 255));
      }
      if (event.hasVibrato) event.vibrato.delayTicks *= 2;
    }
    track.endTick *= 2;
  }
  sequence.diagnostics.push_back(
      "the sequence is on a doubled master-tick grid (one NES frame = 4 ticks, tempo 300 BPM): AKAO's "
      "shortest note is 3 ticks, and this effect's one-frame events are unrepresentable on the music "
      "path's 2-tick grid, so the grid was doubled and the tempo with it - wall-clock timing and every "
      "written duration are unchanged (docs/126 §2.4)");
}

[[nodiscard]] int midiKeyForNesPeriod(int period) noexcept {
  if (period <= 0) return -1;
  const double hz = kNesCpuClockHz / (16.0 * static_cast<double>(period + 1));
  const double key = 69.0 + 12.0 * std::log2(hz / 440.0);
  return static_cast<int>(std::lround(key));
}

// THE 2A03 SWEEP UNIT, AS THE GLIDE IT IS (docs/35 §1.3, docs/126 §2.5).
//
// `$4005 eppp nsss`: with the enable bit set the unit updates the channel's period every `ppp+1`
// HALF-frames (one half-frame is 120.09 Hz), moving it by `period >> sss`, upward by default (`nnn = 1`
// negates it and moves the period DOWN, which raises the pitch). The law is geometric in period, so the
// semitone displacement after a run of updates is `12 * log2(startPeriod / endPeriod)`; the target format's
// `0xA4` glide interpolates linearly in semitones, which agrees at the endpoints and is the documented
// approximation between them (the same one `nes_hub.cpp`'s `landSweepSlide` makes for FF3's `$F8`).
[[nodiscard]] int sweepSemitonesForEvent(std::uint8_t sweep, int period, int frames) noexcept {
  if ((sweep & 0x80) == 0 || period <= 0 || frames <= 0) return 0;
  const int divider = (sweep >> 4) & 0x07;  // one update every divider + 1 half-frames
  const bool negate = (sweep & 0x08) != 0;
  const int shift = sweep & 0x07;
  int current = period;
  // Two half-frame clocks per video frame.
  int updates = (frames * 2) / (divider + 1);
  updates = std::min(updates, 300);
  for (int i = 0; i < updates; ++i) {
    const int delta = (shift == 0) ? current : (current >> shift);
    if (delta == 0) break;
    current = negate ? (current - delta) : (current + delta);
    if (current > 0x7FF) current = 0x7FF;
    if (current < 8) current = 8;
  }
  if (current == period) return 0;
  const double semitones = 12.0 * std::log2(static_cast<double>(period) / static_cast<double>(current));
  return static_cast<int>(std::lround(semitones));
}

// WHAT ONE RAW REGISTER EVENT SAYS, in the model's vocabulary. Empty for an event that makes no sound.
struct RegisterEventPlan {
  int volume = 0;      // 0..15, the channel level at the note's start
  int decayTicks = 0;  // >0: the hardware envelope reaches silence this far into the note
  int key = -1;        // MIDI key (square) or the $400E noise code (noise)
  int program = 0;     // the NES bank program to seed/switch to, or -1 when it does not change
  int pitchSemitones = 0;  // the sweep's endpoint offset, 0 = no glide
  bool rest = false;
};

[[nodiscard]] int dutyProgram(std::uint8_t ctrl) noexcept {
  switch ((ctrl >> 6) & 0x03) {
    case 0: return static_cast<int>(nesProgramNumber(NesVoiceIndex::Pulse12, 0));
    case 1: return static_cast<int>(nesProgramNumber(NesVoiceIndex::Pulse25, 0));
    case 2: return static_cast<int>(nesProgramNumber(NesVoiceIndex::Pulse50, 0));
    default: return static_cast<int>(nesProgramNumber(NesVoiceIndex::Pulse75, 0));
  }
}

// THE HARDWARE VOLUME ENVELOPE (`$400C`/`$4004` bit 4 clear): the channel starts at 15 and steps down
// once every `(low nibble + 1)` quarter-frames (240 Hz), so silence arrives after
// `15 * (x + 1) / 4` frames. Constant-volume writes (bit 4 set) take their level from the low nibble; a
// constant level of 0 is the only silent register state.
[[nodiscard]] int envelopeSilenceTicks(std::uint8_t ctrl) noexcept {
  const int rate = ctrl & 0x0F;
  const double frames = 15.0 * static_cast<double>(rate + 1) / 4.0;
  return static_cast<int>(std::lround(frames * static_cast<double>(kNesTicksToMaster)));
}

[[nodiscard]] RegisterEventPlan planSquare2Event(const Ff2RegisterEvent& event) noexcept {
  RegisterEventPlan plan;
  const std::uint8_t ctrl = event.registers[0];
  const std::uint8_t sweep = event.registers[1];
  const int period = static_cast<int>(event.registers[2]) |
                     ((static_cast<int>(event.registers[3]) & 0x07) << 8);
  // A period of 0 is $4003's silent high byte: the hardware plays at ~112 kHz, inaudible. The register
  // scripts use exactly this state for their gaps (a `[n][00 00 00 08]` event), so it is a rest.
  if (period == 0) {
    plan.rest = true;
    return plan;
  }
  const bool constantVolume = (ctrl & 0x10) != 0;
  plan.volume = constantVolume ? (ctrl & 0x0F) : 15;
  if (constantVolume && plan.volume == 0) {
    plan.rest = true;
    return plan;
  }
  plan.decayTicks = constantVolume ? 0 : envelopeSilenceTicks(ctrl);
  plan.key = midiKeyForNesPeriod(period);
  if (plan.key < 0 || plan.key > 127) {
    plan.rest = true;  // outside MIDI's key space: the model's notes cannot carry it
    return plan;
  }
  plan.program = dutyProgram(ctrl);
  plan.pitchSemitones = sweepSemitonesForEvent(sweep, period, event.frames);
  return plan;
}

[[nodiscard]] RegisterEventPlan planNoiseEvent(const Ff2RegisterEvent& event) noexcept {
  RegisterEventPlan plan;
  const std::uint8_t ctrl = event.registers[0];
  const bool constantVolume = (ctrl & 0x10) != 0;
  plan.volume = constantVolume ? (ctrl & 0x0F) : 15;
  if (constantVolume && plan.volume == 0) {
    plan.rest = true;
    return plan;
  }
  plan.decayTicks = constantVolume ? 0 : envelopeSilenceTicks(ctrl);
  plan.key = event.registers[2] & 0x0F;  // $400E's period code; FF2's scripts use white-noise codes 0-15
  plan.program = static_cast<int>(nesProgramNumber(NesVoiceIndex::Noise, 0));
  return plan;
}

struct LandedRawChannel {
  Track track;
  int notes = 0;
  int rests = 0;
  int slides = 0;
  int frames = 0;
  int volumeEvents = 0;
};

// LAND ONE RAW-REGISTER CHANNEL. The channel is described by the callbacks' answers above: a square-2
// channel becomes notes/volume/instrument events on track 0, a noise channel becomes NoiseOn + notes with
// the period code as the key on track 1. Every register write the model cannot carry (the sweep's shape,
// the noise length counter) is counted and named in the diagnostics rather than silently dropped.
[[nodiscard]] LandedRawChannel landSquare2Channel(const std::vector<Ff2RegisterEvent>& events) {
  LandedRawChannel landed;
  Track& track = landed.track;
  int tick = 0;
  // THE DOUBLED GRID (see `kRegisterTicksPerFrame`): one event frame is four master ticks and the sequence
  // tempo is 300 BPM, which is the frame law's timing at double resolution.
  Event tempo = modelEvent(Category::Tempo, "TempoBpm", 0xE0, kRegisterScriptBpm, 0, 0);
  tempo.raw[0] = static_cast<std::uint8_t>(kRegisterScriptBpm);
  track.events.push_back(tempo);
  int lastProgram = -1;
  for (const Ff2RegisterEvent& event : events) {
    const int span = event.frames * kRegisterTicksPerFrame;
    landed.frames += event.frames;
    const RegisterEventPlan plan = planSquare2Event(event);
    if (plan.rest) {
      track.events.push_back(modelEvent(Category::Rest, "Rest", 0, 0, tick, span));
      ++landed.rests;
      tick += span;
      continue;
    }
    if (plan.program != lastProgram) {
      Event instrument = modelEvent(Category::Control, "Instrument", 0, plan.program, tick, 0);
      track.events.push_back(instrument);
      lastProgram = plan.program;
    }
    if (plan.pitchSemitones != 0) {
      // The glide is pushed BEFORE its note (the model -> AKAO codec's `0xA4` is a delta from the note's
      // own pitch and the note-on restarts the accumulated offset, so the event belongs to this note).
      Event slide = modelEvent(Category::Control, kPitchSlideMnemonic, 0, plan.pitchSemitones, tick, 0);
      slide.raw[0] = static_cast<std::uint8_t>(std::clamp(span, 1, 255));
      slide.raw[1] = static_cast<std::uint8_t>(plan.pitchSemitones & 0xFF);
      slide.operandBytes = 2;
      slide.signedOperand = plan.pitchSemitones;
      track.events.push_back(slide);
      ++landed.slides;
    }
    // The level is a raw NES 0..15 value: opcode != 0 tells the codec to scale it once (`0xA8`
    // Expression), exactly as the music landings do.
    Event volume = modelEvent(Category::Control, "Volume", 0xE1, plan.volume, tick, 0);
    track.events.push_back(volume);
    ++landed.volumeEvents;
    if (plan.decayTicks > 0 && plan.decayTicks < span) {
      track.events.push_back(modelEvent(Category::Control, "Volume", 0xE1, 0, tick + plan.decayTicks, 0));
      ++landed.volumeEvents;
    }
    Event note = modelEvent(Category::Note, "Note", 0, 0, tick, span);
    note.key = plan.key;
    track.events.push_back(note);
    ++landed.notes;
    tick += span;
  }
  Event end = modelEvent(Category::End, "End", 0xFF, 0, tick, 0);
  end.operandBytes = 0;
  track.events.push_back(end);
  track.reachedEnd = true;
  track.endTick = tick;
  return landed;
}

[[nodiscard]] LandedRawChannel landNoiseChannel(const std::vector<Ff2RegisterEvent>& events) {
  LandedRawChannel landed;
  Track& track = landed.track;
  track.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
  int tick = 0;
  Event seed = modelEvent(Category::Control, "Instrument",
                          static_cast<std::uint8_t>(nesProgramNumber(NesVoiceIndex::Noise, 0)),
                          static_cast<int>(nesProgramNumber(NesVoiceIndex::Noise, 0)), 0, 0);
  track.events.push_back(seed);
  int lastCode = -1;
  bool noiseOn = false;
  for (const Ff2RegisterEvent& event : events) {
    const int span = event.frames * kRegisterTicksPerFrame;
    landed.frames += event.frames;
    const RegisterEventPlan plan = planNoiseEvent(event);
    if (plan.rest) {
      track.events.push_back(modelEvent(Category::Rest, "Rest", 0, 0, tick, span));
      ++landed.rests;
      tick += span;
      continue;
    }
    if (plan.key != lastCode) {
      Event flag = modelEvent(Category::Control, "NoiseOn", 0, plan.key, tick, 0);
      track.events.push_back(flag);
      noiseOn = true;
      lastCode = plan.key;
    }
    Event volume = modelEvent(Category::Control, "Volume", 0xE1, plan.volume, tick, 0);
    track.events.push_back(volume);
    ++landed.volumeEvents;
    if (plan.decayTicks > 0 && plan.decayTicks < span) {
      track.events.push_back(modelEvent(Category::Control, "Volume", 0xE1, 0, tick + plan.decayTicks, 0));
      ++landed.volumeEvents;
    }
    Event note = modelEvent(Category::Note, "Note", 0, 0, tick, span);
    note.key = plan.key;
    track.events.push_back(note);
    ++landed.notes;
    tick += span;
  }
  if (noiseOn) {
    track.events.push_back(modelEvent(Category::Control, "NoiseOff", 0, 0, tick, 0));
  }
  Event end = modelEvent(Category::End, "End", 0xFF, 0, tick, 0);
  end.operandBytes = 0;
  track.events.push_back(end);
  track.reachedEnd = true;
  track.endTick = tick;
  return landed;
}

}  // namespace

// =============================================================================================
// THE PUBLIC CONTRACT
// =============================================================================================

std::vector<NesSfxEntry> listNesSoundEffects(std::span<const std::uint8_t> rom) {
  std::vector<NesSfxEntry> entries;
  const NesRomProbe probe = probeNesRom(rom);
  if (probe.game == NesGame::Unknown) return entries;

  // ---- FF1: the ad-hoc code routines, listed with verified = false (docs/126 §1). ---------------
  if (probe.game == NesGame::Ff1) {
    for (const Ff1SfxRoutine& routine : kFf1SfxRoutines) {
      const std::size_t signatureAt = ff1SignatureFileOffset(routine);
      if (!matches(rom, signatureAt, routine.signature, routine.signatureLength)) continue;
      NesSfxEntry entry;
      entry.row.kind = collection::SongKind::SoundEffect;
      entry.row.title = routine.title;
      entry.row.sourceIndex = static_cast<int>(entries.size());
      entry.row.length = 0;
      entry.row.addressIsAram = false;
      // THE ROW IS OFFERED BUT NOT VERIFIED: the engine plays it, this build cannot reproduce it as a
      // sequence. The header says such a row is listed with the caveat shown.
      entry.row.verified = false;
      entry.kind = NesSfxKind::EngineCode;
      entry.cpuAddress = routine.routineCpu;
      entry.fileOffset = ff1FileOffset(routine);
      entry.row.address = entry.fileOffset;
      char evidence[320];
      std::snprintf(evidence, sizeof(evidence),
                    "FF1 bank $%02X $%04X %s: ad-hoc APU code, no stream - writes %s",
                    routine.bank, routine.routineCpu, routine.title, routine.writes);
      entry.evidence = evidence;
      entries.push_back(std::move(entry));
    }
    return entries;
  }

  // ---- FF2: five music-table tracks + the bank-$05 register scripts (docs/126 §2). --------------
  if (probe.game == NesGame::Ff2) {
    const NesDriverRom& driver = kNesDrivers[1];
    const auto engineBank = bankImage(rom, driver.engineBankRomOffset);
    const std::uint32_t scriptBankFileOffset = driver.engineBankRomOffset - (0x0D - 0x05) * 0x4000;
    for (const Ff2SfxCandidate& candidate : detectFf2Sfx(rom, driver)) {
      NesSfxEntry entry;
      entry.row.kind = collection::SongKind::SoundEffect;
      entry.row.sourceIndex = static_cast<int>(entries.size());
      char evidence[320];
      if (candidate.family == Ff2SfxCandidate::Family::MusicTrack) {
        const char* name = nesSongName(NesGame::Ff2, candidate.trackNumber);
        entry.row.title = name != nullptr ? name : ("Sound Effect " + std::to_string(candidate.trackNumber));
        entry.kind = NesSfxKind::EngineSequenced;
        entry.row.verified = true;
        entry.cpuAddress = candidate.headerCpu;
        entry.fileOffset = driver.engineBankRomOffset + (candidate.headerCpu - 0x8000);
        entry.row.address = entry.fileOffset;
        entry.row.length = 6;  // the three-word header
        std::snprintf(evidence, sizeof(evidence),
                      "FF2 music track table entry $%02X (%s): header $%04X at file 0x%05X, streams "
                      "$%04X/$%04X/$%04X - a non-looping music track, decoded by the music decoder",
                      candidate.trackNumber, entry.row.title.c_str(), candidate.headerCpu,
                      entry.fileOffset, candidate.square2Cpu,
                      readWord(engineBank, candidate.headerCpu - 0x8000 + 2),
                      readWord(engineBank, candidate.headerCpu - 0x8000 + 4));
      } else {
        char title[48];
        std::snprintf(title, sizeof(title), "SFX Script %02X", candidate.scriptId);
        entry.row.title = title;
        entry.kind = NesSfxKind::RegisterScript;
        entry.row.verified = true;
        entry.cpuAddress = candidate.headerCpu;
        entry.fileOffset = scriptBankFileOffset + (candidate.headerCpu - 0x8000);
        entry.row.address = entry.fileOffset;
        entry.row.length = 4;  // the two-word header
        std::snprintf(evidence, sizeof(evidence),
                      "FF2 bank $05 raw-register SFX script id $%02X: header $%04X at file 0x%05X, "
                      "square-2 $%04X, noise $%04X (mini-driver $BA00, 33-entry table $BB5F)",
                      candidate.scriptId, candidate.headerCpu, entry.fileOffset, candidate.square2Cpu,
                      candidate.noiseCpu);
      }
      entry.evidence = evidence;
      entries.push_back(std::move(entry));
    }
    return entries;
  }

  // ---- FF3: the 97-entry table in bank $36 (docs/126 §3). ---------------------------------------
  {
    const NesDriverRom& driver = kNesDrivers[2];
    for (const Ff3SfxCandidate& candidate : detectFf3Sfx(rom, driver)) {
      NesSfxEntry entry;
      entry.row.kind = collection::SongKind::SoundEffect;
      entry.row.sourceIndex = static_cast<int>(entries.size());
      char title[48];
      std::snprintf(title, sizeof(title), "Sound Effect %02d", candidate.tableIndex);
      entry.row.title = title;
      entry.kind = NesSfxKind::EngineSequenced;
      entry.row.verified = true;
      entry.cpuAddress = candidate.headerCpu;
      entry.fileOffset = driver.engineBankRomOffset + (candidate.headerCpu - 0x8000);
      entry.row.address = entry.fileOffset;
      entry.row.length = 4;  // the two-word header
      char evidence[320];
      std::snprintf(evidence, sizeof(evidence),
                    "FF3 bank $36 SFX table entry $%02X: header $%04X at file 0x%05X, square-2 $%04X, "
                    "noise $%04X - same stream language as the music, fixed 150 BPM",
                    candidate.tableIndex, candidate.headerCpu, entry.fileOffset, candidate.square2Cpu,
                    candidate.noiseCpu);
      entry.evidence = evidence;
      entries.push_back(std::move(entry));
    }
    return entries;
  }
}

NesRomSong decodeNesRomSoundEffect(std::span<const std::uint8_t> rom, int index,
                                   const NesTargetOptions& options) {
  NesRomSong out;
  const NesRomProbe probe = probeNesRom(rom);
  out.game = probe.game;
  out.detail = probe.detail;
  if (probe.game == NesGame::Unknown) {
    out.error = probe.detail;
    return out;
  }
  const std::vector<NesSfxEntry> entries = listNesSoundEffects(rom);
  if (index < 0 || index >= static_cast<int>(entries.size())) {
    out.error = "sound effect " + std::to_string(index) + " is outside this ROM's 0.." +
                std::to_string(entries.size() == 0 ? 0 : static_cast<int>(entries.size()) - 1) +
                " sound-effect list";
    return out;
  }
  const NesSfxEntry& entry = entries[static_cast<std::size_t>(index)];
  out.songNumber = index;

  // ---- FF1: code-only. Named refusal, never a fabricated sequence. -----------------------------
  if (probe.game == NesGame::Ff1) {
    char error[400];
    std::snprintf(error, sizeof(error),
                  "FF1 sound effect '%s' is ad-hoc 6502 code (bank $%02X, file 0x%05X) outside the music "
                  "engine: it writes the APU registers on its own schedule from game state, so there is "
                  "no note stream to decode (docs/126 §1)",
                  entry.row.title.c_str(), entry.cpuAddress >= 0xC000 ? 0x0F : 0x0B, entry.fileOffset);
    out.error = error;
    return out;
  }

  const NesDriverRom& driver = probe.game == NesGame::Ff2 ? kNesDrivers[1] : kNesDrivers[2];

  // ---- FF2, the five music-table tracks and the bank-$05 register scripts. ---------------------
  if (probe.game == NesGame::Ff2) {
    // THE LIST IS BUILT BY ITERATING THE CANDIDATES, so `entries[i]` and `candidates[i]` name the same
    // effect, and the engine's own handle (music track number, script id) comes from the candidate rather
    // than being guessed back from an address (FF3's table has ids that alias one header, which an address
    // match cannot tell apart).
    const std::vector<Ff2SfxCandidate> candidates = detectFf2Sfx(rom, driver);
    if (index >= static_cast<int>(candidates.size())) {
      out.error = "the FF2 sound-effect row no longer resolves in this image";
      return out;
    }
    const Ff2SfxCandidate& candidate = candidates[static_cast<std::size_t>(index)];

    // ---- the five music-table tracks: decode through the MUSIC path unchanged. ----------------
    if (entry.kind == NesSfxKind::EngineSequenced &&
        candidate.family == Ff2SfxCandidate::Family::MusicTrack) {
      const int trackNumber = candidate.trackNumber;
      const auto bank = bankImage(rom, driver.engineBankRomOffset);
      const Result<Ff2Song> song = decodeFf2Song(bank, static_cast<std::uint8_t>(trackNumber));
      if (!song.ok()) {
        out.error = song.error.detail;
        return out;
      }
      const NesHubSong hub = ff2ToHub(*song);
      NesTargetSong target = nesToAkao(hub.sequence, {}, options);
      out.songNumber = trackNumber;
      out.hubTally = hub.tally;
      out.targetTally = target.tally;
      out.sequence = std::move(target.sequence);
      out.ok = true;
      out.detail = entry.evidence;
      return out;
    }

    // ---- FF2 register scripts: the documented raw-write translation (docs/126 §2). -------------
    if (entry.kind == NesSfxKind::RegisterScript &&
        candidate.family == Ff2SfxCandidate::Family::RegisterScript) {
      const std::uint32_t scriptBankFileOffset = driver.engineBankRomOffset - (0x0D - 0x05) * 0x4000;
      const auto scriptBank = bankImage(rom, scriptBankFileOffset);
      if (scriptBank.size() < 0x4000) {
        out.error = "FF2's bank $05 is truncated in this image";
        return out;
      }
      const int scriptId = candidate.scriptId;
      Ff2RegisterChannel square2;
      Ff2RegisterChannel noise;
      if (candidate.square2Cpu != 0xFFFF) {
        const auto parsed = parseFf2RegisterChannel(scriptBank, candidate.square2Cpu);
        if (!parsed.ok()) {
          out.error = parsed.error.detail;
          return out;
        }
        square2 = *parsed;
      }
      if (candidate.noiseCpu != 0xFFFF) {
        const auto parsed = parseFf2RegisterChannel(scriptBank, candidate.noiseCpu);
        if (!parsed.ok()) {
          out.error = parsed.error.detail;
          return out;
        }
        noise = *parsed;
      }
      if ((!square2.present || square2.events.empty()) && (!noise.present || noise.events.empty())) {
        out.error = "the FF2 register script has no register events";
        return out;
      }

      Sequence model;
      model.driver = SourceDriver::Nes;
      model.ppqn = akseq::codec::akao::kPpqn;
      model.id = static_cast<std::uint16_t>(scriptId);
      model.diagnostics.push_back(
          "imported from Final Fantasy II (NES) bank $05 SFX script $" + hexAddress(scriptId, 2) +
          ": raw APU register writes translated to notes, volume and noise (docs/126 §2)");
      model.diagnostics.push_back(
          "the mini-driver is frame-clocked: one event frame = one NES frame = 4 master ticks on this "
          "sequence's doubled grid at 300 BPM (docs/126 §2.4)");
      if (!square2.terminated || !noise.terminated) {
        model.diagnostics.push_back(
            "a script channel did not reach its $FF terminator; the landing ends it at the last event");
      }
      if (square2.present) {
        const LandedRawChannel landed = landSquare2Channel(square2.events);
        model.noteCount += static_cast<std::size_t>(landed.notes);
        model.tracks.push_back(landed.track);
        out.hubTally.tracks += 1;
        out.hubTally.notes += landed.notes;
        out.hubTally.rests += landed.rests;
        if (landed.slides > 0) {
          model.diagnostics.push_back(
              "the $4005 hardware sweep is landed as one 0xA4 glide per event (" +
              std::to_string(landed.slides) + " glide(s)); the APU's law is geometric in period and the "
              "target's glide is linear in semitones, so the endpoints are exact and the interior is the "
              "documented approximation");
        }
      } else {
        model.tracks.push_back(Track{});
        out.hubTally.absentChannels += 1;
      }
      if (noise.present) {
        const LandedRawChannel landed = landNoiseChannel(noise.events);
        model.noteCount += static_cast<std::size_t>(landed.notes);
        model.tracks.push_back(landed.track);
        out.hubTally.tracks += 1;
        out.hubTally.notes += landed.notes;
        out.hubTally.rests += landed.rests;
      } else {
        model.tracks.push_back(Track{});
        out.hubTally.absentChannels += 1;
      }
      // A noise-only script (id `$00`) gets its tempo here: without one the player's default 120 BPM would
      // play the effect at the wrong speed.
      ensureTempoEvent(model, kRegisterScriptBpm);
      NesTargetSong target = nesToAkao(model, {}, options);
      out.songNumber = scriptId;  // the engine's own script id ($BB5F table index)
      out.targetTally = target.tally;
      out.sequence = std::move(target.sequence);
      out.ok = true;
      out.detail = entry.evidence;
      return out;
    }
    out.error = "this FF2 sound-effect row has a kind the decoder cannot handle";
    return out;
  }

  // ---- FF3: decode through the music decoder, with the driver's own envelope tables. ------------
  if (probe.game == NesGame::Ff3) {
    const auto bank = bankImage(rom, driver.engineBankRomOffset);
    if (bank.size() < 0x2000) {
      out.error = "FF3's bank $36 is truncated in this image";
      return out;
    }
    // THE LIST IS THE TABLE, IN TABLE ORDER (every one of the 97 ids has a valid header), so `candidates[i]`
    // is the row `entries[i]` was built from. Taking the index itself also keeps the three ids that alias
    // entry 0's header distinct: each row keeps its OWN table id in `songNumber`.
    const std::vector<Ff3SfxCandidate> candidates = detectFf3Sfx(rom, driver);
    if (index >= static_cast<int>(candidates.size())) {
      out.error = "the FF3 sound-effect row no longer resolves in this image";
      return out;
    }
    const Ff3SfxCandidate& found = candidates[static_cast<std::size_t>(index)];
    // THE TWO-HALF WINDOW the music path uses (docs/38 §6): FF3's streams and their loop destinations
    // are CPU addresses that the same bank may be mapped at $8000 or $A000, so the walker is handed the
    // bank twice and every $8xxx/$9xxx address resolves to the bank's own byte.
    constexpr std::size_t kBankBytes = 0x2000;
    std::vector<std::uint8_t> window(kBankBytes * 2);
    std::copy(bank.begin(), bank.begin() + static_cast<std::ptrdiff_t>(kBankBytes), window.begin());
    std::copy(bank.begin(), bank.begin() + static_cast<std::ptrdiff_t>(kBankBytes),
              window.begin() + static_cast<std::ptrdiff_t>(kBankBytes));
    std::array<std::uint16_t, kFf3ChannelCount> offsets{};
    offsets.fill(0xFFFF);
    offsets[static_cast<std::size_t>(Ff3Channel::Square2)] = found.square2Cpu;
    offsets[static_cast<std::size_t>(Ff3Channel::Noise)] = found.noiseCpu;
    const Result<Ff3Song> song = decodeFf3Song(window, offsets, 0);
    if (!song.ok()) {
      out.error = song.error.detail;
      return out;
    }
    // THE DRIVER'S OWN ENVELOPE TABLES, exactly as the music path supplies them: an FF3 SFX stream
    // selects volume/pitch envelopes by index (`$F5-$F7`) out of bank $36's fixed tables, so without them
    // the effects would lose their shape and their vibrato.
    std::vector<Ff3AsrEnvelope> envelopes;
    if (const auto decoded = decodeFf3VolumeEnvelopes(bank.first(kBankBytes)); decoded.ok()) {
      envelopes = decoded.value;
    }
    std::vector<Ff3PitchEnvelope> pitchEnvelopes;
    if (const auto decoded = decodeFf3PitchEnvelopes(bank.first(kBankBytes)); decoded.ok()) {
      pitchEnvelopes = decoded.value;
    }
    NesHubSong hub = ff3ToHub(*song, envelopes.empty() ? nullptr : &envelopes,
                              pitchEnvelopes.empty() ? nullptr : &pitchEnvelopes);
    // THE DOUBLED GRID (see `kRegisterTicksPerFrame` / `doubleSfxModelGrid`): FF3's SFX streams use
    // one-NES-tick note lengths, and AKAO cannot write a 2-tick note, so the model is moved onto 4
    // ticks per frame with the tempo doubled - exact wall-clock timing, and every span representable.
    doubleSfxModelGrid(hub.sequence);
    NesTargetSong target = nesToAkao(hub.sequence, {}, options);
    out.songNumber = found.tableIndex;  // the engine's own SFX table id ($92C5 index)
    out.hubTally = hub.tally;
    out.targetTally = target.tally;
    out.sequence = std::move(target.sequence);
    out.ok = true;
    out.detail = entry.evidence;
    return out;
  }

  out.error = "this image is not one of the three Final Fantasy engines";
  return out;
}

}  // namespace akseq::codec::nes
