// Akao Sequencer — the FF4 (AKAO SNES V1) SPC output encoder.
//
// STATUS: SKELETON ONLY. This file is owned by the FF4 encoder task (see the round brief); it builds and
// returns a clear refusal today so the tree stays green while the encoder is written.
//
// WHAT THIS ENCODER MUST DO (the design is in `snes_spc.h` and the round brief):
//
//   1. VALIDATE THE BASE: the caller's unedited `.spc` must be an FF4 snapshot — `loadSpc`, then
//      `probeFf5Spc(...).looksLikeFf4Header` (the shared probe reports FF4's eight in-range pointers at
//      ARAM $2000 as a separate fact; there is no FF4-specific probe yet).
//   2. KEEP THE DRIVER: the base's ARAM is copied wholesale; the driver image, tables, sample bank,
//      directory and zero page are the user's. This encoder replaces ONLY the song's bytes.
//   3. ENCODE THE FF7-SHAPED MODEL INTO V1 BYTECODE, inverting `akao_snes_v1.cpp` / the FF4 sections of
//      `akao_snes_v1.h` (docs/24 §2-§5, docs/27, docs/77 §5.4):
//        * notes: opcode = pitchIndex * 15 + durationIndex, pitch index 0..11 inside the current octave,
//          `$DA` octave absolute, `$E1`/`$E2` up/down; ties at index 13, rests at index 12;
//        * tempo: `$D2` TempoFade with a ZERO length sets the tempo (docs/77 §5.4), value from
//          `ff4TempoToBpm` inverted;
//        * THE FF4 BAKE (the user's point 2): FF4 has no ADSR command — its instruments carry fixed
//          ADSR1/2 and the envelope is GAIN plus the `$DC` software volume program (docs/27, docs/45).
//          An ADSR change in the model must be baked: `$DD` GainRelease for the release, and
//          attack/decay/sustain represented through the instrument/GAIN selection, with what cannot be
//          represented named in the diagnostics;
//        * slurs/legato do not exist in V1: an FF7 slur span must be re-articulated (or a tie used where
//          the span is contiguous) and the loss named (docs/77 §1 row "Slur / legato": FF4 "—");
//        * echo is per CHANNEL (`$EA`/`$EB`), `$D4` EchoVolume, `$D5` EchoFeedbackFIR (docs/31);
//        * volume fades `$F2`, pan fade `$F3` (pan exists as TWO bytes `$F3`: docs/77 lists `$F3` pan;
//          verify against the decoder before relying on it);
//        * loops `$E0`/`$F0`, loop break `$F5`, goto `$F4`, end `$F1`.
//   4. PLACE THE STREAM in ARAM at the song's own base address (the address the base's eight track
//      pointers at $2000 name), and rewrite those eight pointers. A stream that no longer fits in the
//      space the original song's region occupied is an error with the byte counts in the detail.
//   5. WRITE THE CONTAINER: title from `options.title`, DSP echo registers from the model's SNES echo
//      state when `options.writeEchoState`, PC/registers untouched (the base is a live snapshot).
//   6. ROUND-TRIP GATE: `decodeSpcToFf7(exported)` must reproduce the model's notes (track count, note
//      keys, ticks, durations) and tempo. Every dropped class must be counted in the report.
#include "akseq/codec/snes/snes_spc.h"

namespace akseq::codec::snes {

base::Result<SpcExportResult> exportFf4Spc(const codec::akao::Sequence& sequence,
                                           const SpcSnapshot& base,
                                           const SpcExportOptions& options) {
  (void)sequence;
  (void)base;
  (void)options;
  return {SpcExportResult{},
          base::Error{base::Code::UnsupportedValue,
                      "the FF4 SPC encoder is not implemented yet (skeleton in ff4_spc_encode.cpp)"}};
}

}  // namespace akseq::codec::snes
