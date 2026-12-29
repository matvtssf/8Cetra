#include "akseq/edit/tempo_range.h"

#include "akseq/codec/akao/akao_effect_map.h"         // kFf7TempoDivisor / kV3TempoDivisor (the measured pair)
#include "akseq/codec/snes/akao_snes_v1.h"            // ff4TempoToBpm, kBpmPerPeriod
#include "akseq/codec/snes/akao_snes_v3_convert.h"    // ff5BpmForTempoOperand
#include "akseq/codec/snes/akao_snes_v4_convert.h"    // ff6BpmForTempoOperand

namespace akseq::edit {

namespace {

// The widest value each driver's tempo field can carry. A PS1 period/tempo is 16-bit (0..65535; 0 is not a
// tempo and is rejected by the readers), and a SNES tempo operand is one byte (0..255; 0 means "no tempo"
// in the converters and is never written).
constexpr double kSixteenBitMax = 65535.0;
constexpr int kOperandMax = 255;

double maxTempoFor(config::AkaoVersion version) noexcept {
  using akseq::config::AkaoVersion;
  switch (version) {
    case AkaoVersion::V1_0:
    case AkaoVersion::V1_2:
    case AkaoVersion::V2:
      // The model's home format: 0xE8 u16 period through the player's own law (period / 214.998204).
      return kSixteenBitMax / codec::akao::kFf7TempoDivisor;
    case AkaoVersion::V3_0:
    case AkaoVersion::V3_1:
    case AkaoVersion::V3_2:
      // V3.x `FE 00` tempo through its own measured divisor (218.453333). ff8 and ff9 are the current
      // members of this family.
      return kSixteenBitMax / codec::akao::kV3TempoDivisor;
    case AkaoVersion::SnesV1:
      return codec::snes::ff4TempoToBpm(kOperandMax);
    case AkaoVersion::SnesV2:
      // Romancing SaGa's V2 shares the V1-V3 timer target ($24), so it shares the V1/V3 law. No V2 row is
      // `Current` in the registry today; this keeps the answer honest if one is ever added.
      return codec::snes::ff4TempoToBpm(kOperandMax);
    case AkaoVersion::SnesV3:
      return codec::snes::ff5BpmForTempoOperand(kOperandMax);
    case AkaoVersion::SnesV4:
      return codec::snes::ff6BpmForTempoOperand(kOperandMax);
    case AkaoVersion::Nes2A03:
      // FF1/2/3 are sources in this build (no NES writer is `Current`), and an imported NES song plays
      // through the FF7-shaped model; describe the model's own tempo field rather than inventing an NES
      // range.
      return kSixteenBitMax / codec::akao::kFf7TempoDivisor;
    case AkaoVersion::SonySeqVab:
    case AkaoVersion::ToseSntp:
    case AkaoVersion::SquareSmdWds:
    case AkaoVersion::NdsSdat:
    case AkaoVersion::N64Mml:
    case AkaoVersion::JAudio:
    case AkaoVersion::SquarePs2:
      // The PlayStation non-AKAO sources (docs/100-105), the Sony/TOSE rows, Xenogears' SMD/WDS
      // (docs/118), the Nintendo DS Nitro system (docs/120) and FFX's Square PS2 engine
      // (docs/122/123). Their imported songs are the FF7-shaped
      // model and their default output target is FF9, but the tempo FIELD this function is asked about
      // is the session's running driver's; a session running one of these source rows plays the model,
      // so the honest ceiling is the model's own 16-bit period (as for the 2A03 sources above). The DS
      // SSEQ tempo is its own u16 BPM operand (0xE1), which the import converts ONCE into the model's
      // 0xE8 period; the editor never edits the source operand, so the DS range does not belong here.
      return kSixteenBitMax / codec::akao::kFf7TempoDivisor;
    case AkaoVersion::NinSpcSpc700:
      // The N-SPC session plays the BRIDGED model (docs/132 section 4): its 0xE8 period is the
      // model's own law, so the editor's tempo ceiling is the model's, as for every other
      // non-AKAO session above.
    case AkaoVersion::SuzukiSnes:
      // SuzukiSnes sessions play the bridged model the same way (docs/134): the landed source
      // bytes are reinterpreted for the Player, and the editor's ceiling is the model's period.
    case AkaoVersion::LufiaSnes:
      // LufiaSnes sessions play the bridged model the same way (docs/179).
    case AkaoVersion::CapcomSnesV3:
      // Mega Man X2 sessions play the bridged model the same way (docs/237).
    case AkaoVersion::KonamiSnes:
      // Konami SNES V1-V6 sessions play the bridged model the same way (docs/252).
    case AkaoVersion::SnesMod:
      // SNESMOD sessions play the bridged model the same way (docs/254).
    case AkaoVersion::ImpulseTracker:
    case AkaoVersion::Genesis:
      // An Impulse Tracker session plays the imported model through the Player (docs/138): the editor
      // edits the model's 0xE8 period, so the ceiling is the model's own — not IT's u8 BPM field. The
      // IT WRITER's 32..255 BPM ceiling is a property of the export target and is enforced (and
      // reported) there, in `codec::it::writeItFile`'s timing law, not by the session's edit range.
    case AkaoVersion::Unknown:
      break;
  }
  return kSixteenBitMax / codec::akao::kFf7TempoDivisor;
}

}  // namespace

DriverTempoRange tempoRangeForVersion(config::AkaoVersion version) noexcept {
  DriverTempoRange range;
  range.minBpm = kEditorMinTempoBpm;
  range.maxBpm = maxTempoFor(version);
  // A law that yields no usable ceiling must not be shown as one; fall back to the model's home format.
  if (!(range.maxBpm > range.minBpm)) range.maxBpm = kSixteenBitMax / codec::akao::kFf7TempoDivisor;
  return range;
}

DriverTempoRange tempoRangeForDriver(const config::MusicSystemDriver& driver) noexcept {
  return tempoRangeForVersion(driver.akaoVersion);
}

}  // namespace akseq::edit
