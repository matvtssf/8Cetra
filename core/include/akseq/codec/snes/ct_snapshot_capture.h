// Akao Sequencer - Chrono Trigger SNAPSHOT GAME STATE (docs/175 WP-J).
//
// WHY THIS MODULE EXISTS. A `.spc` is not just a song: it is the APU's RAM, DSP registers and the
// driver's own zero page at one instant. Two CT symptoms in docs/175 have one root - the import
// reads only the sequence bytes and ignores that captured state:
//
//   1. `204 People Without Hope` (+ Variant 1/2). The plan's hypothesis was a CPU-conditional
//      (`$FA CpuControlledJumpV2`) on a RAM flag. MEASURED AND FALSIFIED: the three snapshots'
//      ARAM song bytes are identical (header at $2000, region $2024..$244D, 1065 bytes), their
//      per-track cursors are identical, dp $D2/$D3/$7B/$8E are 0 in all three, and no `$F9`/`$FA`
//      exists in any of the eight tracks. What DOES differ is the captured voice state: voice 7's
//      pitch register is $0233 / $08CC / $1198 in base / Variant 1 / Variant 2, and that is exactly
//      the audible difference in the oracle renders (oracle solo channel 7 opens at 50-200 Hz /
//      725-875 Hz / 1475-1750 Hz). `readCtSnapshotCapture` exposes that state.
//
//   2. `999 Ozzie Scream.spc`. The oracle plays a sound effect; the import plays the stale music
//      song. MEASURED: only DSP channel 8 sounds in every oracle window (rms 1400-1840); the
//      snapshot has KON=$C0 (voices 7,8 keyed), NON=$80 (noise on voice 8), voices 1-6 volumes
//      0/0, ENDX=$2F, dp $8E=$BD, and dp $1E/$20 = $411C/$412F - both cursors INSIDE the resident
//      effect bank's row $BD streams ($4111/$4134). So the snapshot is a CT EFFECT CAPTURE: the
//      driver is playing effect $BD while the music engine's sequence region is stale, silenced
//      state. `decodeCtSnapshotSoundEffect` decodes effect $BD from the snapshot's OWN resident
//      effect bank (ARAM $2F00 table + $3300..$46FF streams), the same synthetic machine state
//      docs/130 section 5 established for the cartridge route.
//
// THE STATE IS READ, NEVER INFERRED. Every field here comes from a byte of the snapshot; a caller
// that wants a different policy decides with it rather than having a guess baked into the import.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"  // Ff6Variant
#include "akseq/codec/snes/snes_spc.h"      // SpcSnapshot

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::snes {

// One S-DSP voice as the snapshot holds it. `pitch` is the 14-bit pitch register ($1000 = the
// sample's recorded rate); `keyed` is KON's bit; `ended` is ENDX's bit (the BRR reader reached an
// END flag and the note died there); the volumes are the raw signed bytes (both 0 = the driver has
// silenced this voice, which is how an effect capture suppresses the music).
struct CtCapturedVoice {
  bool keyed = false;
  bool ended = false;
  std::uint8_t sourceNumber = 0;  // SRCN: which DIR slot the voice is reading
  std::uint16_t pitch = 0;
  std::uint8_t volumeLeft = 0;
  std::uint8_t volumeRight = 0;
  std::uint8_t adsr1 = 0;
  std::uint8_t adsr2 = 0;
  std::uint8_t gain = 0;

  [[nodiscard]] bool silent() const noexcept { return volumeLeft == 0 && volumeRight == 0; }
};

// Everything a CT snapshot says about "what was happening at capture time".
struct CtSnapshotCapture {
  bool valid = false;
  std::string detail;  // always says how the state was read, or why it was not

  // --- the driver's zero page -------------------------------------------------------------------
  // The song header's ROM-side D pointer (dp/track region address) and the eight CURRENT per-track
  // stream cursors. The cursors are ARAM addresses; they differ from the header's track pointers by
  // however many events the driver had already consumed when the dump was taken.
  std::array<std::uint16_t, 8> trackCursors{};
  std::uint16_t delta = 0;            // dp $00/$01: the ROM -> ARAM relocation delta the driver adds
  std::uint16_t songHeaderAram = 0;   // where the V4 song header sits in this snapshot
  std::uint16_t songRegionAram = 0;   // CT's track region ($2024 for this driver)
  std::uint16_t songEndAram = 0;
  std::uint16_t songSpan = 0;

  // --- the S-DSP voices -------------------------------------------------------------------------
  std::array<CtCapturedVoice, 8> voices{};
  std::uint8_t keyOnMask = 0;   // KON
  std::uint8_t keyOffMask = 0;  // KOFF
  std::uint8_t endMask = 0;     // ENDX
  std::uint8_t noiseMask = 0;   // NON
  std::uint8_t masterVolumeLeft = 0;
  std::uint8_t masterVolumeRight = 0;
  int silentVoiceCount = 0;     // voices with both volumes 0: the driver's own suppression
  int keyedVoiceCount = 0;

  // --- the resident sound-effect bank and the SFX player's cursors (docs/130) --------------------
  bool effectBankPresent = false;
  int effectId = -1;             // the PLAYING row, derived from the live cursors (dp $8E is stale)
  std::uint16_t sfxCursor[2]{};  // dp $1E / dp $20 (the effect player's two voice cursors)
  // `effectCapture` is the measured rule, not a guess: the resident bank validates, a live cursor
  // lies inside one of a row's flattened streams (that row is `effectId`), and the music engine is
  // idle in the way an SFX takeover leaves it (`keyOnMask & 0x3F == 0`, at least one silenced
  // voice). A music capture's cursor cells can land in a stream by coincidence, which is why the
  // keyed-voice half is required.
  bool effectCapture = false;
};

// Read the state. Refuses (invalid + detail) for a non-CT snapshot or one whose V4 driver is not
// located. A music snapshot is `valid` with `effectCapture == false`.
[[nodiscard]] base::Result<CtSnapshotCapture> readCtSnapshotCapture(const SpcSnapshot& snapshot);

// THE RESIDENT CT EFFECT BANK, at its ARAM home: the 256 x two-u16 table at $2F00 and the streams
// at $3300..$46FF (docs/130 section 1 -- byte-identical in every capture). `ok` accepts the table
// only when at least 150 rows are non-zero AND every non-zero word lands in the stream area: a
// moved block answers "no effects detected" rather than walking whatever sits there.
[[nodiscard]] bool ctSnapshotEffectBankOk(std::span<const std::uint8_t> aram) noexcept;
[[nodiscard]] bool ctSnapshotEffectRow(std::span<const std::uint8_t> aram, int effectId,
                                       std::uint16_t* firstStream,
                                       std::uint16_t* secondStream) noexcept;

// Decode the snapshot's own resident sound effect (id -1 = the snapshot's dp $8E) into the
// canonical model, from the snapshot's OWN driver image and effect bank. The result carries the
// effect player's measured echo (EDL 5, EFB $41, EVOL $14, FIR $7F -- docs/130 section 5's
// constant) and a diagnostic naming the effect. This is the `999 Ozzie Scream` route: the music
// region the snapshot also contains is NOT decoded.
[[nodiscard]] base::Result<akao::Sequence> decodeCtSnapshotSoundEffect(const SpcSnapshot& snapshot,
                                                                      int effectId = -1);

// THE TUNING A CAPTURED PITCH REGISTER IMPLIES, given the bank row's unity key and fine offset.
// A captured voice plays its sample at `pitch / $1000` times the recorded rate; the model's note
// key that produces the same rate for a row tuned to `unityKey`/`fineCents` is this. Callers that
// want to resume a captured voice (the import/Markers policy of docs/175 WP-J) use it instead of
// inventing a key. Returns a fractional key; `cents` is the residual the row's fine tune cannot
// express exactly (the model has no per-note fine tune, so the name is the truth).
[[nodiscard]] double ctCapturedPitchKey(std::uint16_t capturedPitch, int unityKey,
                                       int fineCents) noexcept;

}  // namespace akseq::codec::snes
