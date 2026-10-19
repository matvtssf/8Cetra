// Akao Sequencer — the FF5 (AKAO SNES V3) SPC output encoder.
//
// STATUS: SKELETON ONLY. This file is owned by the FF5 encoder task (see the round brief); it builds and
// returns a clear refusal today so the tree stays green while the encoder is written.
//
// WHAT THIS ENCODER MUST DO (the design is in `snes_spc.h` and the round brief):
//
//   1. VALIDATE THE BASE: `loadSpc`, then `probeFf5Spc(...).isFf5` — the snapshot must carry this build's
//      V3 driver. The base is the user's unedited `.spc` and its bytes are copied wholesale.
//   2. ENCODE THE FF7-SHAPED MODEL INTO V3 BYTECODE, inverting `akao_snes_v3.cpp` and
//      `akao_snes_v3_convert.cpp` (docs/44 §3-§5, docs/58, docs/77 §5.5). The reusable tables already
//      exist and MUST be used rather than re-typed: `ff5DocumentedConvertNoteLengths()`,
//      `ff5SplitNoteLength`, `ff5BpmForTempoOperand`, `ff5PeriodForTempoOperand`,
//      `ff5ClassifyNoteOpcode`, `ff5SuppressesKeyOff`.
//        * notes: opcode = pitchIndex * 15 + durationIndex ($00-$B3), tie class $B4-$C2, rest $C3-$D1;
//          octave `$E4` absolute / `$E5`/`$E6` up/down; transpose `$E7`/`$E8`;
//        * ties ARE the FF5 slur mechanism (index-12 held note suppresses KOFF, docs/44 §4), so an FF7
//          slur span becomes a tie run where it can and is named where it cannot;
//        * volume `$D2`/`$D3`, pan LFO `$DB`/`$DC`, echo per track `$E2`/`$E3`, echo volume `$F5`,
//          feedback/FIR `$F7`, tempo `$F3`/`$F4`, ADSR `$EB`-`$EF`, vibrato `$D7`/`$D8`, tremolo
//          `$D9`/`$DA`, pitch slide `$D6` (one command PER NOTE, length+1 ticks — docs/58);
//        * there is NO pan command in FF5's note/command table for the model's `$AA`-class events; use
//          `noPanLine()` and count them (verify against the decoder before concluding);
//        * loops `$F0`/`$F1`, loop break `$F9`, goto `$FA`, end `$F2`.
//   3. PLACE THE STREAM at the snapshot's own song base (every FF5 snapshot in the set loads the song at
//      the same ARAM base — see `kFf5RomSongs[].aramBase`/docs/44 §2.4) and rewrite the eight zero-page
//      track pointers at `dp $0C + 2t` (`kFf5TrackPointerDp`). The per-song low region and zero page in
//      the base are the song's own and stay; a stream that no longer fits is an error naming the bytes.
//   4. WRITE THE CONTAINER: title from `options.title`, DSP echo registers from the model's SNES echo
//      state when `options.writeEchoState` (EON $4D, EVOL $2C/$3C, EDL $7D, EFB $0D, ESA/FLG as the base
//      has them), PC/registers untouched.
//   5. ROUND-TRIP GATE: `decodeFf5SpcToFf7(exported)` must reproduce the model's notes and tempo, and
//      the exported snapshot must still `probeFf5Spc` as FF5. Every dropped class is counted and named.
#include "akseq/codec/snes/snes_spc.h"

namespace akseq::codec::snes {

base::Result<SpcExportResult> exportFf5Spc(const codec::akao::Sequence& sequence,
                                           const SpcSnapshot& base,
                                           const SpcExportOptions& options) {
  (void)sequence;
  (void)base;
  (void)options;
  return {SpcExportResult{},
          base::Error{base::Code::UnsupportedValue,
                      "the FF5 SPC encoder is not implemented yet (skeleton in ff5_spc_encode.cpp)"}};
}

}  // namespace akseq::codec::snes
