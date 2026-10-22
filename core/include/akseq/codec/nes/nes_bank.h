// NES (2A03) sample-bank synthesis — docs/40 Phase 2, the BPS tactics T1/T2/T4/T8/T9/T10.
//
// THE PROBLEM THIS SOLVES. A NES "instrument" is not a sample: it is a duty/ctrl byte plus two
// envelope references (docs/37 §3 for FF2, docs/38 §4 for FF3), and there are no samples anywhere
// in the three ROMs. The conversion target, however, is a sample-based engine — BRR on the SNES,
// SPU ADPCM on the PSX — so the import has to *make* the samples. docs/39 §3.1 fixes the set:
// four pulse duties, one triangle, a noise placeholder, and one synthesized kick.
//
// EVERY SAMPLE HERE IS GENERATED, NOT RECORDED (project decision, docs/40 Phase 0 item 4). The
// pulse and triangle come from the APU's own step sequences and frequency laws (docs/35 §1.2-1.3);
// the kick is the docs/39 §5 recipe — the `$4011` direct-DAC pulse of §38 §3 pushed through the
// APU mixer's TND formula and the console's three output filters — because it is the one sound
// with no waveform law behind it.
//
// WHAT THE NUMBERS ARE FOR. A generated cycle is an integer number of samples, so its realizable
// pitch `sampleRate / samples` is not exactly the NES period law's frequency. That residual is
// *measured*, not hidden: it is reported as `fineTuneCents` (the correction to add to the voice's
// pitch) and `nesSampleTuningCents` is the law the Phase-4 tuning gate asserts against. The same
// split lets the bank carry a single reference cycle per duty while a sequence may still override
// the pitch per note.

#pragma once

#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"
// `NesHighPrograms`: the sequence-side contract for the octave copies this bank builds. The direction is
// deliberately bank -> codec (the codec header does not know what a bank is), so the producer of the
// copies owns the numbers and the consumer only reads them.
#include "akseq/codec/nes/nes_to_akao.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::nes {

// The NTSC 2A03's CPU clock, which is the APU's own time base (docs/35 §1.1).
inline constexpr double kNesCpuHz = 1789772.7272727273;

// docs/39 §5.1's one calibration knob: the width of the `$4011` DAC pulse. The two writes happen in
// the same video frame (docs/38 §3), so the physical bound is one frame (<= 16.6 ms), and the
// documented realistic range is 0.3-1.5 ms; the recipe ships the default at ~0.8 ms.
// THE WIDTH IS MEASURED, NOT CHOSEN. docs/39 5.1 called this "the one calibration knob" and shipped
// ~0.8 ms; the game's own `$4011` stream says otherwise. From the full APU register trace of FF3 song 42
// (Battle 2, 1661 s emulated, 8,840 DAC writes): EVERY hit is exactly TWO writes - level 127 then 0 - and
// the gap between them is the pulse width. Measured over 4,420 hits: median 1.42 ms, range 0.73-2.10 ms,
// peak 127/127 on every one. There is NO decay, NO pitch sweep and NO body in the data: the kick is one
// full-scale rectangle, and that rectangle's edges ARE the click the user hears.
//   scratch/nes/analyze_kick.py reproduces the measurement from scratch/nes/ff3_battle2_song.jsonl.
inline constexpr double kNesKickWidthMs = 1.5;

// docs/39 §5.2's mixer weights: the TND formula's denominator terms, in the APU's own units.
inline constexpr double kNesTriMixerWeight = 8227.0;
inline constexpr double kNesNoiseMixerWeight = 12241.0;
inline constexpr double kNesDmcMixerWeight = 22638.0;

// docs/39 §5.3's output filter chain, in Hz, applied in this order.
inline constexpr double kNesHighPass1Hz = 90.0;
inline constexpr double kNesHighPass2Hz = 440.0;
inline constexpr double kNesLowPassHz = 14000.0;

// The 2A03's four pulse duties (docs/35 §1.2). FF3 uses three of them (`$F5-$F7`); the 75% one
// exists on the chip and in FF1/FF2's control bytes, so the bank carries all four.
enum class NesPulseDuty { Duty12, Duty25, Duty50, Duty75 };

// The voices the bank builder knows how to generate (docs/39 §3.1, docs/40 Phase 2).
enum class NesVoiceKind {
  Pulse12,
  Pulse25,
  Pulse50,
  Pulse75,
  Triangle,
  NoisePlaceholder,
  NoiseCode,          // one 2A03 code, white tap (bit0 XOR bit1): `period` is the code (0..15)
  NoiseCodePeriodic,  // and the periodic tap (bit0 XOR bit6, 93 steps)
  Kick
};

// One generated voice: the PCM, the tuning it needs, and the laws that produced it.
struct NesBankSample {
  std::string name;
  std::vector<std::int16_t> pcm;
  double sampleRate = 44100.0;
  int unityKey = 69;         // the key at which the cycle's own pitch is the intended one
  int fineTuneCents = 0;     // the correction to add so the cycle sounds at `hz`
  bool looped = false;       // a waveform loops; the kick one-shot does not
  std::int64_t loopStartSample = -1;
  int period = 0;            // the NES period the cycle was generated at (0 for the kick)
  double hz = 0.0;           // the frequency that period (or the placeholder) asks for
};

// The APU's eight-step duty sequences, as the chip's own tables hold them. Step values are 0/1 and
// the number of HIGH steps is 1/2/4/6 for 12.5/25/50/75%.
[[nodiscard]] std::array<std::uint8_t, 8> nesDutySteps(NesPulseDuty duty) noexcept;

// The triangle's 32-step ramp: 15 down to 0, then 0 up to 15 (docs/35 §1.2).
[[nodiscard]] std::array<int, 32> nesTriangleSteps() noexcept;

// The pulse frequency law (docs/35 §1.3): f = fCPU / (16 * (period + 1)) — the 16 is the eight
// duty steps at two CPU clocks each, so the same law holds for every duty.
[[nodiscard]] double nesPulseHz(int period) noexcept;

// The triangle law (docs/35 §1.3): f = fCPU / (32 * (period + 1)); one clock per ramp step.
[[nodiscard]] double nesTriangleHz(int period) noexcept;

// ---------------------------------------------------------------------------
// THE PITCH ENVELOPE'S CENTS, for the AKAO depth operand.
//
// FF2's `$F6` and FF3's `$F5-$F7` third operand are the same mechanism: a run of (hold frames,
// signed period offset) pairs added to the channel's LOW PERIOD BYTE every frame. AKAO's vibrato
// instead carries a RELATIVE-CENTS depth, and the conversion is per-note because an absolute period
// offset is worth different cents at different pitches — 6.8 cents at period $FEx, 3.4 an octave up.
// The decoded shape itself travels in the model (`VibratoShape`, akai_seq.h).
// ---------------------------------------------------------------------------

// THE DEPTH OPERAND FOR A NOTE, and why it is per-note.
//
// AKAO's `0xB5` depth is a RANGE IN CENTS: the player produces `65.1 * (depth & 0x7F) / 128` cents
// peak-to-peak (player.cpp:1419-1428, measured at ~1.0175 cents p-p per depth unit on the SPU), so
// the operand is cents/1.0175 rounded.
//
// The NES offset is a PERIOD ABSOLUTE, so its cents value is `1200 * log2(p / (p + offset))` — the SAME
// period offset is worth about 6.8 cents at period $FEx and 3.4 cents an octave up. A single `0xB5`
// for a whole song therefore cannot be right: it is right for one note and wrong by an octave's worth
// of error for another. This function computes the operand from the note's OWN period.
//
// `key` is the MIDI key the converted sequence plays (so the period follows the same 12-TET the
// target's own pitch register does — `nesPitchPeriodForNote`), and `amplitude` is the envelope's
// period-unit swing. The result is clamped to 1..127: 0 would be an inaudible vibrato, which is not
// what the source asked for.
[[nodiscard]] int nesPitchDepthForNote(int key, int amplitude) noexcept;

// The 2A03 period the target's pitch for `key` corresponds to, for the depth law above. Derived from
// `nesPulseHz` inverted at A4 = 440 Hz, so it is the same law the bank's generated cycles use.
[[nodiscard]] double nesPitchPeriodForNote(int key) noexcept;

// The cents a one-period-unit swing is worth at `period` (positive = the note goes flat).
[[nodiscard]] double nesPitchUnitCents(double period) noexcept;

// docs/39 §5.2's mixer, evaluated for one DMC level with the other channels silent:
// tnd = 159.79 / (22638/dmc + 100). It is public because the kick gate asserts the *model* (a
// recorded reference does not exist by decision): level 127 must land on the documented ~0.574,
// and level 0 must be silence.
[[nodiscard]] double nesMixerTndLevel(int dmcLevel) noexcept;

// The frequency a generated sample actually plays at, which is `sampleRate / samples`: the honest
// number behind the tuning fields, and the one the gate compares against the period law.
[[nodiscard]] double nesSampleHz(const NesBankSample& sample) noexcept;

// The uncorrected tuning error, in cents, of playing `sample` at `playKey`: positive = it plays
// flat. At `sample.unityKey` this is the residual of the cycle-length quantisation, and the sample
// carries its own correction for it, so `nesSampleTuningCents(sample, sample.unityKey)` equals
// `sample.fineTuneCents` to within the field's rounding (half a cent).
[[nodiscard]] double nesSampleTuningCents(const NesBankSample& sample, int playKey) noexcept;

// One full cycle of a pulse at `period`, mean-zero (the console's output high-passes remove the
// duty's DC, so a 12.5% cycle is a short tall pulse over a shallow negative floor, exactly as the
// hardware's filtered output looks). `amplitude` is the peak of the *filtered* shape.
[[nodiscard]] NesBankSample synthesizeNesPulse(NesPulseDuty duty, int period, double sampleRate,
                                               int unityKey = 69, int amplitude = 12000);

// One full triangle cycle at `period`.
[[nodiscard]] NesBankSample synthesizeNesTriangle(int period, double sampleRate, int unityKey = 69,
                                                  int amplitude = 12000);

// The kick, per docs/39 §5: a 0 -> 127 -> 0 DAC pulse of width `widthMs`, through the TND mixer
// formula, then the 90 Hz and 440 Hz high-passes and the 14 kHz low-pass. One-shot; the tail after
// the pulse is kept so the filters' decay is part of the sample.
//
// `unityKey` IS NOT OPTIONAL IN PRACTICE, whatever the default says: a drum has no pitch of its own, so
// the key that plays it at its own rate is whatever key the sequence sends. The FF3 kick's notes land on
// `kDrumKey` (24, nes_to_akao.cpp), so the bank must declare 24 or the sample is resampled by
// 2^((24 - 69)/12) = 0.07 - a 28 ms drum stretched to 400 ms, which is the user's "very very weak".
[[nodiscard]] NesBankSample synthesizeNesKick(double sampleRate, double widthMs = kNesKickWidthMs,
                                              int amplitude = 32000, int unityKey = 69);

// A NOISE VOICE FOR ONE 2A03 PERIOD CODE, played back as PCM instead of through the SPU's own generator.
//
// The generator's sixteen rates are an octave apart while the 2A03's periods are not, so the shared clock
// leaves up to ~420 cents of error and cannot reach the two brightest codes at all (see `spuNoiseClockFor`
// and `spuNoiseErrorCents` in nes_to_akao.h for the measured table). A sample whose LFSR is clocked at the
// code's own rate, played at step 1.0, reproduces it exactly. `periodic` selects the 93-step tap
// (bit0 XOR bit6) instead of the 32767-step white tap (bit0 XOR bit1).
[[nodiscard]] NesBankSample synthesizeNesNoiseCode(int periodCode, double sampleRate, int unityKey = 69,
                                                   int amplitude = 12000, bool periodic = false);

// The noise placeholder of docs/40 Phase 2: `every noise instrument imports as a placeholder
// program (an SFX sample or a sine — the sample is never meant to sound) plus a noise flag in the
// sequence`. This is that sine, one cycle so it can be looped cheaply.
[[nodiscard]] NesBankSample synthesizeNesNoisePlaceholder(double sampleRate, double hz = 1000.0,
                                                          int unityKey = 69, int amplitude = 12000);

// Generate one voice from the kind the importer's instrument table names.
[[nodiscard]] NesBankSample synthesizeNesVoice(NesVoiceKind kind, int period, double sampleRate,
                                               int unityKey = 69, int amplitude = 12000);



// What the bank builder is asked for: the voices a song's instrument set needs.
struct NesBankVoiceSpec {
  NesVoiceKind kind = NesVoiceKind::Pulse50;
  std::string name;      // empty = the generator's own name
  int period = 0;        // the reference period the cycle is generated at
  int unityKey = 69;     // the key that reference period is, in the imported sequence
  // THE VOICE'S OWN ADSR, when the source has one. A NES channel's volume comes from the driver's
  // stepped envelope, and the PSX has no per-call volume API - so an envelope the driver plays by
  // stepping a register has to become the articulation's ADSR (`adsrForFf3Envelope` fits it to the
  // driver's curve). The default is the neutral full-sustain envelope with an instant release, which
  // is what a channel with no envelope of its own must keep: the sequence's `Volume` events then do
  // the shaping, exactly as before.
  std::array<std::uint8_t, 8> adsrFields = {0, 15, 15, 127, 0, 1, 1, 4};
  // =========================================================================
  // A HIGHER-ROOTED COPY OF THIS VOICE, FOR A ONE-SAMPLE DRIVER (docs/60)
  // =========================================================================
  //
  // 0 = the voice's own sample. 1/2 = the SAME waveform generated one/two octaves above it: the PCM is
  // decimated to 1/2^k of its samples (so its content really is that much higher), `unityKey` moves up
  // by 12 per octave, and the tuning is re-measured against the doubled frequency. That last part is
  // what makes the copy EXACTLY 2^k x the base: a note crossing the boundary changes articulation but
  // not pitch, which a test pins (§docs/60 §4).
  int octaveCopy = 0;
  // THE PROGRAM NUMBER THAT SELECTS THIS ENTRY, for an entry the kind contract does not give a number
  // of its own. -1 = the ordinary `voiceKind * 16 + instrument` slots. The octave copies use it, because
  // the 7-bit program field is full (`nesProgramNumber(NoisePeriodic, 15) == 127`); `nesHighProgramNumber`
  // is the one place their numbers are defined.
  int program = -1;
};

// One voice as it lands in the bank: the docs/12 shape (spuStart/spuLoop/unityKey/fineTuneCents),
// with the encoded bytes kept so a caller can upload them without re-encoding.
struct NesBankVoice {
  std::string name;
  NesVoiceKind kind = NesVoiceKind::Pulse50;
  std::uint32_t spuStart = 0;   // absolute SPU byte address
  std::uint32_t spuLoop = 0;    // absolute SPU byte address (== spuStart for a one-shot)
  bool looped = false;
  int unityKey = 69;
  int fineTuneCents = 0;
  int period = 0;
  double hz = 0.0;
  std::size_t pcmSamples = 0;
  std::array<std::uint8_t, 8> adsrFields = {0, 15, 15, 127, 0, 1, 1, 4};
  std::vector<std::uint8_t> blocks;  // SPU ADPCM, 16 bytes per block
  // The spec's explicit program slot (-1 = the kind's own sixteen slots), carried through so the bank's
  // program map can select an octave copy that has no kind contract of its own (docs/60).
  int program = -1;
  // The octave copy this voice is, 0 for the voice's own sample (docs/60).
  int octaveCopy = 0;
};

struct NesBank {
  std::uint32_t spuBase = 0;
  std::size_t blockCount = 0;   // total 16-byte blocks placed, padding included
  std::vector<NesBankVoice> voices;
};

// Build a whole bank: synthesize each spec, encode it with the application's own SPU ADPCM encoder
// (`play::encodeSpuAdpcm`, so the FF7 player uploads it with no new playback code), and place the
// streams contiguously from `spuBase` — each stream's blocks are 16 bytes, so every `spuStart` is
// block-aligned and every looped voice's `spuLoop - spuStart` is a block multiple.
[[nodiscard]] NesBank buildNesBank(std::span<const NesBankVoiceSpec> specs, double sampleRate,
                                   std::uint32_t spuBase);

// THE PROGRAM-NUMBER CONTRACT between the import and this bank (docs/40 §3 item 2). A NES
// "instrument" is a (duty/ctrl, volume envelope, pitch envelope) triple, and a bank articulation is
// one synthesized voice — so a program number has to carry BOTH which voice and which instrument
// index of that voice, or the two ends cannot agree on what `ProgramChange k` sounds.
//
//   program = voiceKind * 16 + instrumentIndex
//
// 16 indices per voice keeps every program in the AKAO 7-bit range (6*16+15 = 111), and the bank
// answers with `programMap`, which exists for exactly this: "which articulation a ProgramChange
// selects when the FF7 modulo rule is not the right one" (akao_bank.h). The import's landing writes
// the number; `buildNesBankForImport` fills the map.
enum class NesVoiceIndex : std::uint8_t {
  Pulse12 = 0,
  Pulse25 = 1,
  Pulse50 = 2,
  Pulse75 = 3,
  Triangle = 4,
  Noise = 5,
  Kick = 6,
  // THE PERIODIC (93-step) NOISE ROWS. They need their own sixteen program slots, and the contract has
  // exactly room for one more voice: 8 * 16 = 128, which is the widest a 7-bit program operand can name.
  NoisePeriodic = 7,
};

inline constexpr int kNesVoiceCount = 8;
inline constexpr int kNesInstrumentsPerVoice = 16;

// THE KEY THE DRUM VOICES ARE BUILT AT. The import lands the kick on `kNesDrumKey`, the noise code
// voices at `kNesDrumKey + code` (one key per drum slot, the same rule as `nesProgramNumber`), and the
// kick's articulation declares it as its unity key.
inline constexpr int kNesDrumKey = 24;

// AND THE KEY THE SEQUENCE HAS TO SEND THE KICK, which is NOT the same number.
//
// The app's player treats a Percussion note as pitchless, so ANY key plays the drum at the
// articulation's own rate and the sequencer has always sounded right. The EXPORTED sequence goes to the
// FF7 driver, which has no percussion concept: it plays `table[key % 12] >> (6 - key / 12)`. Measured
// (`tests/nes_export_diag.exe`) on the kick's own record:
//
//     key 24 : app 0x1000 (unity)   driver 0x0800   <- one octave LOW, the user's report
//     key 36 : app 0x2000 (ignored) driver 0x1000   <- unity: the drum at its own rate
//
// so the target emits one octave above the declared unity key. The app never reads it, which is why this
// is a sequence-side constant.
inline constexpr int kNesDrumPlayKey = kNesDrumKey + 12;

[[nodiscard]] constexpr std::int32_t nesProgramNumber(NesVoiceIndex voice,
                                                      int instrumentIndex) noexcept {
  return static_cast<std::int32_t>(voice) * kNesInstrumentsPerVoice +
         (instrumentIndex & (kNesInstrumentsPerVoice - 1));
}

// Which voice a program number names — the bank's half of the contract, and the reason a track row
// can label its program at all.
[[nodiscard]] constexpr NesVoiceIndex nesVoiceOfProgram(std::int32_t program) noexcept {
  const int index = program / kNesInstrumentsPerVoice;
  const int clamped = index < 0 ? 0 : (index >= kNesVoiceCount ? kNesVoiceCount - 1 : index);
  return static_cast<NesVoiceIndex>(clamped);
}

// Which contract slot a GENERATOR kind belongs to. Exposed so a caller holding a voice spec can find the
// slot its envelope belongs in without duplicating the mapping (the implementation's `contractVoiceOf`).
[[nodiscard]] NesVoiceIndex nesVoiceIndexOf(NesVoiceKind kind) noexcept;

// The contract's own compile-time checks: the numbers must fit a byte-wide program field and the
// voice count must not overflow it.
static_assert(kNesVoiceCount * kNesInstrumentsPerVoice <= 128,
              "a NES program number must fit the AKAO program field");
static_assert(nesProgramNumber(NesVoiceIndex::Kick, 15) == 111, "the contract's top program is 111");
static_assert(nesVoiceOfProgram(nesProgramNumber(NesVoiceIndex::Triangle, 7)) ==
                  NesVoiceIndex::Triangle,
              "a program number must name the voice it was built from");
// THE HIGH-COPY NUMBERS LIVE IN THE KICK VOICE'S SPARE SLOTS. The kick's USED program is 96 (the hub
// seeds that one and no NES command picks another), so 97..111 are dead in every import this build can
// produce; the asserts below pin that arithmetic, and they sit AFTER the numbers they check.
static_assert(nesProgramNumber(NesVoiceIndex::Kick, 0) == 96,
              "the kick voice's used program is 96 (the high-copy block starts in its spare slots)");

// =============================================================================
// THE HIGHER-ROOTED COPIES — the samples a one-sample driver needs, and their numbers
// =============================================================================
//
// WHY A COPY AND NOT A HIGHER BASE. The register ceiling is 4x unity (+24 semitones, docs/60 §1), so the
// honest fix for a note above it is a SECOND SAMPLE of the same waveform whose content sits higher: played
// at the same note key, a copy an octave up asks for HALF the register, and the pitch is identical. That is
// exactly what a multisample instrument is — only here the driver cannot pick the region itself, so the
// sequence names the copy with `0xA1 ProgramChange` (`nes_to_akao.h`'s `NesHighPrograms`).
//
// `nesOctaveCopyOf` is the generation: the PCM is decimated to `1/2^octaves` of its length (time-domain
// interpolation over the looping cycle), `hz` doubles per octave, `unityKey` moves up 12 per octave, and
// `fineTuneCents` is re-measured against the doubled frequency. Decimating the base cycle rather than
// synthesizing from a rounded period is deliberate: the copy's content is EXACTLY 2^octaves x the base's,
// so a note crossing the boundary does not jump pitch (`tests/nes_bank.cpp` measures it).
[[nodiscard]] NesBankSample nesOctaveCopyOf(const NesBankSample& base, int octaves);

// THE PROGRAM NUMBERS THE COPIES USE. The kind contract's 128 program slots are FULL
// (`nesProgramNumber(NoisePeriodic, 15) == 127`), so the copies live in the one block that the sources
// provably never name: the KICK voice's spare instrument slots. The hub seeds the kick with
// `nesProgramNumber(Kick, 0)` — program 96 — and the NES engines have no command that selects any other
// kick instrument, so 97..111 are dead in every import this build can produce.
//
//   +1 octave: 97 + voice   (voices 0..4 -> 97..101)
//   +2 octaves: 102 + voice (voices 0..4 -> 102..106)
//
// One function rather than two arrays so the bank, the codec's registry and the tests cannot disagree;
// `kNesHighProgramCount` is how many of 97..111 the scheme uses (107..111 stay free).
inline constexpr int kNesHighProgramBase = 97;
inline constexpr int kNesHighProgramOctaveStep = 5;
inline constexpr int kNesHighProgramCount = 10;

// THE REGISTER'S REACH ABOVE A SAMPLE'S UNITY KEY. 0x1000 is unity and the step clips above 0x4000
// (`spu_pitch.h`), so one articulation plays at most +24 semitones from its root. The number is named
// once because the base ceilings, the copies' reach and the codec's choice all follow it.
inline constexpr int kNesHighReachSemitones = 24;

[[nodiscard]] constexpr std::int32_t nesHighProgramNumber(NesVoiceIndex voice,
                                                          int octaves) noexcept {
  return kNesHighProgramBase + (octaves - 1) * kNesHighProgramOctaveStep +
         static_cast<std::int32_t>(voice);
}

// Append the copies a single-sample target needs for the melodic voices PRESENT in `specs`: one entry per
// base voice per octave (1..maxOctaves), carrying the base's kind/period/unity key so the synthesizer
// builds the copy from the same reference, plus its program number above. Returns how many were appended.
// The base voices' own entries are untouched, so a caller that appends them last in its list keeps every
// existing articulation index stable (the shipped import does: 0..38 are the base voices, 39.. are copies).
int appendNesHighVoiceCopies(std::vector<NesBankVoiceSpec>& specs, int maxOctaves = 2);

// The sequence-side contract derived from the same spec list: each melodic voice's base ceiling and its
// copies' program numbers and reach. Built from the specs rather than the placed bank so the import can
// pass it to the decoder BEFORE the bank exists (the bank's ADSR is tuned from the decoder's own answer).
// Only the five melodic voices are described; the noise and kick voices carry keys near their own roots.
[[nodiscard]] NesHighPrograms nesHighProgramsForSpecs(std::span<const NesBankVoiceSpec> specs);

// WHETHER THE BANK THIS BUILD HANDS THE PLAYER IS A MULTISAMPLE ONE — and why the answer is NOT the
// session's output driver.
//
// The high-note treatment (docs/60) is a property of the BANK, not of the output target the user happens
// to have selected. `buildNesBank` / `buildNesBankForImport` produce ONE ARTICULATION PER SAMPLE, with no
// key regions, so a note above its articulation's +24-semitone reach (the pitch register clips at 4x
// unity) can only be re-homed onto a baked octave copy by a `0xA1 ProgramChange`. Reading the session's
// `MusicSystemDriver::multisample` instead claims a capability the bank does not have — and the session
// can be on FF8/FF9 now that both are `Current` (a Nintendo DS import targets ff9 by default), which
// skipped the copies and played every high NES note up to two octaves flat.
//
// So the one honest answer is the BANK's own target, `config::defaultDriver()` — ff7 today. When the
// multisample NES bank docs/60 §5 describes is built, this function is the single place that flips, and
// the shell's three call sites follow it without being edited again.
[[nodiscard]] inline bool nesBankIsMultisample() noexcept {
  return akseq::config::defaultDriver().multisample;
}

static_assert(kNesHighProgramBase == 97, "the copies start in the kick voice's first spare slot");
static_assert(nesHighProgramNumber(NesVoiceIndex::Pulse12, 1) == kNesHighProgramBase,
              "the +1 octave copies begin at the base program");
static_assert(nesHighProgramNumber(NesVoiceIndex::Triangle, 2) ==
                  kNesHighProgramBase + kNesHighProgramCount - 1,
              "the +2 copies end on the last program the scheme uses");
static_assert(nesHighProgramNumber(NesVoiceIndex::Triangle, 2) <
                  nesProgramNumber(NesVoiceIndex::NoisePeriodic, 0),
              "a high-copy program must not collide with the noise-periodic voice's block (112..127)");
static_assert(kNesHighProgramBase + kNesHighProgramCount - 1 <
                  nesProgramNumber(NesVoiceIndex::Kick, 15) + 1,
              "a high-copy program must stay inside the kick voice's block");

// =============================================================================
// THE FAITHFUL IMPORT BANK'S BASE VOICES
// =============================================================================
//
// The 39-voice spec list every NES import is built from (docs/39 §3.1, docs/40 Phase 2): the four pulse
// duties and the triangle at FF3's C4 reference period (428), the noise placeholder, the sixteen 2A03 noise
// period codes on the WHITE tap and the same sixteen on the PERIODIC tap (each its own generated PCM voice,
// because the SPU's shared generator is an octave-spaced approximation of a non-octave series), and the
// recorded kick. It lives here rather than in the shell because it is the BANK's definition, and because
// `appendNesHighVoiceCopies` has to derive its copies from the same roots the import will play.
//
// WHAT IS NOT IN IT: the octave copies. A caller decides whether the output driver needs them
// (`config::defaultDriver().multisample` — false for FF4/5/6/7, true for the future FF8/9) and appends them
// with `appendNesHighVoiceCopies`, which keeps the base articulation indices 0..38 stable.
[[nodiscard]] std::vector<NesBankVoiceSpec> nesImportVoiceSpecs();

// ONE VOICE AS THE BANK BUILDS IT: the synthesized cycle plus the tuning it needs.
// (See `NesBankVoice` below for the placed, encoded form.)

// THE BANK THE PLAYER IS HANDED. Turns the synthesized voices into the `play::AkaoBank` shape
// `Playback::load(..., bank)` takes — the same move the FF4 import makes with
// `buildFf4BankForImport`, and the reason an imported NES song needs no new playback code: the
// player uploads `samples` to `spuDest` and reads `articulations` exactly as it does for FF7.
//
// The ADSR is a neutral full-sustain envelope (`play::ff4AdsrFields`), because a NES channel's
// volume comes from its own 4-bit envelopes — which the import already carries as stepped volume
// events in the sequence (docs/39 §3.2), not from the articulation. `articulationNames` carries the
// voice names so a track row can say "Triangle" rather than "ch 3".
//
// And `programMap` is filled from the contract above: every index of a voice kind's sixteen names
// that voice's articulation, so the import's program numbers sound the right voice.
[[nodiscard]] std::shared_ptr<const akseq::play::AkaoBank> buildNesBankForImport(
    const NesBank& bank);

}  // namespace akseq::codec::nes
