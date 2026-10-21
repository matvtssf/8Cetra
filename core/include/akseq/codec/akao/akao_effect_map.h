// Akao Sequencer — the FF7-model -> target-driver EFFECT MAP (docs/83 Section 5).
//
// WHY THIS IS A MODULE AND NOT A BRANCH IN THE EXPORT PATH. The canonical song model is the FF7-shaped
// `Sequence` (docs/83 Section 1). An FF8 (VERSION_3_1) or FF9 (VERSION_3_2) output wants the same music
// in the V3.x vocabulary: most bytes mean the same thing, the tempo and tuning laws differ, and a few
// commands moved into the `0xFE` sub-opcode space. Putting that translation here means it can be tested
// event-by-event (`tests/akao_effect_map.cpp`) and reused by any output driver, instead of being an
// `if (target == ff8)` buried in the exporter.
//
// WHAT THE RESULT IS. `MappedSequence::sequence` is a `Sequence` whose events carry TARGET-vocabulary
// opcodes and operands. It is NOT a byte image, so its `Event::offset` fields are **event identities**,
// not byte offsets: `mapEffects` numbers every surviving event in track order, and a branch's
// destination (a source byte offset, or an image-less model's event index) is carried in
// `Event::target` as that identity. `encodeV3Song` resolves the identities into a concrete byte layout.
// The two `0xFE` commands whose operand does not fit the model's three-byte `Event::raw` are also split:
// `FE 00..03/15/16` keep their payload in `raw`; `FE 01/03` put their u16 target in `Event::target`, and
// `FE 06/07/08/09` put their destination in `Event::target` and only the condition/count byte in `raw`.
// `akao_v3_encode.h` states the writing convention per sub-opcode.
//
// THE REPORT IS PART OF THE CONTRACT (docs/83 Section 2.1): every class of event is counted so the export
// dialog can tell the user what a conversion could not carry. The rule the document gives is implemented
// literally: an event whose operands change is counted `converted`; one that only moves into the FE space
// with the same operands is `relocated`; a byte-identical event is `identity`; an event with no
// representation is `dropped` AND named with its count in `diagnostics`. `approximated` is reserved for
// effects that still make sound (an overlay voice folded onto its primary); none of the mapping rules in
// docs/83 Section 5 is in that class today, so it stays zero and the tests assert it.
//
// LONG WRITTEN SPANS ARE EXPANDED, NOT LOST (docs/71 Section 2). The V3.x explicit-length note/tie/rest
// forms carry one tick byte (1..256, where 0 means 256), so a model note, tie or rest whose written span
// is longer becomes a NOTE/REST byte plus a chain of explicit-length `0xFC` ties (`0xFD` rests) whose
// ticks sum to the span exactly. The FF9 importer's tie fold turns the chain back into ONE note of the
// whole written span; the map reports the expansion counts in `diagnostics` and the class is NOT in
// `dropped`. (This used to be a named drop class - "note with a duration over 256 ticks" - which was a
// mapping bug: the target can express the span, and the PSX conversions depend on it for held notes.)
//
// THE MODULATORS, PITCH SLIDE AND SLUR ARE IDENTITY BYTES ON VERSION_3_x, and the tests assert that
// `0xA4` pitch slide, `0xB4`/`0xB5`/`0xB6` vibrato, `0xB8`/`0xB9`/`0xBA` tremolo, `0xBC`/`0xBD`/`0xBE`
// pan LFO and `0xCC`/`0xCD` slur on/off travel with the same opcode and operands. Measured on the real
// V3_2 driver this round (docs/109; synthetic streams in documents whose pruned images still carry the
// handlers - the per-document pruning is why an unused command's handler can be a no-op in one image and
// real in another):
//   * `CC` arms a slur; a note started with the flag set is RETUNED into the next note at its end (a
//     PITCH write, no KEYOFF and no KEYON), instead of released and re-attacked. The flag persists
//     across notes, and a rest or `CD` clears it (`CD`'s boundary writes KEYOFF+KEYON again).
//   * `B4 delay,rate,shape` + `B5 depth` drive a pitch LFO at the ~240 Hz effects clock: one waveform
//     table entry per `rate` clocks (larger rate = slower), depth relative to the voice's own pitch, and
//     B4/B5 take effect mid-note (armed before a tie, the oscillation starts at the arming tick).
//   * `B8`/`B9` do the same for volume: a symmetric `1 +/- depth/128` swing of the note volume.
//   * `A4 len, semitones` glides the sounding pitch in equal register steps to
//     `base * 2^(semitones/12)` over about `len` sequencer ticks, one step per effects-clock update.
// `0xCD` used to be DROPPED here as a "V3.x no-op" (docs/64's FF8 handler table); the FF9 measurement
// shows that was wrong for V3_2, and dropping it made a converted slur persist for the rest of a track.
//
// WHAT CANNOT SURVIVE AT ALL (and is reported rather than hidden):
//   * `0xEC`/`0xED` drum mode: the V3.x drum kit is a structure outside the sequence and this encoder
//     writes no kit. Converted sources have their drums baked as programs, so the mode switch itself is
//     the only thing lost.
//   * `0xF4`..`0xF7` overlay voices and `0xF8`/`0xF9` alternate voices: V3.x has no such commands.
//   * `0xD0`/`0xD1` full-length-note mode: literals no-ops in the V3.x drivers (V3.x has no note cut for
//     them to suppress), so they are dropped and named.
//   * `0xE0`..`0xE7` (not in the FF7 vocabulary), `0xFA`..`0xFF` (unimplemented/undefined).
//
// Provenance: docs/83 Section 5 (the mapping table), docs/77 Section 2 (the byte-level matrix),
// docs/64 Section 4 (FF8's command table and handler semantics), docs/71 Section 3/4 (FF9's), docs/11
// Section 11.18.3 (the measured FF7 `0xD8` tuning unit) and `akao_ff8_import.cpp`'s `mapCommand`/`mapFe`
// (the INVERSE direction this module reverses).
#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::akao {

// What the map did, in the terms the export dialog shows. Same five counters as `driver::OutputReport`
// (that struct is the output contract; this one is the codec module's, so a driver copies it across).
struct EffectMapReport {
  int identity = 0;      // written with the same opcode and operands the model holds
  int relocated = 0;     // same effect, target-specific opcode or sub-op (E8 -> FE 00, EE -> FE 06, ...)
  int converted = 0;     // same effect, rescaled (tempo divisor, tuning law, explicit-length note form)
  int approximated = 0;  // representable but lossy; zero for this mapping's rules (asserted by the test)
  int dropped = 0;       // no representation in the target; every dropped class is named
  std::vector<std::string> diagnostics;

  [[nodiscard]] bool anyLoss() const noexcept { return dropped != 0 || approximated != 0; }
};

// `sequence` is the target-vocabulary model described in the file header; `report` is the tally.
struct MappedSequence {
  Sequence sequence;
  EffectMapReport report;
};

// THE TWO TEMPO LAWS (docs/77 Section 2: "Tempo is not one law").
//
//   FF7  `0xE8`   BPM = tempo / 214.998204
//   V3.x `FE 00`  BPM = tempo / 218.453333
//
// The constants are quoted to six decimals by the project's own documents, so the exact conversion is
// the integer ratio 218453333/214998204 of the measured pair. `rescaleTempoToV3` rounds to nearest;
// `rescaleTempoToFf7` is its inverse. The test asserts the result is within one LSB of the
// double-precision shim the importers use (`lround(t * 218.453333 / 214.998204)`), which is what makes
// "exact integer formula" a checked statement rather than a style preference.
inline constexpr double kFf7TempoDivisor = 214.998204;
inline constexpr double kV3TempoDivisor = 218.453333;
inline constexpr std::uint64_t kFf7TempoDivisorMicro = 214998204;  // 214.998204 * 1e6
inline constexpr std::uint64_t kV3TempoDivisorMicro = 218453333;   // 218.453333 * 1e6

[[nodiscard]] std::uint16_t rescaleTempoToV3(std::uint16_t ff7Tempo) noexcept;
[[nodiscard]] std::uint16_t rescaleTempoToFf7(std::uint16_t v3Tempo) noexcept;

// THE TWO TUNING LAWS (docs/83 Section 5's `D8`/`D9` row; the basis of each is stated below).
//
// FF7's `0xD8` is MEASURED (docs/11 Section 11.18.3): a signed byte spanning one octave, i.e. a pitch
// ratio of 2^(raw/128) — a `D8 60` moves 268.9 Hz to 370.6 Hz, ratio 1.378 against 2^(60/128) = 1.383.
// The V3.x tuning byte is a SIGNED PITCH MULTIPLIER (docs/64 Section 6.3: the handler recomputes
// `track+0x50` from the track's current pitch and the tuning value; docs/83 calls the pair "FF7's
// amount/128 multiplier vs V3.x signed pitch multiplier"). The unit conversion this module implements is
// therefore ratio-preserving: the FF7 ratio 2^(r/128) is expressed in the V3.x linear unit 1 + t/128.
//
// HONEST LIMIT: the centre of the V3.x law is INFERRED. docs/64 records the handler as
// `+0x50 = (+0x28 * tuning) >> 7` and does not pin what unity looks like, and the project's FF8 importer
// carries the raw byte across instead of converting it (docs/68 Section 6). The conversion is therefore
// counted `converted` and a diagnostic says the centre is inferred; the ratios it produces are bounded by
// the FF7 law's own ±1 octave, so the effect cannot invert in either direction.
[[nodiscard]] std::uint8_t tuningToV3(std::uint8_t ff7Raw) noexcept;
[[nodiscard]] std::uint8_t tuningToFf7(std::uint8_t v3Raw) noexcept;

// Translate `source` into the target driver's vocabulary.
//
// `targetVersion` must be V3_1 (FF8) or V3_2 (FF9); for anything else the source is copied and the
// report says so (no fake conversions). `bank`, when supplied, is only used to improve the diagnostics —
// it tells the drum-mode drop whether the source is a converted song (whose drums are baked programs) or
// a native FF7 model (whose kit would have to travel, and does not).
[[nodiscard]] MappedSequence mapEffects(const Sequence& source,
                                        config::AkaoVersion targetVersion,
                                        const play::AkaoBank* bank);

}  // namespace akseq::codec::akao
