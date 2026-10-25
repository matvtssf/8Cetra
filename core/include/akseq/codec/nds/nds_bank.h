// Akao Sequencer — Nintendo DS "Nitro" sound: the SBNK instrument bank + SWAR/SWAV samples.
//
// WHAT THIS IS. A DS song's sound comes from an SBNK bank, whose instruments name waves that live in one
// or more SWAR wave archives. The DS has no sound RAM of its own: a voice streams a wave from main memory
// and the hardware resamples it. This project's Player, however, is the PlayStation SPU model (PSX ADPCM
// in SPU ARAM, 44.1 kHz), exactly like every other non-PSX input. So this module is the transcode half of
// the NDS import: it turns each instrument the song actually sounds into one `play::AkaoBank` articulation
// whose sample is PCM decoded from the DS format, resampled to 44.1 kHz, and encoded as PSX ADPCM — with
// the DS PSG instruments synthesised, because they have no wave data at all.
//
// THE SOURCE FORMAT — MEASURED, and NOT the shape the VGMTrans struct names suggest. The full byte-level
// evidence is `scratch/nds/research/bank/bank.md` (docs/121 §5 condenses it); every number below is from it
// and was verified over all 686 INFO bank records and 3,258 SWAV capsules of the three fixture sets:
//
//   SBNK:  ASCII "SBNK", then (after the common 0x38-byte header) u32 numInstruments @0x38 and
//          numInstruments 4-byte records from 0x3C: { u8 type, u16 offset @+1 } (offset relative to the
//          bank start, OR'd with the record's own index in the low bits for some types). Types measured:
//            0 single/sample   the data record names one SWAV (`{u16 swavIndex, u16 swar, ... note, ...}`,
//                              where the NOTE byte is the region's unity key)
//            1 drumset         the data record is a key-indexed kit; every kit entry resolves to another
//                              SBNK instrument record, and CT is the only set that uses drums (112)
//            2 key-split       the data record is a key-range list of instrument records; 177 of the 186
//                              songs use a key split and FF4's banks are ENTIRELY key-split
//            4 PSG tone        no wave: 8-step duty (`high = (N+1) * 12.5 %`, measured duties 12.5/37.5/
//                              50/62.5/75 %), synthesised
//            5 PSG noise       no wave: the DS 15-bit LFSR noise generator
//            (the type numbering is the reference implementation's; bank.md §3 tabulates every record.)
//
//   SWAR:  ASCII "SWAR", u32 numWaves @0x38, u32 wave offsets @0x3C (relative to the archive start).
//
//   SWAV:  a 0x0C-byte capsule header + 4*(PNT + LEN) bytes:
//            u8 waveType (0 PCM8, 1 PCM16, 2 IMA-ADPCM — THE FIXTURE SETS USE IMA ONLY: 1,148 / 1,087 /
//               1,023 waves, zero PCM), u8 loopFlag, u16 rateField, u16 time, u16 loopOffset,
//            u32 loopedLength (u32 @+8 is the LOOPED part's length — GBATEK's SOUNDxLEN — not a
//               "non-loop length"; the capsule is 0x0C + 4*(PNT+LEN))
//          THE PAYLOAD ORDER IS `[loop-offset words once][looped region repeated]`, and the loop start is
//          `8 * loopOffset - 7` samples into the data (the IMA ADPCM header word counts, so a one-shot
//          carries loopOffset 1 — every one-shot in the corpus does).
//          THE RATE: the hardware law is `R = 16,756,991 / timer` Hz (GBATEK SOUNDxTMR); the stored
//          rateField agrees with it to ~2.6 cents median (p95 4.5). Seven CT samples disagree by 2366
//          cents and are reported rather than silently believed.
//          IMA-ADPCM is the DS's 4-bit Nintendo IMA variant: a 4-byte block header (predictor + step
//          index) then 8 4-bit codes per 4-byte word; nocash's algorithm (the one VGMTrans ships) decodes
//          it and `bank.md` validated the decode over every capsule.
//
// THE PITCH LAW, AND IT IS THE ONE THE MODEL ALREADY USES. The region's NOTE byte is the key at which the
// wave plays at its recorded rate (it is NOT a fixed unity key 60 — measured 28/69/46 distinct values in
// CT/FF3/FF4). The model's Player plays `2^((key - unityKey)/12)` against 44100 Hz, so an articulation
// carries `unityKey = note + 12*log2(44100/R)` (the rate fold; `AkaoArticulation::storedRateHz` records
// which rate the fold was for) and the DS's `2^((key - note)/12)` law becomes the Player's own. A folded
// rate needs no resampling at all, which is also what keeps each song's bank inside the 512 KiB SPU ARAM
// budget: resampling every wave to 44.1 kHz makes 6 of the 186 fixture songs exceed it, native-rate
// storage makes all 186 fit (the biggest is FF3's `58 Ending Theme -2-`, 761,776 bytes resampled).
//
// THE LOOP, ON THE PSX GRID EXACTLY. A PSX repeat address is a 28-sample block and the SPU repeats between
// it and the sample's end, so an NDS loop transcodes two ways badly if the rate is kept: the block snap
// detunes the loop (the first law's folded residual: median ~0.8, max 43 cents), and because an IMA wave's
// sample count is 1 mod 8 the encoder's final-block ZERO PADDING is never empty - 3..27 zeros inside the
// loop, played on every wrap (the "falls off the value" defect the SNES round's loop_alignment.h records).
// The builder therefore SOLVES the storage rate per looped sample: R = sourceRate * 28k / (n*body) for
// integers k,n (n <= 8, the loop stored as n whole body copies), which puts the loop's LENGTH exactly on
// the block grid in exact source time (no pitch fold), keeps the tail material (the resampler pads with the
// loop's own continuation), and leaves only the loop START's sub-block phase - minimised over the k window,
// the same order of phase shift the block snap always cost. The solved rate stays within the band
// 0.70..1.40x of the target (native rate by default; a fold via `rateTuningShift` preserves pitch, and the
// corpus's median ~11k-sample bodies sit within half a percent of native). The ARAM downshift ladder
// re-solves the same law at each smaller target, so the grid is exact at every budget step.
//
// PSG SYNTHESIS (4 songs across the three sets need it: CT `224 Battle With Magus` noise, FF3 50/56/59
// tone+noise): a tone is a band-limited one-period pulse of `168` samples (six PSX blocks = 262.5 Hz at
// 44.1 kHz), looped, `unityKey 60`, `fineTuneCents -6`; noise is the 15-bit LFSR, one-shot (the loop
// policy is [U] and `bank.md` recommends one-shot).
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/nds/nds_sdat.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::nds {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// ONE (bank, program, key) the song actually sounds. The bank builder resolves what that means for the
// instrument type: a sample instrument -> its SWAV; a key-split -> the region containing `key`; a drumset
// -> the kit entry for `key`; PSG -> a synthesised waveform. The NDS importer sends the REAL note key of
// every note it sounds (one use per distinct (program, key) pair), so a melodic program arrives as many
// uses that all resolve to the same articulation and a drum kit arrives as one use per kit key. `key == -1`
// is accepted for a caller that already knows the instrument is key-independent; it is simply looked up as
// "any key". `bankRecordId` is the SDAT INFO/BNK record the sequence's record names.
struct NdsProgramUse {
  int bankRecordId = 0;
  int program = 0;
  int key = -1;
  int trackIndex = 0;  // provenance for the report
};

// ONE articulation the bank builder produced, with the source identity and the measured transcode facts.
struct NdsTranscodedSample {
  int bankRecordId = 0;
  int program = 0;
  int key = -1;               // -1 for a key-independent instrument
  // THE REGION'S OWN KEY RANGE, from the SBNK region the use resolved through. A key-split/drum
  // instrument's source map needs these to draw the key map (the instrument pane lists them as regions);
  // for the key-independent forms it is 0..127. `key` above is the PLAYED key, this is the answer range.
  int keyLow = 0;
  int keyHigh = 127;
  int modelProgram = 0;       // the articulation index this use became
  // THE WAVE FORMAT: 0 PCM8, 1 PCM16, 2 IMA-ADPCM, 4 PSG tone, 5 PSG noise, -1 = a silent placeholder row
  // (a drum/key-split key whose source region selects no sample: the DS plays nothing there, and an
  // articulation of 28 silent samples reproduces that rather than leaving the use unresolved).
  int sourceType = 0;
  // THE INSTRUMENT SHAPE the use resolved through: 0 sample, 1 drum-set, 2 key-split, 3 PSG. This is the
  // SBNK record's role (0x00/0x10/0x20-style types), not the wave format; callers use it to count drum
  // hits and key-split regions without re-parsing the bank.
  int sourceKind = 0;
  int waveArchiveId = -1;
  int waveIndex = -1;
  int sourceRateHz = 0;
  std::uint32_t sourceBytes = 0;
  std::size_t encodedBytes = 0;
  std::uint32_t pcmSamples = 0;
  bool looped = false;
  std::uint32_t sourceLoopSample = 0;
  int encodedRateHz = 44100;
  int unityKey = 60;
  int fineTuneCents = 0;
  int loopRepeats = 1;                 // whole loop-body copies stored (the exact-grid solver's n; 1 is common)
  int loopPitchCorrectionCents = 0;    // residual loop-length correction; 0 on the exact grid by construction
  int sourceSeamStep = 0;              // the SOURCE's own wrap step |pcm[loop] - pcm[end-1]| (the DS's own loop)
  int bodyMedianStep = 0;              // the source loop body's median sample-to-sample step (the yardstick)
  double snrDb = 0.0;                  // PSX encode round-trip SNR (100 = the project's silence convention)
  int psgDuty = -1;                    // PSG tone: the record's duty code (measured 0..7); -1 for other types
  std::string label;                   // "bank 0 program 12" / "drum 3 (key 38)" for the instrument pane
};

// One row the instrument pane / mapping modal lists (the FF8/FF9/PSX importers' row shape).
struct NdsInstrumentRow {
  int id = 0;
  int modelProgram = -1;
  int bankRecordId = 0;
  int program = 0;
  std::string label;
};

struct NdsBankBuild {
  play::AkaoBank bank;
  // PARALLEL TO THE `uses` SPAN handed to buildNdsBank: the articulation each use became (a model
  // program 0..127, because the sequence's `0xA1` operand is one byte; two uses that resolve to the same
  // instrument record may share one entry). -1 when a use could not be resolved.
  std::vector<int> modelProgram;
  // PARALLEL TO `uses` as well: the per-use transcode facts (source identity, rate, loop, SNR, label).
  std::vector<NdsTranscodedSample> samples;
  std::vector<NdsInstrumentRow> rows;

  int usesResolved = 0;
  int usesUnresolved = 0;
  int sampleInstruments = 0;
  int drumInstruments = 0;
  int keySplitInstruments = 0;
  int psgInstruments = 0;
  int loopedSamples = 0;
  int loopRepeatedSamples = 0;
  int samplesTranscoded = 0;
  std::uint32_t sourceSampleBytes = 0;
  std::uint32_t encodedSampleBytes = 0;
  int bankRecordsUsed = 0;
  int waveArchivesUsed = 0;
  double worstSnrDb = 0.0;
  int worstLoopCents = 0;
  bool fitsAram = true;  // encodedSampleBytes + spuBase <= NdsBankOptions::aramBudget
  std::vector<std::string> diagnostics;
  [[nodiscard]] bool ok() const noexcept { return usesUnresolved == 0; }
};

struct NdsBankOptions {
  // The SPU byte address the synthesised bank is uploaded to. 0x2000 is the FF8/FF9 importers' choice and
  // the `psx_common` builders' `kPsxBankSpuBase`; one fixed base is enough because the model is
  // self-contained.
  std::uint32_t spuBase = 0x2000;
  // Store each wave at its OWN rate (folded into unity key/fine tune) instead of resampling it to the
  // SPU's 44100 Hz. DEFAULT FALSE-TO-RESAMPLE, i.e. native-rate storage is the default, and the reason is
  // measured: resampling every used wave to 44.1 kHz pushes 6 of the 186 fixture songs' banks past the
  // 512 KiB SPU ARAM (FF3 58/05, FF4 121/221/220/124; the biggest is 761,776 bytes), while native-rate
  // storage fits all 186 and costs no resampling error — the DS's own rates are already 32 kHz and 44.2 kHz
  // in the overwhelming majority. Set true only for a caller that wants the uniform 44.1 kHz form.
  bool resampleTo44100 = false;
  // A hard bound on articulations, so a malformed file cannot exhaust memory. The three fixture sets need
  // at most 40 rows for one song (`bank.md` §4).
  int maxArticulations = 512;
  // A hard bound on a single source sample (the biggest wave in the three sets is far below this).
  std::uint32_t maxSampleBytes = 4u * 1024u * 1024u;
  // The SPU ARAM window a per-song bank must fit: `encodedSampleBytes + spuBase <= aramBudget`.
  std::uint32_t aramBudget = 512u * 1024u;
  // ENFORCE THE ARAM WINDOW (the default). When true the builder spends the song's encoded bytes within
  // `aramBudget - spuBase`: the remaining headroom after the flat (repeat=1) plan is allocated to
  // loop-body repeats in deterministic order (largest n=1 grid error first), and a song whose FLAT size
  // still does not fit is stored at a lower rate `f * R` (f = 3/4, 1/2, 3/8, 1/4) with the rate folded
  // into unity key/fine tune, so pitch is preserved and only bandwidth drops. With this on, every one of
  // the 186 fixture songs fits 512 KiB. A caller that wants the exact transcription - and accepts a
  // section the Player cannot upload - sets this false; `NdsBankBuild::fitsAram` then reports the truth.
  bool fitAram = true;
};

// Build the bank for exactly the uses the song needs. Every use gets one articulation (or one shared
// articulation when two uses resolve to the same source wave AND the same instrument record), so the
// model's `0xA1` program numbers address the transcoded samples explicitly and no modulo rule can land on
// the wrong sound (`AkaoBank::programMap` is filled 1:1).
//
// A use whose instrument type is not implemented is counted in `usesUnresolved`, named in `diagnostics`,
// and left with `modelProgram == -1`; the caller decides whether a song can play without it (the importer
// refuses a song whose every use is unresolved, and reports a partial bank otherwise).
[[nodiscard]] Result<NdsBankBuild> buildNdsBank(const Sdat& sdat,
                                               std::span<const NdsProgramUse> uses,
                                               const NdsBankOptions& options = {});

// THE BANK CENSUS, for the research document's tables and the corpus test: parse every bank and wave
// archive the archive references and count instrument types, wave types, loops and bytes. No transcode, no
// Player data — this is the "what is in these SDATs" number (docs/121 §5).
struct NdsBankCensus {
  int banks = 0;
  int waveArchives = 0;
  int instruments = 0;
  int sampleInstruments = 0;
  int noiseInstruments = 0;
  int drumInstruments = 0;
  int keySplitInstruments = 0;
  int psgToneInstruments = 0;
  int psgNoiseInstruments = 0;
  int otherInstruments = 0;
  int waves = 0;
  int pcm8Waves = 0;
  int pcm16Waves = 0;
  int imaWaves = 0;
  int loopedWaves = 0;
  int unreadableBanks = 0;
  std::uint32_t sampleBytes = 0;
  std::vector<std::string> diagnostics;
};

[[nodiscard]] Result<NdsBankCensus> censusNdsBanks(const Sdat& sdat);

// The DS PSG instrument's synthesised sample: a pulse wave at `duty` (0..3) for a tone, or the DS noise
// generator for a noise instrument, as 44100 Hz PCM at the note's base pitch. Exposed because the tests
// assert its shape (period, duty ratio, noise determinism) without going through a full import.
[[nodiscard]] std::vector<std::int16_t> synthesiseNdsPsgTone(int duty, double frequencyHz,
                                                             std::size_t samples);
[[nodiscard]] std::vector<std::int16_t> synthesiseNdsPsgNoise(int rateCode, std::size_t samples,
                                                              std::uint32_t seed);

}  // namespace akseq::codec::nds
