// Akao Sequencer — the BPM range the RUNNING output driver can actually encode.
//
// WHY THIS EXISTS. The Tempo tab drew the song's own tempo map and labelled its axis with the SONG's minimum
// and maximum; it never said what the DRIVER can express. The user, 2026-10-19: "We need to have the Tempo tab
// show the minimum tempo the driver can support, to the maximum tempo please." The two are different facts:
// a song may sit at 178 BPM while its driver's tempo field can name 20.0 to 304.8 BPM, and the CEILING is
// driver-specific because each family encodes tempo in its own units:
//
//   ff7   VERSION_1_0    0xE8 u16 period, BPM = period / 214.998204      -> up to 304.8165 BPM
//   ff8/9 VERSION_3_x    FE 00 u16 tempo, BPM = tempo / 218.453333       -> up to 299.9954 BPM
//   ff4   SNES V1        tempo operand byte, `ff4TempoToBpm`             -> up to 276.6927 BPM
//   ff5   SNES V3        tempo operand byte, `ff5BpmForTempoOperand`     -> up to 276.6927 BPM
//   ff6   SNES V4        tempo operand byte, `ff6BpmForTempoOperand`     -> up to 255.4087 BPM
//
// THE FLOOR IS 20 BPM FOR EVERY DRIVER, and that is deliberate rather than a format limit. The editor's
// `setTempo` refuses anything outside 20..400 ("outside the 20..400 the format can express", song_edit.cpp)
// and the Player's tempo-map walk refuses a tempo event below 20 or above 400 (player.cpp's plausibility
// guard). A tempo field CAN name smaller values (the 16-bit period reaches ~0.005 BPM), but this build will
// neither write nor play one, and reporting a fraction of a BPM as "supported" would be reporting the field
// width rather than the driver-in-use. The ceiling is where the different laws actually differ, so it is
// the number that answers the user's question.
//
// Kept in `edit` (not `config`): it depends on the codec's tempo laws, and config is included BY the codec.
// The Qt view pushes one of these ranges into the Tempo page from `runningDriver()`; `tests/tempo_range.cpp`
// pins every row against the law functions it summarizes.

#ifndef AKSEQ_EDIT_TEMPO_RANGE_H
#define AKSEQ_EDIT_TEMPO_RANGE_H

#include "akseq/config/driver.h"

namespace akseq::edit {

// The floor is the editor/player's 20 BPM musical floor. This is the same constant in both places above.
inline constexpr double kEditorMinTempoBpm = 20.0;

struct DriverTempoRange {
  double minBpm = kEditorMinTempoBpm;
  // The largest BPM the driver's own tempo field can name. Never below minBpm for a driver this build runs
  // (`tests/tempo_range.cpp` asserts it).
  double maxBpm = 120.0;
};

// The range for a resolved driver row. The running driver is what the Tempo tab must describe: a PlayStation
// session says 304.8, an FF6 target says 255.4, and that difference is the point of the display.
[[nodiscard]] DriverTempoRange tempoRangeForDriver(
    const akseq::config::MusicSystemDriver& driver) noexcept;

// The same, by AKAO version, so the test can pin each family without building registry rows. Non-current
// PS1 generations use the home format's law (214.998204); V3_0/V3_1/V3_2 use the V3.x law; the SNES rows use
// their own encoder law; NES has no writer in this build and falls back to the model's home format.
[[nodiscard]] DriverTempoRange tempoRangeForVersion(akseq::config::AkaoVersion version) noexcept;

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_TEMPO_RANGE_H
