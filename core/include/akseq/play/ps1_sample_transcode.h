// Akao Sequencer -- PS1 -> SNES: the song's USED PlayStation samples, DECODED (PSX ADPCM), resampled to the
// S-DSP's 32 kHz and ENCODED AS BRR into the supplied target driver's own `.spc` snapshot.
//
// THE USER'S RULE THIS IMPLEMENTS, verbatim: "the only samples exported to SPC should be the ones used in the
// song and ONLY them ... The sequence should play back correctly." And the conversion statement it belongs
// to: an FF7 song converted to FF4 must play "with FF7 SAMPLES through the FF4 driver", so the exported
// `.spc` carries the FF7 sample set - not the target game's library. There is NO target-library fallback
// anywhere in this module: a sample it cannot source is a NAMED FAILURE with an empty result, because
// shipping the target game's samples under a "converted" file is the defect this module exists to prevent.
//
// WHY IT IS A DECODE/RE-ENCODE AND NOT A COPY (unlike the cross-SNES transplant). A PlayStation source has
// no BRR to copy: its samples are 16-byte PSX ADPCM blocks at 44.1 kHz and the S-DSP reads 9-byte BRR blocks
// at 32 kHz. `play::encodeBrr` is the one BRR encoder in this build (`akao_bank.h`); this module is the
// caller that supplies it with 32 kHz PCM from `decodeSpuAdpcm` + `resamplePcm`. There is no second encoder.
//
// WHAT THE EXPORTED FILE CONTAINS. The target base snapshot, byte for byte, EXCEPT:
//   * every USED source sample's encoded BRR payload, placed in the free ARAM the target's own dead song
//     bank occupied (the driver image, its tables, the resident boot samples, the song region and the echo
//     ring are never written);
//   * the S-DSP directory entries for those payloads, at the target driver's own addressable slot window
//     (FF4: 0x40..0x4F, 16 entries; FF5: 8..41; FF6: 8..47 - `snesTargetDirectoryWindow`), each written as
//     the S-DSP's two words `(start, loop) u16 LE` - the format this project's own model uses
//     (`akao_snes_v5_bank.h`: `kFf5DirEntryBytes = 4 // (start, loop) u16 LE`) and the one the cross-SNES
//     transplant writes. A DIR entry has NO pitch and NO flags word: the "natural rate" property is carried
//     by the ENCODED SAMPLE (written at the S-DSP's own 32000 Hz), so the driver's note tuning plays it at
//     its original pitch; both words are overwritten, so nothing of the replaced slot's sample is inherited;
//   * EVERY OTHER slot in that window zeroed, so no program the exported song does not name can still reach
//     the target game's own samples (or a half-overwritten one).
//
// THE PROGRAM MAP IS THE WHOLE POINT. The writer copies the model's program number into the driver's operand
// byte. This module returns `program` -> `operand` for every program the sequence sounds, and the operand is
// the TARGET DIRECTORY SLOT the sample was written at. The convention was resolved from the writers, not
// assumed:
//   * FF4 (`ff4_spc_encode.cpp` case 0xA1 and its "below 0x40 selects a resident boot sample ... supply
//     SpcExportOptions::programMap (model program -> 0x40 + sample-directory slot)" warning; the decoder's
//     `sampleIdFor` in `akao_snes_v1.cpp` reads `operand >= 0x40` as manifest slot `operand - 0x40`):
//     the written `$DB` operand IS the directory slot, so the map's values are 0x40..0x4F.
//   * FF5 (`ff5_spc_encode.cpp` case 0xA1 writes `$EA <program>`, where the V3 driver's operand is the sample
//     slot) and FF6 (`ff6_spc_encode.cpp` case 0xA1: "the operand IS the sample slot (FF6 writes it straight
//     into SRCN)" -> `$DC <program>`): the operand is the SRCN/directory slot, so the map's values are the
//     window's slot numbers (8..41 / 8..47).
// The diagnostics state which convention was used and the window it produced.
//
// WHAT IT DOES NOT DO. It never writes a driver, its tables, the zero page, the DSP registers (echo stays
// exactly as the base had it) or the base's song bytes; it does not touch the title or PC; it does not
// re-encode a sample twice or fall back to a target sample. The samples it writes are the source bank's own
// articulations, resolved through the SAME `programMap`/`articulationForProgram` the Player and the bake use.
#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::play {

// ONE USED SOURCE SAMPLE, AND WHERE ITS BRR COPY WENT. One entry per DISTINCT articulation the sounded
// programs resolve to (two programs that select the same articulation share one entry and one directory
// slot; `program` is the first such program in ascending order).
struct Ps1BrrSample {
  int program = 0;             // the first model program that resolved to this articulation
  int articulation = 0;        // the source bank articulation the PSX bytes were read from
  std::uint32_t psxBytes = 0;  // PSX ADPCM bytes decoded (16 per 28 samples)
  std::size_t pcmSamples = 0;  // decoded samples at the articulation's stored rate (44100 for a PSF bank)
  std::size_t brrBytes = 0;    // encoded BRR bytes written into the snapshot (9 per 16 samples)
  std::size_t targetAddress = 0;  // ARAM byte address of the payload
  std::size_t loopAddress = 0;    // ARAM byte address of the loop start (== targetAddress for a one-shot)
  int targetSlot = 0;             // the target S-DSP directory slot, and the operand the writer must emit
  bool looped = false;            // the source articulation records a loop start inside the sample
  bool loopFromImage = false;     // the loop came from the articulation record read out of the source image
  double snrDb = 0.0;             // encodeBrr's measured round trip through decodeBrr

  // ABSOLUTE PITCH. A sample written at the S-DSP's 32 kHz plays at the source recording's own pitch when
  // the target driver's pitch register is 4096, and the target driver's note law puts 4096 at ITS OWN
  // natural-rate key (measured for FF4: pitch register R(K) = 4096*2^((K-69)/12), i.e. Kref = 69 - see
  // the round record). The SOURCE bank's natural-rate key is per articulation, not fixed, so writing
  // every sample at 32 kHz would detune each instrument by (Kref - sourceNaturalKey) semitones. This
  // module therefore resamples a used sample by 2^((Kref - sourceNaturalKey)/12) so that its natural
  // rate is presented to the driver at Kref; `pitchShiftCents` is that shift and `encodedRateHz` is the
  // rate the BRR was written for (32000 when no shift was needed).
  int sourceUnityKey = 0;         // AkaoArticulation::unityKey of the source articulation
  int sourceFineTuneCents = 0;    // its fine tune; the natural-rate key is unityKey - fine/100
  double encodedRateHz = 32000.0; // the sample rate the resampler targeted (32000 = the old behaviour)
  int pitchShiftCents = 0;        // 1200*log2(encodedRateHz/32000): + means the sample was pitched UP
  // THE RESIDUAL THE TARGET'S 16-SAMPLE LOOP GRANULARITY LEAVES, absorbed by the target driver's
  // per-slot tuning byte. A looped tone's pitch is (rate / loop body length), and the S-DSP's repeat
  // address is a 16-sample BRR block, so the body can only be a multiple of 16 samples. The transcode
  // rounds the body to the nearest whole block and the remaining error is fed to the driver's tuning byte
  // (silence when the error is inside the byte's range). `tuningByte` 0x00 = the driver's unity scale.
  int tuningByte = 0;
  std::uint16_t tuningWord = 0;     // 16-bit LE AKAO SNES tuning word for V3/V4 (ff5/ff6/ct/rd)
  bool hasTuningWord = false;
  double loopBodySamples = 0.0;     // the loop body this sample was encoded with (16-sample blocks)
  double loopBodyIdealSamples = 0.0;  // the body the pitch correction asked for, before block rounding
  double loopPitchErrorCents = 0.0;   // 1200*log2(body/ideal); the tuning byte cancels this
};

struct Ps1TranscodeOptions {
  // "ff4", "ff5" or "ff6": the target driver whose snapshot and directory window are used.
  std::string_view targetDriverId;
  // The user's own unedited target `.spc` snapshot (the same bytes the writer is handed as its base).
  std::span<const std::uint8_t> targetBaseSpc;
  // The bank the BAKED sequence plays against: the source PS1 bank with the song's drum rows appended
  // (`play::buildSongDrumBank`), or the bake's own bank copy when the target bake produced one. Null is a
  // refusal, never a fallback.
  const AkaoBank* sourceBank = nullptr;
  // The sequence ALREADY BAKED for the target driver: its `0xA1` programs are what the writer will emit, so
  // they are the set this module must have samples for (drum hits appear here as program changes to the
  // bake's percussion rows).
  const codec::akao::Sequence* sequence = nullptr;
  // The caller's own program -> target slot entries. An entry that lands inside the target's addressable
  // window is honoured when the slot is free; every other used program is assigned by this module. Empty is
  // the ordinary case.
  std::map<int, int> programMap;
  // The most tracks the writer carries (the S-DSP's eight voices). Programs used only by tracks beyond this
  // are not transcoded, because they are not written either.
  int maxTracks = 8;
};

struct Ps1TranscodeResult {
  // The target base snapshot with the BRR payloads and directory entries written: exact `.spc` container
  // bytes, ready to hand to `codec::snes::exportSnesSpc` as its base. EMPTY on failure.
  std::vector<std::uint8_t> baseSpc;
  // The model program -> operand map the WRITER must use, merged with the caller's own entries. This is what
  // makes the written ProgramChange operands address the encoded copies.
  std::map<int, int> programMap;
  // TARGET SLOT -> TUNING BYTE for the driver's per-slot pitch scale. The FF4 bytes are ALSO WRITTEN into
  // `baseSpc`'s own `$FF00 + operand` table (the driver's ProgramChange handler reads them there), so the
  // writer needs no extra wiring to ship them; this map lets a caller inspect or override them. The
  // writer keeps a base byte it is not told to override. Empty for targets whose natural-rate key is not
  // established (FF5/FF6), where no absolute-pitch correction is applied yet.
  std::map<int, int> slotTuning;
  std::vector<Ps1BrrSample> samples;
  std::size_t bytesWritten = 0;  // total BRR payload bytes written
  std::size_t slotsAssigned = 0;
  std::size_t slotsZeroed = 0;   // window entries cleared so no target sample is reachable
  std::vector<std::string> diagnostics;
  // EMPTY on success. On failure the base snapshot is untouched and this says why: a used program whose
  // articulation has no source bytes, a song needing more distinct samples than the window holds, or a byte
  // budget the base's free ARAM cannot satisfy. No target-library fallback happens on any path.
  std::string error;
  [[nodiscard]] bool ok() const noexcept { return error.empty() && !baseSpc.empty(); }
};

// THE ONE ENTRY POINT. Reads the target base, resolves the baked sequence's used programs through the source
// bank, decodes/resamples/encodes each distinct articulation, places the BRR payloads in the target
// snapshot's free ARAM, writes the directory entries (and zeroes the window's other entries), and returns
// the edited base plus the program map the writer needs. NOTHING is written on failure.
[[nodiscard]] Ps1TranscodeResult transcodePs1SamplesToBrr(const Ps1TranscodeOptions& options);

}  // namespace akseq::play
