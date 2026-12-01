// Akao Sequencer — Impulse Tracker (.it) samples and instruments -> the PlayStation bank + list model.
//
// =============================================================================
// WHAT THIS FILE IS, AND WHAT IT IS NOT
// =============================================================================
//
// `codec::it::Module` is the decoded SOURCE (samples already PCM, instruments already key-mapped, patterns
// already resolved through the file's own memory). This file is the TARGET half of the source side: it
// turns that Module into
//
//   1. `play::AkaoBank` — ENCODED sample bytes the existing Player can sound: one PSX-ADPCM articulation per
//      module sample, forwarded loops, correct C5 tuning, and octave-up copies for notes above the PSX pitch
//      register's 4x ceiling (docs/60's law, applied to a tracker source). The SAME bank also carries the
//      module's NATIVE PCM and its own loop points in `AkaoBank::sourcePcm`, which is what the IT software mixer
//      sounds: no 28-sample repeat-address grid, no loop-body repeat, no resample (docs/227). The two forms are
//      one build because they share the key map, the model and the resolver; they are different targets.
//   2. `config::InstrumentModel` — the Samples and Instruments tabs' data: one `Sample` per module sample,
//      one `Instrument` per module instrument, its 120-key map resolved to key-range regions (and, for a
//      key-mapped percussion kit, to per-key drum records);
//   3. the resolver the importer calls per pattern cell: `programFor(instrument, sample, writtenKey)` -> the
//      bank program to emit as `0xA1`, and `emittedKey(...)` -> the model key to write on the note.
//
// It is a PURE function of the Module (docs/83 §2): no file I/O, no UI, no globals. The parser is
// it_module.h, the mapping into the canonical Sequence is it_import.h, and the writer is it_write.h.
//
// =============================================================================
// THE KEY LAW (stated once; everything else follows)
// =============================================================================
//
//   * IT notes are 0..119 = C-0..B-9, and IT's C-5 is note 60.
//   * AKAO/the model is built around C5 = key 72 (`AkaoArticulation::unityKey` default 72, and every PSF
//     bank's C5-speed record). So
//
//         model key = IT note + 12            (note 60 = C-5 -> key 72)
//
//     and the model keys a module can name are 12..131. `kItNoteModelKeyOffset` is that 12.
//   * The PSX pitch register is `4096 * 2^((key - unityKey)/12)` and the SPU clamps it at 0x4000, so ONE
//     articulation can sound at most **+24 semitones above its unity key**. A note above that plays flat,
//     pinned at 4x — it does not go silent (docs/127's "some sound effects sound like their pitch is getting
//     clamped", docs/60 §1). The fix is the octave-copy law below.
//
// =============================================================================
// THE TRANSCODE LAW
// =============================================================================
//
// RATE. The PSX plays a sample at its recorded rate when the register is 0x1000 only for a row stored at
// 44.1 kHz; a row stored at `S` is retuned by `12*log2(S/44100)` semitones (`play::rateTuningShift`). IT
// gives every sample its own `c5Speed`, the rate at which it sounds at IT C-5. Two choices were possible
// and the measured corpus decides it:
//
//   * resample EVERY sample to 44.1 kHz (the FF4/FF5/FF6 builder's law) — one unity key (72) everywhere,
//     and the 4x ceiling then bites at key 96 (IT note 84), which is inside the corpus's normal range: 227
//     of 553 modules have notes above it; it also upsamples 8.3 kHz and 11 kHz wave data to 44.1 kHz,
//     costing bytes for no content;
//   * store each sample at its OWN rate, folded into `unityKey`/`fineTuneCents` exactly as the NDS builder
//     does (`nds_bank.cpp`, "the storage-rate fold"), so no resampling happens for the 8.3/11/16/22/32 kHz
//     majority, and every row keeps its natural bandwidth.
//
// The second is this build's default (`ItBankOptions::resampleTo44100 = false`), and it is not a cosmetic
// choice: an 8363 Hz sample stored at 8363 Hz lands at `unityKey` ~101, so its register ceiling is model key
// 125 (IT note 113) — nearly the whole tracker keyboard with NO copy at all. A 44.1 kHz sample lands at
// unityKey 72 and is the case that needs a copy. The rate is clamped into [kMinStorageRate, kMaxStorageRate]
// because the corpus contains malformed C5 speeds (the reference readers see 0, 256 Hz and 13 MHz alike);
// a clamped row is resampled and counted, never silently believed.
//
// LOOP. IT has a forward loop, an optional sustain loop, and ping-pong variants of both. The PSX voice has
// ONE forward loop (a repeat address that must be a 16-byte ADPCM block), so:
//
//   * a forward loop is forwarded exactly: its start is placed so the LOOP BODY keeps its duration (the
//     `nds_bank.cpp` law — rounding a loop start down instead would be wrong by the tail padding) and the
//     residual length error is folded into `fineTuneCents` (a looped wavetable's pitch IS its loop
//     duration);
//   * a short loop body is REPEATED up to `maxLoopRepeats` times before encoding so the 28-sample grid's
//     relative error shrinks (the same measured law; loops are periodic material, so a copy join is
//     seamless);
//   * a ping-pong loop is APPROXIMATED as a forward loop over the same region and counted — the SPU cannot
//     play backwards, and a forward loop is the same waveform with the return half missing rather than a
//     loop in the wrong place;
//   * the sustain loop cannot be represented at all: with both present the NORMAL loop wins (it is what
//     sounds after the key-off, and the importer bakes the held note's envelope as events), a sustain-only
//     sample uses its sustain loop as the voice's loop and says so. Both cases are counted and diagnosed.
//
// PITCH/LOOP ERROR. `AkaoArticulation::unityKey`/`fineTuneCents` are the only pitch knobs, so the rate fold
// (whole semitones -> unity key, remainder -> cents) and the loop-length residual (`-1200*log2(ideal/actual)`
// cents, the FF4 builder's `loopPitchCorrectionCents` law) are both folded in and REPORTED, per sample, in
// `ItSampleInfo`.
//
// STEREO. A PSX voice is mono; an IT stereo sample is mixed L/R to mono here and counted. The PSX ADPCM
// encode is `play::encodeSpuAdpcm`, whose measured round trip (`play::decodeSpuAdpcm`) is the SNR this file
// reports — there is no second encoder.
//
// =============================================================================
// THE OCTAVE-COPY LAW (the 4x register ceiling)
// =============================================================================
//
// A copy is the same sample DECIMATED time-wise by 2^k (content sits k octaves higher), encoded as its own
// articulation whose `unityKey` is the base's + 12k. At the same written key it asks for 1/2^k of the
// register, so it reaches 12k semitones higher while sounding at the SAME absolute pitch. The note key is
// NOT transposed — transposing it would corrupt every pitch slide, whose operands are relative semitones
// from the note's own key (docs/60 §2, the reason the NES fix reads that way). Which keys actually need a
// copy is measured from the MODULE's patterns (the cells that sound), not from the instrument map's
// theoretical 120-key reach: a module that never plays a sample above its ceiling gets no copy, which is
// what keeps the bank inside a 128-program space. A copy is recorded as
// `AkaoArticulation::octaveCopyOf`/`octaveShift`, and `programFor` routes every high key to it.
//
// PROGRAM SPACE. `0xA1`'s operand is 7-bit in this model (`kMaxPrograms = 128`; `player.cpp` stores the
// resolved program in a `uint8_t`, the FF7 articulation table is 128 records). Base samples therefore map to
// programs 0..N-1 in module-sample order and copies are appended after them; `programMap` is filled 1:1 so
// no `program % count` rule can land on the wrong sample. A module with more addressable samples than the
// program space allows is reported honestly (`ItBankStats::samplesWithoutProgram`) rather than truncated
// silently; the corpus's maximum is 94 samples in one module, so the 128-slot space is not the practical
// limit.
//
// =============================================================================
// THE ADSR SPLIT (what the importer bakes, and what the bank carries)
// =============================================================================
//
// IT's volume envelope is an arbitrary up-to-25-point curve, which no PSX ADSR register can express. The
// importer (it_import.cpp) bakes that curve into the sequence as per-tick level events; the bank still needs
// usable articulation ADSR fields, because a voice sounds its articulation envelope between those events and
// because a bank-only audition (no sequence) has nothing else to sound.
//
// This file therefore does BOTH, and names both:
//   * every BASE articulation gets `adsrFieldsFromVolumeEnvelope(...)`, a 4-segment approximation of the
//     volume envelope of the FIRST instrument that maps the sample (attack to the curve's peak, decay to its
//     first sustain level, a sustain HOLD, a release from the curve's post-sustain points). It is recorded
//     per articulation (`ItSampleInfo::adsrFields`) and per instrument (`ItInstrumentInfo::adsrFields`), so a
//     disagreement is visible;
//   * `ItBankResult::transparentAdsrFields` is the "no envelope" register (fast attack, full sustain, short
//     release) that the importer should re-state (`0xAD`..`0xB2`, as `nds_import.cpp`'s `emitTrackEnvelope`
//     does) whenever it bakes ABSOLUTE per-tick levels. Baked absolute levels multiply with the voice
//     envelope; using the derived curve AND the baked curve would square the shape. The intended split —
//     stated so the importer can rely on it, and recorded in docs/142 §4 — is: the derived ADSR is the
//     bank-only fallback, the importer re-states `transparentAdsrFields` before a note whose envelope it
//     bakes, so the baked events are the only envelope.
//
// A module in SAMPLE mode (header `useInstruments == false`) has no instrument envelopes at all; its
// articulations get the no-envelope ADSR (the same transparent register) and the model gets one derived
// melodic `Instrument` per sample, because that is the only honest instrument list such a module has.
//
// =============================================================================
// THE MODEL (the Samples and Instruments tabs)
// =============================================================================
//
// `config::InstrumentModel` is the editable documentation model (docs/12): a `Sample` names a thing that
// makes a sound, an `Instrument` names a thing the sequence selects and maps keys to samples. For IT:
//
//   * one `config::Sample` per module sample SLOT (including a slot with no PCM, which is still a row the
//     IT sample list shows; `id == -1` means it has no bank articulation);
//   * one `config::Instrument` per module instrument, `program` = its HOME program (the program of the
//     sample its C-5 written key maps to, else the first mapped key's), `regions` = runs of the 120-key
//     map with the same sample and the same transpose, keyed by WRITTEN key + 12 (the model's key space);
//   * `regions` cannot carry a transposition (the type has no such field), so the map's per-key transpose
//     lives in `ItInstrumentInfo::playedNote` — the authoritative record — and the sequence gets it through
//     `emittedKey()`. A region's `sample` is the `config::Sample::id` it plays;
//   * a DRUM-KIT-shaped instrument (a key-mapped set of samples whose played pitch does not follow the
//     written key — the tracker's percussion convention) is classified `InstrumentKind::Drum` and ALSO gets
//     `drumRecords`, whose `relUnityKey` is exactly that played pitch. That is the only model field that can
//     carry per-key tuning, and it is the same shape docs/12 §8 describes for FF7's kit;
//   * reverb is never set (IT has none; docs/138 §4.7) and no pan is invented: `reverb` stays -1 ("inherit")
//     on every region/record.
//
// =============================================================================
// VERIFICATION
// =============================================================================
//
// `tests/it_bank.cpp` builds banks from SYNTHESIZED Modules (sine/saw PCM, forward loops, ping-pong, 16-bit,
// stereo, keyboard maps, envelopes) so nothing here depends on the parser, then decodes the produced ADPCM
// back through the real decoder and asserts pitch/loop/region/program facts; its corpus section runs over
// `I:\music work` once `codec::it::readItFile` is implemented (it exits 3, CTest SKIP, when the drive is
// absent). `docs/142-it-bank.md` records the laws, the corpus numbers and the open items.

#ifndef AKSEQ_CODEC_IT_IT_BANK_H
#define AKSEQ_CODEC_IT_IT_BANK_H

#include "akseq/codec/it/it_module.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::it {

// -----------------------------------------------------------------------------------------------------------------
// THE KEY LAW, AS NAMED CONSTANTS (see the header comment)
// -----------------------------------------------------------------------------------------------------------------

// IT note n sounds at model key n + 12: IT's C-5 is note 60 and the model's C5 is key 72.
inline constexpr int kItNoteModelKeyOffset = 12;
// The model keys a pattern cell can name, inclusive (IT notes 0..119).
inline constexpr int kModelKeyMin = kNoteMin + kItNoteModelKeyOffset;  // 12
inline constexpr int kModelKeyMax = kNoteMax + kItNoteModelKeyOffset;  // 131
// The PSX pitch register's ceiling: 0x4000 = 4x unity = +24 semitones above the articulation's `unityKey`
// (`spu_pitch.h`; `AkaoBank::pitchFor` clamps at `kPitchMax - 1`).
inline constexpr int kPsxPitchCeilingSemitones = 24;
// The register's floor is 1, i.e. -72 semitones below unity; a key below `unityKey - 72` cannot be played
// quietly enough and pins there too. Reported, never invented away.
inline constexpr int kPsxPitchFloorSemitones = -72;
// `0xA1`'s operand is 7-bit in this model: `player.cpp` keeps the resolved program in a uint8_t and the FF7
// articulation table holds 128 records (`akao_bank.cpp`, `kProgramMapSize`).
inline constexpr int kMaxPrograms = 128;

// The storage-rate band this build trusts. The corpus contains 0 Hz and 13 MHz "C5 speeds" from malformed
// files; clamping and resampling is honest, believing them is not.
inline constexpr std::uint32_t kMinStorageRate = 8000;
inline constexpr std::uint32_t kMaxStorageRate = 44100;
// The SPU's own rate: the register's 0x1000 means 44100 Hz (`chip::spu::kSpuNativeRate`).
inline constexpr std::uint32_t kSpuRateHz = 44100;

// The model key an IT note sounds at. `note` is clamped into 0..119 (a pattern cell's note byte is the
// parser's job; this is the pure law, exported for the importer and the tests).
[[nodiscard]] constexpr int modelKeyForItNote(int note) noexcept {
  return (note < kNoteMin ? kNoteMin : (note > kNoteMax ? kNoteMax : note)) + kItNoteModelKeyOffset;
}
// The inverse, for a report that wants IT's own spelling back.
[[nodiscard]] constexpr int itNoteForModelKey(int key) noexcept {
  return key - kItNoteModelKeyOffset;
}

// -----------------------------------------------------------------------------------------------------------------
// OPTIONS
// -----------------------------------------------------------------------------------------------------------------
struct ItBankOptions {
  // Where the synthesized sample section is uploaded in SPU RAM. 0x2000 is the FF8/FF9 importers' choice and
  // the `psx_common` builders' base, so a hand-built bank and a PSX bank share one convention.
  std::uint32_t spuBase = 0x2000;
  // Resample EVERY sample to 44.1 kHz (the FF4/FF5/FF6 law) instead of storing each at its own C5 speed. Off
  // by default: the per-sample rate fold keeps the 8.3/11/16/22/32 kHz majority unresampled and puts their
  // register ceiling at model keys 102..126 instead of 96 (see the header comment).
  bool resampleTo44100 = false;
  // The measured storage-rate band. A c5Speed outside it is resampled to the nearest bound and reported.
  // (0 means "use kMinStorageRate/kMaxStorageRate"; the fields exist so a probe can narrow the band.)
  std::uint32_t minStorageRate = kMinStorageRate;
  std::uint32_t maxStorageRate = kMaxStorageRate;
  // The octave copies. `maxOctaveCopies` is the register-ceiling ladder's depth: 0 disables them entirely,
  // 4 covers even a 96 kHz sample's whole keyboard (the corpus's highest used note is IT 119 = model 131).
  bool buildOctaveCopies = true;
  int maxOctaveCopies = 4;
  // Choose the copies from the module's ACTUAL pattern usage (a copy exists only for a sample played above
  // its ceiling). False instead builds a copy for every sample whose theoretical 120-key reach exceeds its
  // ceiling — much larger, useful only for a test that wants the worst case.
  bool octaveCopiesFromPatternUsage = true;
  // A hard ceiling on the articulation count; it can never usefully exceed the 128-program space, and the
  // builder reports anything it had to refuse. (A probe can lower it to exercise the refusal path.)
  int maxArticulations = kMaxPrograms;
  // The loop-body repeat search's bounds: repeat a short loop's body up to this many times when the PSX
  // 28-sample grid would otherwise detune it; `minLoopRepeatCents` is the error below which no repeat is
  // spent (2 cents is the audible floor the NDS builder measured). The search widens its own bound (up to
  // 64 copies) while the encoded body stays under 16 K samples, so an exact grid alignment is spent bytes
  // rather than an audible detune; the option's value is the starting bound.
  int maxLoopRepeats = 8;
  double minLoopRepeatCents = 2.0;
  // A ping-pong loop is mirrored FORWARD (the loop body plus its reverse, which keeps the loop's duration —
  // and therefore its pitch — exact) when the body is this many frames or shorter; a longer loop is
  // approximated as a plain forward loop, because doubling a long body costs bytes for an effect a body
  // holding many periods does not need. 0 means "mirror every ping-pong loop regardless of size".
  int maxPingPongMirrorFrames = 8192;
  // A hard per-sample PCM bound, so a malformed file cannot exhaust memory. 4 M frames is far past the
  // corpus's 530,815-frame maximum.
  std::uint32_t maxSampleFrames = 4u * 1024u * 1024u;
  // Derive each articulation's ADSR from the instrument volume envelope (the header comment's split); false
  // leaves every articulation at the no-envelope register.
  bool deriveArticulationAdsr = true;
  // The SPU ARAM budget the report checks the encoded bytes against (the PS1 driver's 512 KiB). This build
  // does not drop samples to fit it — the user's requirement is that every sample is imported — it reports
  // the truth so a caller can decide.
  std::uint32_t aramBudget = 512u * 1024u;
};

// -----------------------------------------------------------------------------------------------------------------
// ONE SAMPLE'S MEASURED TRANSCODE FACTS (the report's row; also what a Sample-tab pane can show)
// -----------------------------------------------------------------------------------------------------------------
struct ItSampleInfo {
  // SOURCE IDENTITY.
  int sourceIndex = -1;    // 0-based index in Module::samples
  int sampleNumber = 0;    // 1-based number a pattern cell names it by in SAMPLE mode
  bool present = false;    // the sample header's own "sample associated" flag
  std::string name;        // the sample list's label (a fallback when the module left it empty)
  std::string filename;    // the 12-byte filename, informational

  // SOURCE SHAPE.
  bool hasPcm = false;          // decoded PCM arrived (present && length > 0)
  bool sixteenBit = false;
  bool stereo = false;
  bool stereoMixedDown = false;  // channels == 2: mixed to mono for the PSX voice
  bool compressed = false;
  int channels = 1;
  std::uint32_t c5Speed = 0;     // as the module declared it
  std::uint32_t lengthFrames = 0;
  bool looped = false;
  bool pingPong = false;             // a ping-pong loop, approximated forward (see the header comment)
  bool sustainLoop = false;
  bool sustainLoopDropped = false;   // both loops present: the PSX kept the normal one
  bool sustainLoopAsMainLoop = false;  // sustain-only: its sustain loop became the voice's loop
  std::uint32_t loopBeginFrames = 0;
  std::uint32_t loopEndFrames = 0;   // 0 = the sample's own end (the IT convention)

  // TRANSCODE.
  int program = -1;      // the bank program of the BASE articulation, -1 when it has none
  int articulation = -1; // the base articulation index (== program in this build, kept explicit)
  std::uint32_t sourceBytes = 0;   // decoded PCM handled: frames * channels * 2
  std::uint32_t encodedBytes = 0;  // PSX ADPCM bytes written for the base articulation
  int storedRateHz = 0;            // the rate the bytes are stored at (folded into unity key/cents)
  int unityKey = 72;
  int fineTuneCents = 0;           // rate remainder + loop-length residual
  int loopRepeats = 1;             // how many times a short loop body was extended onto the PSX grid
  int loopPitchCorrectionCents = 0;  // the grid's pitch consequence, cancelled in fineTuneCents
  double snrDb = 0.0;              // encoder round trip through the real decoder (100 = the silence convention)
  int octaveCopies = 0;            // copies appended for this sample
  int maxPlayedModelKey = -1;      // highest model key a pattern cell actually sounds on this sample
  std::array<std::uint8_t, 8> adsrFields{};  // the articulation's derived ADSR (see the split above)
  std::string error;               // non-empty when the sample could not be transcoded
};

// -----------------------------------------------------------------------------------------------------------------
// ONE INSTRUMENT'S MAP, AS THE MODEL AND THE IMPORTER SEE IT
// -----------------------------------------------------------------------------------------------------------------
struct ItInstrumentInfo {
  int sourceIndex = -1;      // 0-based index in Module::instruments
  int instrumentNumber = 0;  // 1-based number a pattern cell names
  bool present = false;
  std::string name;
  std::string filename;
  config::InstrumentKind kind = config::InstrumentKind::Melodic;
  int program = -1;          // the HOME program (the sample the C-5 written key maps to, else the first mapped)
  int mappedKeys = 0;        // written keys with a sample
  int distinctSamples = 0;   // distinct samples the map selects
  int drumLikeKeys = 0;      // written keys whose played note does not advance with the key (kit evidence)
  bool volumeEnvelope = false;
  bool panEnvelope = false;
  bool pitchEnvelope = false;
  std::array<std::uint8_t, 8> adsrFields{};       // the instrument's derived ADSR
  std::array<std::int16_t, kKeyboardKeys> playedNote{};    // IT note played per written key, -1 = none
  std::array<std::int16_t, kKeyboardKeys> sampleNumber{};  // 1-based sample per written key, 0 = none
};

// -----------------------------------------------------------------------------------------------------------------
// STATS — the tally the report and the corpus test quote (the `NdsImportStats` style)
// -----------------------------------------------------------------------------------------------------------------
struct ItBankStats {
  // THE MODULE.
  int moduleSamples = 0;      // sample slots the module declares
  int samplesWithPcm = 0;     // slots whose PCM decoded
  int samplesWithoutPcm = 0;  // slots with no PCM: still model rows, no articulation
  int samplesConverted = 0;   // base articulations actually encoded
  int samplesWithoutProgram = 0;  // encoded but past the 128-program space (reported, not hidden)
  int sampleEncodeFailures = 0;

  bool sampleMode = false;         // header `useInstruments == false`
  int instrumentSlots = 0;
  int instrumentsPresent = 0;
  int instrumentsMelodic = 0;
  int instrumentsDrum = 0;         // kit-shaped key maps (the evidence is in ItInstrumentInfo::drumLikeKeys)
  int sampleModeInstruments = 0;   // derived one-per-sample Instruments for a sample-mode module

  // THE BANK.
  int programs = 0;                // programs with an articulation (programMap entries)
  int articulations = 0;           // bank.articulations.size()
  int octaveCopies = 0;            // copy articulations appended
  int octaveCopiesRefused = 0;     // a copy was needed but the program space / option ceiling refused it
  int octaveCopySamples = 0;       // samples that got at least one copy

  // THE SAMPLE LAWS, COUNTED.
  int loopedSamples = 0;
  int pingPongSamples = 0;         // approximated forward
  int sustainLoopsDropped = 0;
  int sustainLoopsAsMainLoop = 0;
  int loopRepeatedSamples = 0;     // loop bodies extended for the 28-sample grid
  int resampledSamples = 0;        // PCM resampled to the storage rate
  int rateClampedSamples = 0;      // c5Speed outside the trusted band
  int stereoMixedDown = 0;
  int sixteenBitSamples = 0;
  int compressedSamples = 0;

  // THE PITCH LAWS, MEASURED OVER THE PATTERNS.
  int notesScanned = 0;            // pattern cells carrying a note that resolved to a sample
  int notesReroutedToCopy = 0;     // above the base ceiling, a copy covers them
  int notesAboveReach = 0;         // above even the highest copy: pinned at the 4x ceiling (flat)
  int notesBelowFloor = 0;         // below unityKey - 72: pinned at the register floor
  int maxModelKeyUsed = -1;

  // BYTES AND QUALITY.
  std::uint32_t sourceBytes = 0;        // decoded PCM in: frames * channels * 2
  std::uint32_t encodedBytes = 0;       // PSX ADPCM out (bank.samples.size())
  double worstSnrDb = 0.0;              // best/worst of the encoder round trips (100 = silence convention)
  double meanSnrDb = 0.0;
  int worstLoopCents = 0;               // largest |loop length correction| folded into fine tune
  std::uint64_t aramUsed = 0;           // spuBase + encodedBytes
  bool fitsAram = true;

  // THE ENVELOPES THE IMPORTER BAKES.
  int envelopesApproximated = 0;   // articulations whose ADSR came from a volume envelope
  int envelopeReleasesHeld = 0;    // envelopes that hold after the sustain point: a long release was chosen
  // THE TRACKER INSTRUMENT FACTS (docs/221): what reached `config::Instrument` for the Instruments tab and
  // the IT writer, counted so the report and the corpus test can quote them.
  int instrumentEnvelopes = 0;         // instruments whose 25-point envelopes were copied to the model
  int filterInstrumentDefaults = 0;    // instruments whose IFC/IFR set bit named an initial filter
  int filterEnvelopeInstruments = 0;   // instruments whose pitch envelope is a filter (cutoff) envelope
};

// -----------------------------------------------------------------------------------------------------------------
// ONE PROGRAM RANGE: what a copy covers, for the report and the tests
// -----------------------------------------------------------------------------------------------------------------
struct ItProgramRange {
  int articulation = -1;      // bank articulation index
  int program = -1;           // the program (== articulation here)
  int octaveShift = 0;        // 0 = the base sample, 1..k = a decimated copy
  int unityKey = 72;
  int coversFromModelKey = 0;    // the lowest model key this articulation is selected for
  int coversToModelKey = kModelKeyMax;  // the highest (its unity key + 24, capped at the model's range)
};

// -----------------------------------------------------------------------------------------------------------------
// THE RESULT
// -----------------------------------------------------------------------------------------------------------------
struct ItBankResult {
  play::AkaoBank bank;                 // every sample + copy, encoded; programMap 1:1
  config::InstrumentModel instrumentModel;  // the Samples and Instruments tabs
  // PARALLEL TO bank.articulations: the 0-based Module::samples index each articulation came from. A copy
  // carries its BASE's index (an articulation's provenance is the source sample, not a new sample).
  std::vector<int> programArtIds;

  std::vector<ItSampleInfo> samples;        // parallel to Module::samples
  std::vector<ItInstrumentInfo> instruments;  // parallel to Module::instruments

  // The "no envelope" ADSR the importer should re-state when it bakes absolute per-tick levels (the split
  // in the header comment). Also used as every articulation's ADSR in SAMPLE mode.
  std::array<std::uint8_t, 8> transparentAdsrFields{};

  ItBankStats stats;
  std::vector<std::string> diagnostics;
  std::string error;  // non-empty only when the build could not produce a bank at all

  [[nodiscard]] bool ok() const noexcept { return error.empty(); }

  // =============================================================================================================
  // THE RESOLVER THE IMPORTER CALLS
  // =============================================================================================================
  //
  // For one pattern cell: `instrument` is the 1-based IT instrument number the cell names (0 = no instrument,
  // i.e. sample mode or "reuse the previous instrument"), `sampleNumber` is the 1-based IT sample number (0 =
  // none), and `key` is the WRITTEN IT note 0..119. Both return -1 for "this cell maps to no sample; keep
  // whatever the track already has" — the importer writes an `0xA1` only when the answer changes.
  //
  // `programFor` returns the BANK PROGRAM to write as `0xA1`. It is the octave-copy-aware answer: a key above
  // its sample's 4x ceiling selects the copy (see the octave-copy law), and the highest copy is returned when
  // even that cannot cover the key (tallied in `stats.notesAboveReach`).
  //
  // `emittedKey` returns the MODEL KEY to write on the note: the IT keyboard map's played note + 12 (IT's own
  // transposition law), or the written key + 12 in sample mode. The octave copies NEVER transpose the key —
  // only the articulation changes — so a caller must write `emittedKey` (which is also `key + 12` for the
  // overwhelming majority of maps) and the program from `programFor`.
  [[nodiscard]] int programFor(int instrument, int sampleNumber, int key) const noexcept;
  [[nodiscard]] int emittedKey(int instrument, int sampleNumber, int key) const noexcept;

  // The base articulation and its copies for a sample, ascending by `octaveShift`. Empty for a sample with no
  // articulation. Exposed so a report (or a test) can state the ladder without re-deriving it.
  [[nodiscard]] std::vector<ItProgramRange> programRanges(int sampleIndex) const;

  // The program a module sample's BASE articulation has, -1 when it has none.
  [[nodiscard]] int programForSample(int sampleIndex) const noexcept;

  // The precomputed resolver tables. Public because they ARE the answer a report should inspect; a caller
  // normally uses `programFor`/`emittedKey` above.
  std::vector<std::array<std::int16_t, kKeyboardKeys>> programBySampleKey;      // [sample][written key]
  std::vector<std::array<std::int16_t, kKeyboardKeys>> programByInstrumentKey;  // [instrument][written key]
  // The played IT note per (instrument, written key), -1 = no sample; the model key is this + 12.
  std::vector<std::array<std::int16_t, kKeyboardKeys>> playedNoteByInstrumentKey;
  // The base/copy program ladder per sample (ascending `octaveShift`); empty for a sample with no
  // articulation. `programRanges()` is the accessor; this is the storage a report can walk directly.
  std::vector<std::vector<ItProgramRange>> articulationLadders;
};

// -----------------------------------------------------------------------------------------------------------------
// THE BUILD
// -----------------------------------------------------------------------------------------------------------------
//
// Pure: Module in, data out. Every sample slot with PCM becomes an articulation (the user's "all samples
// should be imported into the sample list"); every instrument becomes a `config::Instrument` with its 120-key
// map resolved (the user's "all instruments that use those samples and mapped should be shown in the
// instrument list"). A sample that cannot be encoded is counted, named in `diagnostics`, and left with
// `program == -1`; the rest of the bank is still built, because a 1990s corpus is full of slightly malformed
// files and the music must play.
[[nodiscard]] ItBankResult buildItBank(const Module& module, const ItBankOptions& options = {});

// -----------------------------------------------------------------------------------------------------------------
// THE ENVELOPE LAW (exported because the importer and the tests both need it)
// -----------------------------------------------------------------------------------------------------------------
//
// `adsrFieldsFromVolumeEnvelope` approximates an IT volume envelope with the PSX's four ADSR segments:
//
//   attack  = time from the curve's start to its first peak, scaled to full scale, nearest measured PSX rate
//             (`codec::nds::kPsxAttackRateMs`, the project's measured times for this chip);
//   decay   = time from that peak to the first sustain level, nearest measured decay field for that sustain
//             level (`kPsxDecayFieldMs`/`psxDecayMs`);
//   sustain = the value at the sustain point (or at the curve's end when it has no sustain loop) as a PSX
//             4-bit level, plus a HOLD (sustain rate 127 is the register's "never ticks" value);
//   release = time from the sustain point to the curve's zero (or its end) when the envelope has a release;
//             a curve that holds after its sustain point gets the slowest sensible release, and
//             `envelopeReleasesHeld` counts it.
//
// `tickSeconds` is one IT tick in seconds: IT's own law is tick = 2.5 / BPM (docs/138 §4.8), so
// `2.5 / module.header.initialTempo` is the module's initial tick. A tempo change later in the song is the
// importer's business (it bakes in ticks, where the tempo law does not enter).
//
// Both functions are pure and deterministic. A disabled/disordered envelope is handled: points are sorted by
// tick first, and a curve with fewer than two points has no segments (the no-envelope register is returned).
[[nodiscard]] std::array<std::uint8_t, 8> adsrFieldsFromVolumeEnvelope(const Envelope& envelope,
                                                                     double tickSeconds) noexcept;

// The no-envelope register: the fastest attack, a full-level HOLD, and the shortest release. It is what a
// tracker sample with no volume envelope actually does (attack instantly, hold, cut at key-off) and it is the
// register the importer should re-state when it bakes absolute levels.
[[nodiscard]] std::array<std::uint8_t, 8> noEnvelopeAdsrFields() noexcept;

// The 8 fields as English-friendly key=value text ("a=12 d=3 s=15 sa=127 r=4"), for diagnostics and docs.
[[nodiscard]] std::string adsrFieldsText(const std::array<std::uint8_t, 8>& fields);

// A deterministic, compact text rendering of a build: the counts, the per-class diagnostics, and the first
// few sample rows. Used by the corpus test's digest and the app's import report; never includes sample PCM.
[[nodiscard]] std::string toText(const ItBankResult& result);

}  // namespace akseq::codec::it

#endif  // AKSEQ_CODEC_IT_IT_BANK_H
