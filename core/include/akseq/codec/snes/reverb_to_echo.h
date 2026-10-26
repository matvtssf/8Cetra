// Akao Sequencer — PlayStation reverb → the target SNES driver's hardcoded echo.
//
// THE USER'S REQUEST (2026-10-18), verbatim: "When converting FF7, 8 or 9 music to say, FF4 or 5 or 6
// output drivers, the reverb needs to convert to an equivalent echo setting. Each FF4/5/6 have hardcoded
// echo settings from what I remember, so just like there's a conversion from Echo to Reverb, so must
// there be a Reverb to Echo conversion (for each game)."
//
// THE TWO SIDES ARE DIFFERENT OBJECTS, and that is why this module exists. The PS1 side is ONE preset
// index (`Sequence::reverbType`, docs/31 §5) plus a 16-bit wet depth the sequence writes with `0xEA
// ReverbDepth` (full wet = 10240, `chip::kPsxReverbDepthFullWet`). The S-DSP side is a per-voice routing
// mask (`EON $4D`), a delay (`EDL $7D`, 16 ms units), a feedback (`EFB $0D`), an output volume
// (`EVOL $2C/$3C`) and an eight-tap FIR (`$0F..$7F`). Nothing on the PS1 side names any of the S-DSP
// registers, so the conversion is not an identity: it is the target game's OWN measured echo preset,
// with the song's PS1 reverb amount carried across as the wet volume and the song's per-channel reverb
// commands carried across as the EON mask.
//
// THE RULES, EACH WITH ITS EVIDENCE (the numbers are in `reverb_to_echo.cpp`, the reference is here):
//
//  1. ROUTING (EON). `Sequence::tracks[t]` carries the model's per-track echo commands, the PS1
//     `0xC2 ReverbOn` / `0xC3 ReverbOff` pair and the `0xEA ReverbDepth` cues the importers emit
//     (docs/77 §2: PS1's 0xC2/0xC3 is "reverb on/off, per channel"; FF7 count 1,278 + 6 in FF8's
//     census). The S-DSP's EON bit is a VOICE bit, and every AKAO SNES driver maps voice t to track t
//     exactly (docs/31 §3.3 and §4.1 measure this for FF4: the loader copies track t's pointer to
//     channel 2t and the channel loop derives voice (t << 4) | n), so the converted mask is
//     `bit t set` for every track t that carries a `0xC2` — or a `0xEA` depth greater than zero — at
//     ANY tick. It is a UNION over the song, not the state at one instant, because:
//       * the DSP's EON is one chip-global register and the song moves its bits mid-song
//         (docs/31 §3.4: the 0xEA/0xEB handlers set/clear one bit of the driver's bitmap, and the
//         per-frame mixer copies the bitmap into EON every frame);
//       * the export already treats the model this way: `SnesEchoState::routingMask` is what the
//         importer composes when it turns the source stream's per-track echo-on flags into 0xC2 cues
//         (`ff4/ff5/ff6_spc_encode.cpp`'s "the per-track send bits are a routing mask" rule).
//     A track with only `0xC3` is not routed by itself: it starts dry, and only an explicit on routes it.
//     A DRY SONG STAYS DRY: no `0xC2` and no `0xEA > 0` anywhere means `present = false`,
//     `enabled = false`, `volume = 0`, `routingMask = 0`, so a PS1 song that never used reverb cannot
//     acquire an echo merely because the user's snapshot happens to have one configured. Tracks 8..31
//     cannot have an EON bit (the S-DSP has eight voices, docs/77 §3.8); they are counted and named, not
//     routed.
//
//  2. VOLUME (EVOL). The model's reverb amount is the 16-bit `0xEA` depth on a 0..10240 full-wet scale
//     (the same scale `chip::psxReverbFromEchoDelay` maps an S-DSP EVOL onto for FF4's converter, and
//     the same one FF5's/FF6's converters use: `depth = operand * 10240 / 127`). The inverse is
//
//         EVOL = clamp(lround(depth * 127.0 / 10240.0), 0, 127)
//
//     — the exact inverse of the mapping the three converters already apply, from 10240 full wet down to
//     the S-DSP's seven-bit EVOL register. Across several `0xEA` cues the MAXIMUM depth is used: the
//     target's EVOL is one chip-global register while the PS1 song varies it per track, and the maximum
//     is the loudest the effect ever gets — the same union rule the EON mask above uses. A song with
//     `0xC2` events but no `0xEA` depth cue uses the target game's measured default EVOL (FF4 0x23,
//     FF5 0x19, FF6 0x19), because the model then says "echo is on" without saying how wet.
//
//  3. THE TARGET'S HARDCODED SETTINGS. The three games do not expose their echo as a knob per song:
//     their drivers fix the geometry and the soundtrack barely varies it, so the conversion uses the
//     measured house setting. Numbers and their measurements:
//
//       target | EDL      | EFB    | fallback EVOL | FIR                        | source
//       -------+----------+--------+---------------+----------------------------+--------------------------------
//       ff4    | 5 (80ms) | 0x46   | 0x23          | set 0, identity 7F 00 ...  | docs/31 §2.3, §5.1, §5.2
//       ff5    | 5 (80ms) | 0x64   | 0x19          | set 0, identity 7F 00 ...  | docs/44 §5.2.1
//       ff6    | 5 (80ms) | 0x64   | 0x19          | identity (static fallback) | docs/50 §9.2, §9.3
//
//     FF4: EDL 5 in 67/67 snapshots, EFB 0x46 in 61/67, EVOL 0x23 in 62/67, identity FIR in 65/67
//     (docs/31 §2.3 and §5.2). FF5: EDL 5 and ESA $D2 in every template, EFB 0x64 in 43/57 (the modal
//     configuration), EVOL 0x19 in 25/57, FIR set 0 in 56/56 (docs/44 §5.2.1). FF6: EDL 5 is constant
//     across every measured trace, EFB 0x64 is the modal template, EVOL 0x19 is the modal value
//     (docs/50 §9.2-§9.3). The output encoders state the same numbers in their own headers.
//
//  4. THE PS1 PRESET INDEX IS NOT A SNES SETTING. `Sequence::reverbType` is the PS1 room character (a
//     six-preset comb/all-pass network, docs/31 §5 and `psx_reverb.h`), while the S-DSP is a single
//     80 ms delay line with a feedback and an eight-tap filter. The conversion therefore REPORTS the
//     preset index (and that nothing was mapped from it) instead of inventing a setting. In particular
//     FF4's own four FIR coefficient sets at ARAM $1891 are song data — the soundtrack selects set 0
//     (identity) in 65/67 and set 1 in the two songs whose sequence carries `$D5 ...,1` (docs/31 §5.1)
//     — so they are NOT derivable from a PS1 preset index; `reverbToEcho` always writes set 0. FF5's
//     sets are byte-identical to FF4's and set 0 is selected in 56/56 (docs/44 §5.2.1). FF6 does not
//     have four fixed sets at all: its FIR is ANIMATED, 105..325 distinct tap vectors per song
//     (docs/50 §9.3), which no single PS1 preset can reproduce; a static identity filter is the honest
//     fallback and the diagnostics say so.
//
// DOC CONFLICTS, RECORDED (the decoder wins, as everywhere in this codec):
//   * FF4's `$D4` EchoVolume operand: docs/31 §5.1 and its measured Prelude (D4 operand 0x46 = 70,
//     EVOL register 0x23 = 35) read the driver as storing `dp $40 <- operand` and writing
//     `EVOL <- dp $40 >> 1`, i.e. a 0..255 operand halved to 0..127. The decoder
//     (`akao_snes_v1.cpp` case 0xD4 -> `chip::psxReverbFromEchoDelay(args[0], ...)`) treats the
//     operand as the 0..127 EVOL directly, and the encoder inverts that same reading. The inverse here
//     follows the DECODER (round-trip consistency with the model), not the document, and this note is
//     the record.
//   * FF5's `$F5` EchoVolume operand: docs/44 §5.2 and docs/77 §1 say the driver halves it
//     (`operand >> 1`), i.e. a 0..255 operand; the decoder (`akao_snes_v3_convert.cpp` case 0xF5) and
//     the encoder's `invertEchoVolume` treat it as a 0..127 EVOL. Again the decoder wins here.
//   * docs/87 §6.4(6)'s "echo trust rule" is about SNAPSHOT captures: a model whose `SnesEchoState` is
//     a real `.spc` capture is still exact and is not converted. This module is for the other case —
//     a PS1-sourced model, which by construction has `snesEcho.present == false` (`akao_seq.h`: the
//     field "is left `present = false` by every other source").
//
// WHAT THIS DOES NOT DO. It does not mutate the sequence, it does not write the S-DSP block (the three
// SPC encoders do that from the returned state), and it does not rewrite track events: the encoders
// already convert the model vocabulary `0xC2`/`0xC3`/`0xEA` into each driver's own stream commands
// (FF4 `$EA`/`$EB`/`$D4`, FF5 `$E2`/`$E3`/`$F5`, FF6 `$D4`/`$D5`/`$F2`). The returned state is the
// chip-global echo the file must START with, which is what a listener hears before the first in-stream
// command lands.
#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::snes {

// The output-driver ids this conversion knows. The strings are the same stable ids the driver registry
// and `exportSnesSpc` use ("ff4", "ff5", "ff6", docs/87 §2).
inline constexpr std::string_view kReverbToEchoFf4Id = "ff4";
inline constexpr std::string_view kReverbToEchoFf5Id = "ff5";
inline constexpr std::string_view kReverbToEchoFf6Id = "ff6";

// What the conversion measured and chose. Every field is a fact about this song and this target, so the
// export report, `psfinfo` and a test can print the decision instead of recomputing it.
struct ReverbToEchoReport {
  // True when the model carries at least one reverb event: any `0xC2 ReverbOn`, or any `0xEA
  // ReverbDepth` with a depth > 0. False is the dry case (`present = false`, `volume = 0`, mask 0).
  bool songUsedReverb = false;
  // How many tracks received an EON bit (bits are per track/voice, 0..7).
  int tracksRouted = 0;
  // The composed EON mask (bit t = track t), also carried in `echo.routingMask`.
  std::uint8_t routingMask = 0;
  // The largest `0xEA` depth seen, in the model's 0..10240 full-wet units (0 when the song has no
  // depth cue).
  int maxDepth = 0;
  // The EVOL written into the state, 0..127.
  int evol = 0;
  // True when `evol` came from `maxDepth`; false when the target's measured default EVOL was used
  // (the song routed echo but never said how wet).
  bool volumeFromDepth = false;
  // The PS1 preset index the model carries, REPORTED and not mapped (see rule 4 in this header).
  unsigned psxReverbType = 0;
  // The target id this result was produced for; empty when the id was not one of ff4/ff5/ff6.
  std::string targetDriverId;
  // The hardcoded preset that was written, as one human-readable sentence (docs citation included).
  std::string chosenPreset;
};

struct ReverbToEchoResult {
  // The S-DSP state the caller should write / play. `present` is true only when the song used reverb;
  // a dry song returns an absent, disabled, silent state so it cannot acquire an echo.
  akseq::codec::akao::SnesEchoState echo;
  ReverbToEchoReport report;
  // Untranslated diagnostic text, the project's convention for codec output (docs/84 §3): every
  // approximation and every doc conflict is named here, never only in a comment.
  std::vector<std::string> diagnostics;
};

// Convert the model's PS1 reverb into `targetDriverId`'s hardcoded S-DSP echo.
//
// `sequence` is read only (events, `reverbType`); it is not modified and `sequence.snesEcho` is not
// consulted for the conversion — if the model already CARRIES an S-DSP state (a real snapshot capture
// or a converter's measured defaults), this returns an absent state and a diagnostic saying that state
// is the authority, so a caller cannot accidentally overwrite a real capture with a conversion.
//
// `targetDriverId` must be "ff4", "ff5" or "ff6"; anything else returns `present = false` with a named
// diagnostic listing the ids this build knows. Pure and deterministic: same input, same output.
[[nodiscard]] ReverbToEchoResult reverbToEcho(const akseq::codec::akao::Sequence& sequence,
                                             std::string_view targetDriverId);

// THE MEASURED HOUSE ECHO, for a readout that only NAMES a song. The same per-target constants
// `reverbToEcho` bakes (the table in this header's own comment), exposed so a UI — the ROM song list's
// ECHO dossier row — states the driver's real geometry from the one place that measures it instead of a
// hardcoded sentence that drifts from the codec. `present` is false for a driver id with no measured
// setting (the known ids are ff4, ff5 and ff6).
struct SnesHouseEcho {
  bool present = false;
  int delay = 0;      // the raw EDL register (16 ms units: 5 is the 80 ms every measured game fixes)
  int feedback = 0;   // the raw EFB register (FF4 0x46, FF5/FF6 0x64)
  int volume = 0;     // the measured modal EVOL (FF4 0x23, FF5/FF6 0x19)
};
[[nodiscard]] SnesHouseEcho snesHouseEchoFor(std::string_view targetDriverId);

}  // namespace akseq::codec::snes
