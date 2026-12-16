// Akao Sequencer — Nintendo 64 sound banks: the parsed soundfont + the PS1-ADPCM transcode.
//
// WHAT THIS IS. The N64 EAD engines select instruments out of a bank; this project's Player is the
// PlayStation SPU model, so a bank must be PARSED (the source records, exactly) and then TRANSCODED
// (VADPCM sample bytes -> PCM16 -> PS1 ADPCM + one `play::AkaoArticulation` per program) before a
// converted song can sound. This module is that pair for the first generation: the SM64 `.ctl`/`.tbl`
// model (OoT/MM's soundfont file model is the same API's other half, added with docs/168 N2's OoT
// follow-up; its structs are already here because `buildN64Bank` is one entry point for both).
//
// THE SOURCE LAYOUT is docs/165 §10/§11 (measured from the user's US ROM, cross-checked by docs/170):
//   * `gSoundDataADSR` (`.ctl`) is an `ALSeqFile` of 38 bank records. Each record starts with a 0x10-byte
//     header {u32 numInstruments; u32 numDrums; u32 sharedSampleBankFlag; u32 BCD date}; every offset
//     inside the record is relative to the record's 0x10-byte block, except `AudioBankSample.sampleAddr`
//     which is an offset into that bank's `.tbl` sample-bank blob (docs/165 §10.2-§10.4).
//   * `gSoundDataRaw` (`.tbl`) is an `ALSeqFile` of 38 entries pointing at 14 SHARED sample-bank blobs;
//     a sample's absolute `.tbl` offset is `tblEntryOffset(bank) + sampleAddr` (docs/165 §10.3).
//   * Samples are VADPCM: 9-byte frames of 16 samples, a per-sample predictor book, and a loop record
//     whose `state[16]` primes the decoder at the loop (docs/165 §11; docs/166 §8 is the same codec).
//   * Instruments are 0x20 bytes with a normal key range and three TunedSamples (low/normal/high);
//     drums are 0x10 bytes; a drum's key IS its index in the drum list, selected by instrument operand
//     0x7F (docs/165 §7.3/§10.4).
//
// THE TRANSCODE LAW is docs/167 §167.5 (the NDS round's pipeline with a VADPCM decode in front):
//   VADPCM decode -> exact-grid loop solve (`play::planExactLoop`/`measureLoopPeriodSource`) ->
//   `play::resamplePcm` -> `play::encodeSpuAdpcm` -> `play::decodeSpuAdpcm` SNR measurement ->
//   one `play::AkaoArticulation`. Envelopes are converted BY MEASURED TIME (docs/167 §167.5.2; the NDS
//   D12 lesson): the SM64 envelope script's segment times and its release law (docs/165 §7.4) are
//   measured, and the PSX fields whose `play::measurePsxEnvelope` times fit them best are chosen.
//   Tuning is the derived fold of docs/167 §167.5.4 with the stated convention "SM64 pitch unit 39 maps
//   to model key 60" (an honour-system convention: the absolute pitch of unit 39 is a property of the
//   sample set, docs/165 §7.1/§15, so the report names it).
//
// THE PROGRAM BAKE. The model has no key-range routing, so key splits and drums are baked as explicit
// `0xA1 ProgramChange` programs (`N64ProgramUse` list -> one articulation each, `programMap` 1:1) —
// the NDS builder's shape (docs/121 §3.8, docs/167 §167.5.3). Melodic programs are assigned 0..63;
// drum articulations are appended and mapped at `play::kPercussionProgramBase + drumIndex` (64..127),
// which is the convention the Player's percussion handling reads (`AkaoArticulation::percussionPan`,
// `percussionIndex`). More than 64 melodic programs or a drum index >= 64 is a NAMED refusal, not a
// wrap: a one-byte program operand cannot address it.
//
// REUSE, NAMED (docs/167 §167.5.1; all verified in the tree at write time):
//   play::resamplePcm                 core/include/akseq/play/akao_bank.h:646
//   play::encodeSpuAdpcm              core/include/akseq/play/akao_bank.h:636
//   play::decodeSpuAdpcm              core/include/akseq/play/akao_bank.h:641
//   play::adsrFromFields              core/include/akseq/play/akao_bank.h:146
//   play::measurePsxEnvelope          core/include/akseq/play/psx_envelope_law.h:43
//   play::planExactLoop               core/include/akseq/play/loop_alignment.h:90
//   play::measureLoopPeriodSource     core/include/akseq/play/loop_alignment.h:116
//   play::rateTuningShift             core/include/akseq/play/loop_alignment.h:135
//   play::AkaoBank / AkaoArticulation core/include/akseq/play/akao_bank.h:62/214
//   codec::n64::decodeVadpcm          core/include/akseq/codec/n64/vadpcm.h (the parallel N2 deliverable)
//   codec::n64::MmlSequence           core/include/akseq/codec/n64/mml_seq.h (the N1 decoder's output)
// NEW code in this path: this parser, the use resolver, the envelope measurement/choice, and the
// transcode orchestration.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).
//
// EVIDENCE for every format constant below is docs/165 §10 (SM64 layout), §11 (VADPCM), §7 (instruments/
// envelope law) and docs/166 §7-§8 (the shared soundfont/ADPCM facts); the field offsets in the structs
// are the ones docs/165 §10.4 tabulates from `tools/assemble_sound.py` and `src/audio/load.c`.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_source_instruments.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_cache.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/mml_seq.h"
#include "akseq/codec/n64/n64_soundfont.h"
#include "akseq/codec/n64/vadpcm.h"
#include "akseq/play/akao_bank.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

// The set container (`n64_set.h`) is the ONE input the importer sees (docs/167 §167.2.8); the OoT
// overload below consumes it. Declared, not included: this header stays independent of the container's
// wire format and a caller that has a set image includes n64_set.h itself.
struct N64SetImage;

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// WHICH BANK MODEL AN ABI USES. Two, and they are not variants of one parser (docs/167 §167.2.5):
//   * OotSoundfont - one soundfont FILE per Audiobank entry; counts/ids from the AudioTable entry
//     (docs/166 §3.2/§7.2; not parsed by this file yet).
//   * Sm64Ctl      - the `.ctl` blob is an ALSeqFile of bank records with self-describing headers
//     (docs/165 §10).
enum class N64BankModel : std::uint8_t { OotSoundfont = 0, Sm64Ctl = 1 };

// THE SM64 BANK RECORD HEADER, exactly as it sits in `.ctl` (docs/165 §10.2). The date is BCD metadata
// the runtime never reads; it is kept as provenance (the bank JSON's `date`).
struct Sm64BankDescriptor {
  int bankId = 0;                       // 0..37 (the `.ctl` header's entry index)
  int numInstruments = 0;               // header word 0
  int numDrums = 0;                     // header word 1
  bool sharedSampleBank = false;        // header word 2 != 0 (build metadata, not read at runtime)
  std::uint32_t bcdDate = 0;            // header word 3, e.g. 0x19960214
  std::uint32_t ctlSegmentOffset = 0;   // where this record starts in the `.ctl` blob
  std::uint32_t ctlSegmentSize = 0;     // the record's stored length (includes the 0x10 header)
  std::uint32_t tblEntryOffset = 0;     // this bank's `.tbl` entry: the sample-bank blob's offset
  std::uint32_t tblEntrySize = 0;       // ... and its length
};

// SM64's TunedSample = { u32 sample; f32 tuning } (docs/165 §10.4): `sample` is the parsed sample
// record index in the OWNING BANK's `samples` vector (-1 = none), `tuning` the frequency factor where
// 1.0 means `sample_rate == 32000`. The bank compiler writes `sample_rate / 32000` (docs/165 §7.1), so
// the source rate is `32000 * tuning`. Distinct from the Zelda64 `TunedSample` in n64_soundfont.h: that
// one indexes a `Soundfont::samples` vector; sharing the name would make the two containers' indices
// look interchangeable when they are not.
struct Sm64TunedSample {
  int sample = -1;
  double tuning = 1.0;

  [[nodiscard]] bool present() const noexcept { return sample >= 0; }
};

// ONE VADPCM SAMPLE as the bank references it: the 0x14-byte AudioBankSample plus the records it points
// at (docs/165 §10.4). Offsets are kept next to the resolved values so a report can print where a sample
// came from and a test can pin the resolution independently.
struct Sm64SampleRecord {
  int index = 0;                        // index into Sm64Bank::samples
  std::uint32_t recordOffset = 0;       // absolute offset of the AudioBankSample struct in `.ctl`
  std::uint32_t sampleAddr = 0;         // raw field: offset inside the bank's `.tbl` sample blob
  std::uint32_t loopOffset = 0;         // raw field: AdpcmLoop offset relative to the bank ctl base
  std::uint32_t bookOffset = 0;         // raw field: AdpcmBook offset relative to the bank ctl base
  std::uint32_t sampleSize = 0;         // bytes, align2 (frames = sampleSize / 9, docs/165 §10.3)
  std::uint32_t payloadOffset = 0;      // absolute `.tbl` offset: tblEntryOffset + sampleAddr
  VadpcmBook book;                      // parsed predictor book (coefficients in file order)
  VadpcmLoop loop;                      // parsed loop record (count == 0 => one-shot)
  bool hasLoop = false;
  // The PCM the decoder produced for this record, cached once per sample: the builder decodes each
  // distinct sample once and every use that reaches it reuses this. `pcm` is at the sample's own rate.
  std::int64_t loopStart = -1;          // decoded loop start sample, -1 one-shot
  std::uint32_t decodedSamples = 0;
  double sourceRateHz = 32000.0;        // 32000 * the TunedSample tuning that reached it (first use wins)
  std::vector<std::int16_t> pcm;
};

// ONE AdsrEnvelope record list (docs/165 §6.4): `{s16 delay; s16 arg;}` big-endian, terminated by a
// special delay. The points are the ramp segments; the terminal says why the list ended.
struct Sm64EnvelopePoint {
  std::int32_t ticks = 0;   // segment length, in engine ticks (240/s on US, docs/165 §9)
  std::int32_t level = 0;   // target level, 0..32767
};

enum class Sm64EnvelopeTerminal : std::uint8_t {
  None = 0,   // malformed / no terminator: a parser diagnostic
  Disable,    // delay 0
  Hang,       // delay -1
  Goto,       // delay -2; `gotoIndex` is the record INDEX, not an offset
  Restart,    // delay -3
};

struct Sm64Envelope {
  int index = 0;                         // index into Sm64Bank::envelopes
  std::uint32_t ctlOffset = 0;           // absolute `.ctl` offset of the first record
  std::vector<Sm64EnvelopePoint> points;
  Sm64EnvelopeTerminal terminal = Sm64EnvelopeTerminal::None;
  int gotoIndex = 0;
};

// Instrument = 0x20 bytes (docs/165 §10.4): `loaded(1) normalRangeLo(1) normalRangeHi(1)
// releaseRate(1) envelope(u32) low/normal/high TunedSample(8 each)`. `present == false` is a null
// instrument-table slot (the JSON may leave holes; the engine searches downward, docs/165 §7.3).
struct Sm64Instrument {
  bool present = false;
  int index = 0;                    // the instrument_list index
  int normalLow = 0;
  int normalHigh = 127;
  int releaseRate = 0;              // 0..255; US release fade = rate * 24 per tick (docs/165 §7.4)
  int envelope = -1;                // index into Sm64Bank::envelopes, -1 = the default envelope
  Sm64TunedSample low;
  Sm64TunedSample normal;
  Sm64TunedSample high;
};

// Drum = 0x10 bytes (docs/165 §10.4): releaseRate(1) pan(1) loaded(1) pad(1) sound(8) envelope(u32).
struct Sm64Drum {
  bool present = false;
  int index = 0;                    // the kit index (= the note that selects it, clamped to numDrums-1)
  int releaseRate = 0;
  int pan = 64;                     // 0..128, 64 = centre (docs/165 §7.3)
  int envelope = -1;
  Sm64TunedSample sample;
};

struct Sm64Bank {
  Sm64BankDescriptor descriptor;
  std::vector<Sm64Instrument> instruments;  // parallel to numInstruments; present flags carry nulls
  std::vector<Sm64Drum> drums;              // parallel to numDrums
  std::vector<Sm64SampleRecord> samples;    // distinct sample records, keyed by ctl record offset
  std::vector<Sm64Envelope> envelopes;      // distinct envelope blocks, keyed by ctl offset
};

// THE SM64 HALF OF THE SOUNDFONT SET: every parsed bank plus the raw `.tbl` bytes the samples live in.
// The `.tbl` is COPIED into the set (2.2 MB for the US ROM) so a parsed set is self-contained and a
// builder never has to be handed the ROM again; docs/167 §167.2.5's SoundfontSet holds it under the
// Sm64Ctl model. `diagnostics` are deterministic English lines (the driver-report convention,
// docs/84 §3): parse notes only, never format claims the docs do not make.
struct Sm64BankSet {
  std::vector<Sm64Bank> banks;             // 38 banks in `.ctl` header order
  std::vector<std::uint8_t> tblBytes;      // the `.tbl` blob (a sample's payload is at payloadOffset)
  std::uint32_t ctlSize = 0;
  std::uint32_t tblSize = 0;
  std::vector<std::string> diagnostics;
};

// ONE SOUNDFONT'S RAW SLOT MAPS (Zelda64 only). The engine indexes the font's RAW pointer arrays:
// `instruments[operand]` / `drums[semitone]` (docs/166 §7.2/§7.3; decomp seqplayer.c:767-792,
// playback.c:336-360), and a null slot is silence, not "the next instrument". The shared parser
// (`n64_soundfont.h`) documents that its `instruments`/`drums` vectors hold REAL entries only, so the
// raw-slot -> record index mapping is recovered here from the same documented file layout (the font
// file header + the two pointer lists, docs/166 §7.2). -1 = a NULL slot (the engine plays nothing).
struct FontSlotMap {
  int fontId = 0;
  int numInstrumentSlots = 0;
  int numDrumSlots = 0;
  std::vector<int> instrumentSlots;  // raw slot -> Soundfont::instruments index, -1 = null
  std::vector<int> drumSlots;        // raw slot -> Soundfont::drums index, -1 = null
  // The font's parsed EnvelopePoint lists (docs/166 §7.2: {s16 delay; s16 target}, same terminal law as
  // SM64's envelope script, docs/165 §6.4). One list per distinct non-zero file offset; the record's
  // `envelope` field is the lookup key. `envelopeSlots` is parallel: file offset -> this vector index.
  std::vector<Sm64Envelope> envelopes;
  std::vector<std::pair<std::uint32_t, int>> envelopeByOffset;
};

// THE ZELDA64 RAW-SEGMENT INPUT: the three ROM blobs a `parseZelda64BankSet` call needs, plus the
// sequence whose font list decides the channel `font` operands (docs/166 §3.4/§7.4). This is the
// ROM/extracted-files route; a caller that has an `N64SetImage` uses the overload below instead.
struct Zelda64BankSegments {
  std::span<const std::uint8_t> codeSegment;       // holds the four descriptor tables
  AudioTableAddresses tableAddresses;              // per-version symbol offsets (docs/166 §2.4)
  std::span<const std::uint8_t> audiobankSegment;  // every soundfont blob (one `Audiobank` segment)
  std::span<const std::uint8_t> audiotableSegment; // every sample-bank blob (one `Audiotable` segment)
  int sequenceId = 0;         // which sequence's gSequenceFontTable list to load
  int fontFilter = -1;        // -1 = every soundfont; else only this font id
};

// ===================================================================================================
// THE SOUNDFONT-SET SHAPE docs/167 §167.2.5 specifies. The Zelda64 record types (`SoundfontDescriptor`,
// `SoundfontSample`, `SoundfontInstrument`, `SoundfontDrum`, `Soundfont`, and their `TunedSample`) are
// OWNED by `n64_soundfont.h` — included above, never redefined here (the parallel Zelda parser is the
// sole definition; this file used to declare copies and that would be an ODR violation once both
// translation units are in akseq_core). The SM64 records are separate types with a separate name for
// their sample reference because their container differs: an SM64 `Sm64TunedSample::sample` indexes the
// owning bank's own `samples` vector, while the OoT `TunedSample::sample` indexes a `Soundfont::samples`
// vector.
// ===================================================================================================
struct SoundfontSet {
  N64BankModel model = N64BankModel::Sm64Ctl;
  Sm64BankSet sm64;                        // model == Sm64Ctl
  std::vector<Soundfont> soundfonts;       // model == OotSoundfont, indexed by font id (aliases copied)
  std::vector<int> sequenceFontList;       // model == OotSoundfont: this sequence's font ids (JSON order)
  std::vector<std::string> diagnostics;
  // ---- Zelda64 provenance needed by `buildZelda64Bank` (empty for Sm64Ctl) ----
  AudioTables audioTables;                 // descriptor entries, so a sample resolves to its payload
  std::vector<std::uint8_t> audiotableBytes;  // the Audiotable segment (sample payload container)
  std::vector<FontSlotMap> fontSlotMaps;   // parallel to `soundfonts` (index == font id)
  int sequenceId = -1;
};

// WHAT A LAYER'S INSTRUMENT OPERAND NAMES (docs/167 §167.2.5). The operand is not just an instrument
// index: SM64 is 0x00..0x7E instrument, 0x7F percussion, 0x80..0x83 synthetic wave, 0xFF "use the
// channel's instrument" (docs/165 §0 fact 9/§7.3). The ranges come from the ABI row (`MmlAbi`), never
// from a constant here.
enum class N64UseKind : std::uint8_t {
  Instrument = 0,
  SfxList = 1,
  DrumList = 2,
  SyntheticWave = 3,
  ChannelInstrument = 4,
  Unknown = 5,
};

// ONE (soundfont, use, key) the song actually sounds. The importer sends the REAL key of every note so a
// key-split instrument arrives as several uses (one per zone the song reaches) and a drum kit as one use
// per kit key (docs/167 §167.5.3; the NDS `NdsProgramUse` shape). `soundfont` is the BANK ID for
// Sm64Ctl (resolved through the sequence's bank set when a collector made the list); `operand` is the
// raw layer operand; `key` is the absolute note key (-1 only for a caller that knows the use is
// key-independent).
struct N64ProgramUse {
  int soundfont = 0;
  N64UseKind kind = N64UseKind::Instrument;
  int operand = 0;
  int key = -1;
  int trackIndex = 0;
};

// ONE note's program-resolution site, in the SAME walk `collectSm64ProgramUses` performs. The importer turns
// these into the model's `0xA1 ProgramChange` events (docs/167 §167.5.3 / docs/168 §168.6 N3): every note has
// exactly one site; `useIndex` indexes `N64ProgramUseList::uses` (and therefore `N64BankBuild::modelProgram`)
// when the note resolved to a use, or is -1 when the note could not be turned into one (counted in
// `unresolvedOperands` / described by a diagnostic). Sites are recorded in walk order, per (channel, layer).
struct N64ProgramUseSite {
  int channel = 0;        // MmlChannel::index
  int layer = 0;          // MmlLayer::index
  int noteOrdinal = 0;    // index among this layer's notes that had a usable key, in walk order
  int key = 0;            // the note's absolute key
  int useIndex = -1;      // into N64ProgramUseList::uses, or -1 (unresolved)
};

// The result of collecting a song's uses from a decoded sequence: the unique uses plus what the
// collection had to refuse. This is the N1 -> N2 hand-off, kept a value so the importer can print it.
struct N64ProgramUseList {
  std::vector<N64ProgramUse> uses;
  std::vector<N64ProgramUseSite> sites;  // one per note with a usable key, in walk order (the bake's input)
  int notes = 0;                      // note commands seen
  int notesWithoutKey = 0;            // a note the decoder could not give a key (Pitch -1)
  int usesDeduped = 0;                // repeated (soundfont, kind, operand, key) pairs
  int channelInstrumentUses = 0;      // notes resolved through the 0xFF channel-instrument sentinel
  int unresolvedOperands = 0;         // operands outside every range the ABI defines
  std::vector<std::string> diagnostics;
};

// ONE articulation the builder produced, with the source identity and the measured transcode facts
// (docs/167 §167.2.5, the `NdsTranscodedSample` shape the instrument pane already consumes).
struct N64TranscodedSample {
  int soundfont = 0;
  int program = 0;                 // the source instrument operand
  int key = -1;                    // the real note key the use carried
  int keyLow = 0;                  // the source zone's key range (0..127 when not a key split)
  int keyHigh = 127;
  int modelProgram = 0;            // the articulation index this use became
  int sourceCodec = 0;             // 0 ADPCM (SM64), -1 synthesised (no source bytes)
  int sourceKind = 0;              // 0 sample, 1 drum, 2 key-split, 3 SFX-list sample, 4 synthetic wave
  double sourceRateHz = 0.0;
  std::uint32_t sourceBytes = 0;
  std::size_t encodedBytes = 0;
  std::uint32_t pcmSamples = 0;
  bool looped = false;
  std::uint32_t sourceLoopSample = 0;
  int encodedRateHz = 44100;
  int unityKey = 60;
  int fineTuneCents = 0;
  double snrDb = 0.0;              // the PSX encode round trip through `play::decodeSpuAdpcm`
  std::string label;               // "bank 0 program 12" / "drum 3 (key 38)" for the instrument pane
};

// THE BUILD. `rows` is the instrument-pane row shape that exists in the tree today
// (`codec::akao::SourceInstrument`; docs/167 §167.2.5 names a `SourceInstrumentRow` that the tree does
// not define yet — the substitution is recorded in docs/167 and in this doc's final report).
// THE ENGINE-NATIVE MATERIAL (docs/189 189.18). `buildN64Bank` decodes every used VADPCM sample with
// `codec::n64::decodeVadpcm` on the way to the PS1 transcode; that decoded PCM IS the N64 engine's own material, so the
// build keeps it here instead of throwing it away. The list is PARALLEL TO `play::AkaoBank::articulations` (row i sounds
// native sample i), which is exactly the numbering the hub's `psx:smp:<i>` identities use for this family. The audio
// path of a native renderer therefore decodes nothing twice: the transcode and the renderer share one decode.
struct N64NativeSample {
  std::vector<std::int16_t> pcm;
  std::uint32_t loopStartSamples = 0;
  std::uint32_t loopEndSamples = 0;
  bool looped = false;
  double sourceRateHz = 32000.0;
  int rootKey = 60;
  // THE NATIVE PITCH DECLARATION (docs/200 §200.6): the key at which this PCM plays at its OWN rate, exact, in the
  // engine law `speed = 2^((pitch - rootKeyFull)/12)`. Derived from the articulation's PSX declaration by EQUATING
  // THE TWO SPEEDS, which is what the earlier attempts got wrong:
  //   PSX:    speed = 2^((K - (unityKey - fine/100))/12) * 44100 / storedRateHz
  //   native: speed = 2^((K - rootKeyFull)/12)
  //   => rootKeyFull = (unityKey - fine/100) + 12*log2(storedRateHz / 44100)
  // The first attempt used the SLOT's encoded rate instead of the ARTICULATION's stored rate; the two differ by the
  // row's tuning (up to 5.7 semitones), which is exactly the transposition the oracle measured.
  double rootKeyFull = 60.0;
  // Measured native N64 ADSR envelope in physical seconds (before PSX 2x-shift quantization).
  // When true, N64Renderer sounds these exact segments with N64's linear release law.
  bool hasNativeEnvelope = false;
  double attackSeconds = 0.0;
  double decaySeconds = 0.0;
  double sustainLevel = 1.0;
  double releaseSeconds = 0.0;
  bool releaseHolds = false;
};

struct N64NativeBank {
  std::vector<N64NativeSample> samples;  // parallel to AkaoBank::articulations
  // THE FAMILY'S MIX HEADROOM (`ConkerFamilyProfile::mixHeadroom`): the renderer multiplies the caller's master
  // volume by this. GoldenEye's mix sums 24 full-scale voices with no headroom of its own and, at the engine's
  // default 0.5 master, clipped 31.47% of "Intro Eye"'s samples (measured 2026-11-28, 25 s); at 0.06 it clips
  // none and its RMS is 0.138 against the USF oracle's 0.137.
  double mixHeadroom = 1.0;
};

struct N64BankBuild {
  play::AkaoBank bank;
  std::vector<int> modelProgram;                  // parallel to the uses handed in; -1 = unresolved
  // THE NATIVE RENDERER MATERIAL: parallel to `bank.articulations`; empty when the bank is empty.
  std::vector<N64NativeSample> nativeSamples;
  std::vector<N64TranscodedSample> samples;       // parallel to the uses handed in
  std::vector<codec::akao::SourceInstrument> rows;
  int usesResolved = 0;
  int usesUnresolved = 0;
  int sampleInstruments = 0;
  int drumInstruments = 0;
  int keySplitInstruments = 0;
  int sfxInstruments = 0;             // Zelda64 0x7E font SFX entries (SM64 has none)
  int syntheticWaveInstruments = 0;
  int loopedSamples = 0;
  // THE LOOP SEAM, MEASURED (docs/200 §200.5, the user's "most of the sample loops are bad... clicks
  // everywhere"): every looped row's decoded wrap step divided by its loop body's median adjacent step, and how
  // many of them exceed the project's 3x click law. The count is reported, so a song full of seams names itself.
  int loopSeamRows = 0;
  int loopSeamRowsAbove3x = 0;
  double worstLoopSeamRatio = 0.0;
  double worstInputSeamRatio = 0.0;  // the same metric on the encoder's input: the SOURCE's own wrap step
  // The same wrap measured at the next 16-sample frame boundary, where the stored loop state seeds the hardware's
  // decode (docs/165 §11.4) - the value a loop point at that boundary would play.
  double worstNextFrameSeamRatio = 0.0;
  // The same wrap step on the RAW VADPCM decode, before any resampling or encoding: if this is already large the
  // material jumps (or our decode of its loop does); if it is small, the transcode adds the click.
  double worstRawSeamRatio = 0.0;
  // THE LOOP POINTS, MEASURED (docs/200 §200.4): how far the ENCODED loop start moved from the source's own
  // `AdpcmLoop.start`, in source samples. The hardware never moves a loop point (it reseeds the ADPCM state at the
  // recorded address); a transcode that does shifts the waveform phase at the wrap. <= one 28-sample block is a
  // grid snap; more is a moved loop.
  int loopPointRows = 0;
  int loopPointShiftedRows = 0;
  std::size_t worstLoopStartShift = 0;
  int exactGridSamples = 0;         // looped rows the exact-grid solver placed at the source rate
  int loopExtendedSamples = 0;      // looped rows that needed body copies
  // THE LOOP-PLAN FALLBACK LADDER (docs/167 §167.5.5): the exact grid is the default, the block-grid snap is
  // the fallback, and a one-shot encode with the loop dropped is the last resort. A fallback NEVER drops the
  // use: the sample still resolves and still gets its program (the old behaviour unresolved 39/82 uses of the
  // real SM64 Title Theme). `loopFitSamples` counts snapped loops (worst pitch residual reported), and
  // `loopDroppedSamples` counts one-shot rows whose loop is not in the model (each named in `diagnostics`).
  int loopFitSamples = 0;
  int loopDroppedSamples = 0;
  int worstLoopSnapCents = 0;
  int samplesTranscoded = 0;        // distinct encoded sample payloads
  std::uint32_t sourceSampleBytes = 0;
  std::uint32_t encodedSampleBytes = 0;
  double worstSnrDb = 0.0;
  // True when `worstSnrDb` is the legacy 0.0 SENTINEL: every measured sample exceeded 100 dB (or no sample
  // was measured). The report must say ">100 dB"/"n/a" rather than "0.0 dB", which reads as a broken sample.
  bool worstSnrCappedAt100 = false;
  int worstLoopCents = 0;
  int envelopeRows = 0;
  int envelopeSaturated = 0;        // a requested time slower than any PSX field can express
  int envelopeHeld = 0;             // a terminal hang mapped to a sustain-at-level choice
  double envelopeWorstRatio = 1.0;  // the worst segment's chosen/wanted time ratio across all rows
  std::string envelopeWorstSegment = "none";  // which segment missed worst (attack/decay/release)
  int envelopeSilentSustain = 0;    // scripts whose sustain level is 0 (the 0x800 nibble-floor mapping)
  int envelopeFadeRamps = 0;        // long fades mapped to decreasing-sustain ramps (the decay field
                                    // cannot reach; chip/spu_adsr's decreasing sustain carries them)
  double envelopeWorstWantedSeconds = 0.0;  // the worst segment's script time
  double envelopeWorstChosenSeconds = 0.0;  // the worst segment's chosen field time
  int decayIndexRows = 0;           // Zelda64: use rows whose release came from adsrDecayIndex
  std::vector<int> decayIndexesSeen;  // Zelda64: the distinct indices, ascending (report lines)
  // True when the build fits its `aramBudget`; always true when the budget is 0 (= no limit).
  bool fitsAram = true;
  std::vector<std::string> diagnostics;
  [[nodiscard]] bool ok() const noexcept { return usesUnresolved == 0; }
};

struct N64BankOptions {
  // The SPU byte address the synthesised bank is uploaded to (the FF8/FF9/NDS importers' base,
  // docs/167 §167.5.7). Only meaningful when a caller supplies an `aramBudget`.
  std::uint32_t spuBase = 0x2000;
  // The sample-RAM window a per-song bank must fit: `encodedSampleBytes + spuBase <= aramBudget`.
  //
  // 0 = NO LIMIT, and that is the default. THE N64 TARGET DOES NOT READ THIS BANK: the N64 renderer sounds
  // `N64NativeBank`'s native VADPCM decode (`playback.cpp`, docs/189 189.18), and the ARAM pane reports no
  // sample-RAM limit for an N64 target. This PSX-ADPCM transcode is what the Samples/Instruments views, the
  // `.it`/`.sf2` writers and any PSX conversion consume - formats and engines with no 512 KiB window of
  // their own. Bounding it to the PS1's window made an over-budget song store EVERY row at a fraction of
  // its source rate and carried that loss into those files: MEASURED on DK64 "DK Rap", 509,792 of 524,288
  // bytes at 38 % of each row's source rate (22,050 Hz -> ~8,270 Hz), which is the user's "a lot of the
  // samples were downsampled and sound bad" in the exported `.it`. A caller that really does upload the
  // bank into a 512 KiB SPU sets the window explicitly.
  std::uint32_t aramBudget = 0;
  // Store every sample at the SPU's own 44100 Hz instead of at its source rate. Native-rate storage is
  // the default (docs/167 §167.5.6(A): no resampling error, the rate is folded into tuning).
  bool resampleTo44100 = false;
  // Enforce a NON-ZERO `aramBudget`: a song over the flat plan is retried at the downshift ladder (the
  // exact-grid solver re-solves each looped row at the smaller target), and a song that still does not fit
  // is REPORTED by name and `fitsAram` is false. Never truncates a bank. With the default budget 0 the
  // ladder never runs: no song-wide downshift, though a looped row's exact-grid rate choice still applies.
  bool fitAram = true;
  int maxArticulations = 512;
  std::uint32_t maxSampleBytes = 4u * 1024u * 1024u;
  // The loop solver's yardstick (docs/167 §167.5.1: `play::measureLoopPeriodSource`).
  double loopPeriodMinCorrelation = 0.5;
  // The song's stable display name, so an over-budget or approximation report line can name the SONG
  // rather than only the numbers (docs/167 §167.5.8 "over-budget songs REPORTED by name"). Empty is
  // allowed; the line then says "this song".
  std::string songLabel;
  // The loop solver's copy bound (docs/167 §167.5.5: whole-body copies that put the loop on the PSX grid).
  int maxLoopCopies = 8;
  // THE B1 BUILDER'S FAMILY NAME, for its report lines and its row labels. The record graph it transcodes is
  // the AL family's: Conker's build and the SDK's own bank file (GoldenEye 007) are two encodings of it, so
  // the builder is one code path and this says whose bank it was. Empty keeps "conker".
  std::string bankModelName;
  // WHETHER A LOOPED WAVE'S STORED LOOP STATE SEEDS THE DECODE (the runtime-detection law of docs/165 §11.4, on
  // by default because Conker's bank needs it). The SDK's own bank file (GoldenEye 007) stores a state that is
  // NOT the decoded history our decoder produces - measured 2026-11-28 against all 63 of its active loops, at
  // the loop start, the loop end and the payload's last frame, before and after removing a least-squares gain:
  // no window matches at any scale. Seeding with it puts a foreign predictor history INSIDE the loop region,
  // which is a click on every pass, so the SDK family decodes without it and its loop is the payload's own
  // smooth continuation (the seam is measured against the sample's median step in tests/n64_goldeneye.cpp).
  bool useLoopStates = true;
  // OPTIONAL SESSION CACHE for the B1 builder (see conker_cache.h). Null keeps the builder a pure
  // bytes-in function; the shell supplies one so a song's decoded/encoded samples are reused by the
  // next song of the same Conker source.
  std::shared_ptr<ConkerSampleCache> conkerSampleCache;
};

// ===================================================================================================
// THE ENTRIES
// ===================================================================================================
//
// `buildN64Bank` is the MODEL DISPATCH: `Sm64Ctl` sets go to the SM64 implementation, `OotSoundfont`
// sets to `buildZelda64Bank` (declared below). The import layer calls it with whatever
// `parseSm64BankSet`/`parseZelda64BankSet` produced and never has to switch on the model itself.

// PARSE the two SM64 blobs. Total: every read is bounds-checked, every out-of-range field is a named
// `Result` error (`BadSignature` for the ALSeqFile magic, `CorruptHeader` for an inconsistent offset/
// count/size, `TooSmall` for a truncated header, `UnsupportedValue` for a book this builder cannot
// decode), and a malformed record never half-parses. `ctl`/`tbl` are the two ROM slices of
// `@sound ctl us` / `@sound tbl us` (docs/165 §2.2/§2.5 — the caller locates them; this module never
// touches a file).
[[nodiscard]] Result<Sm64BankSet> parseSm64Banks(std::span<const std::uint8_t> ctl,
                                                std::span<const std::uint8_t> tbl);

// The SoundfontSet wrapper of the above (docs/167 §167.2.5's entry shape).
[[nodiscard]] Result<SoundfontSet> parseSm64BankSet(std::span<const std::uint8_t> ctl,
                                                    std::span<const std::uint8_t> tbl);

// ===================================================================================================
// THE ZELDA64 (OotSoundfont) ENTRIES — this is the entry point `n64_import`'s full-set import calls
// ===================================================================================================
//
// PARSE a Zelda64 audio set into the same `SoundfontSet` shape: the AudioTables descriptor tables (via
// `n64_soundfont.h`'s `parseAudioTables`), every soundfont blob (via `parseSoundfont`, descriptor from
// its table row; a zero-size pointer row aliases its target's parsed font), the sequence's font list,
// each font's raw instrument/drum slot maps (see `FontSlotMap`), its EnvelopePoint lists, and the
// sample payload spans (via `resolveSampleSpan`: codec law, medium->bank selection, ragged whole-frame
// law). SM64 state is left empty; the two models never share a parse.
//
// REFUSALS are the callee's, re-raised with the font/table named: a bad AudioTable, a soundfont whose
// descriptor/records disagree, a sample whose codec has no documented frame geometry (CODEC_REVERB),
// or a sequence id outside the sequence font table. Sample-level refusals that are per-sample facts
// (not structural) are COUNTED and named in `diagnostics`, because one unsupported sample must not make
// a whole set unparsable: the song simply cannot build that use (the builder names it again).
[[nodiscard]] Result<SoundfontSet> parseZelda64BankSet(const Zelda64BankSegments& segments);

// The set-image overload: consumes the `N64S` container the extracted-set/ROM route builds
// (docs/167 §167.2.8, `n64_set.h`). Uses the AudioTables blob's decoded descriptor records (not a code
// segment) and the single Soundfont/SampleBank blobs a Zelda64 set carries. `sequenceId` picks the
// sequence font list; -1 derives it from the image's `abiHint`-independent first sequence blob order is
// NOT guessed — -1 means "no sequence pinned", which the caller must not use for font resolution.
[[nodiscard]] Result<SoundfontSet> parseZelda64BankSet(const N64SetImage& image, int sequenceId,
                                                       int fontFilter = -1);

// COLLECT the program uses of one decoded sequence. `bankSet` is the sequence's bank list in JSON order
// (the decomp `sound/sequences.json` entry for that sequence id; the engine indexes it REVERSED:
// `chan_setbank n` selects `bankSet[count-1-n]` and the default is `bankSet[0]`, docs/165 §10.7). The
// operand->bank resolution happens here so `N64ProgramUse::soundfont` is always a real bank id. `abi`
// supplies the operand ranges (`MmlAbi::drumListOperand`, `firstSyntheticWave`, `lastSyntheticWave`,
// `sfxListOperand`, `channelInstrumentSentinel`) — never a constant in this file.
//
// The walk consumes the N1 decoder's output as its contract says: an `MmlCommand` with kind
// `Instrument`/`FontInstrument` carries the raw operand in `args[0]`; `Soundfont` carries the raw bank
// operand in `args[0]`; a note command's key is `MmlCommand::key`. Everything else is ignored for bank
// purposes. A note whose key is -1 is counted (`notesWithoutKey`) and not turned into a use.
[[nodiscard]] N64ProgramUseList collectSm64ProgramUses(const MmlSequence& sequence, const MmlAbi& abi,
                                                       std::span<const int> bankSet);

// BUILD the PS1-ADPCM bank for exactly the uses the song needs (docs/167 §167.5). Every use gets one
// articulation (uses that are byte-identical share one), so the model's `0xA1` program numbers address
// the transcoded samples explicitly. A use that cannot be resolved is counted in `usesUnresolved`, named
// in `diagnostics`, and left with `modelProgram == -1`; the caller decides whether a song can play
// without it.
//
// An `OotSoundfont` set (and a `Sm64Ctl` set whose sample bytes are absent) is a named refusal until its
// parser lands; the only source this increment implements is the SM64 `.ctl`/`.tbl` pair.
[[nodiscard]] Result<N64BankBuild> buildN64Bank(const SoundfontSet& soundfonts,
                                                std::span<const N64ProgramUse> uses,
                                                const N64BankOptions& options = {});

// The report text for a build's encode-quality figure: `"n/a"` when no sample was measured, `">100 dB"` for
// the capped sentinel (`N64BankBuild::worstSnrCappedAt100`: every sample's round trip exceeded 100 dB; the
// legacy field carries 0.0), and the 6-decimal figure otherwise. One implementation so the bank's own
// diagnostic line and the importer's merged report cannot disagree, and so the sentinel can never print as
// "0.0 dB" (which reads as a broken sample).
[[nodiscard]] std::string n64SnrReportText(double worstSnrDb, bool anySampleMeasured, bool cappedAt100);

// THE SAMPLE-RATE -> PITCH LAW as one function (docs/167 §167.5.4, law corrected 2026-11-10), exposed so
// a test can pin the arithmetic rather than a fixture's rounding. The Player's pitch law is absolute
// (`AkaoBank::pitchFor`: a voice at key K consumes `44100 * 2^((K - unityKey + F/100)/12)` stored samples
// per second), the source engine's is `sourceRate * 2^((p - 39)/12)` (docs/165 §7.1), and the importer
// keeps the source's absolute key. A row stored at `storedRate` reproduces its recorded pitch when
// consumed at `storedRate`, hence
//
//     unityKey = 39 + 12 * log2(44100 / storedRate)          (39 = the source engine's pitch unity)
//
// The pre-fix law used `referenceKey 60 + 12*log2(storedRate/sourceRate)`, which is a constant 60 for
// native-rate storage: every sampled row played 21 semitones below its source key (and the wrong amount
// sharp/flat when resampled), measured against the USF oracle as "all instruments and drums sound wrong".
[[nodiscard]] double n64UnityKeyForStoredRate(double storedRate) noexcept;

// THE LOOP-PLAN FALLBACK LADDER, exposed for the diagnostic tests (docs/167 §167.5.5):
//   exact 28-sample grid -> (fallback) snap the loop start to the block grid at the source rate and report
//   the pitch residual -> (last resort) encode one-shot and drop the loop (named). A build NEVER leaves a use
//   unresolved because of this ladder; this seam lets a synthetic case exercise each rung without a ROM.
struct N64RowEncodeFacts {
  bool ok = false;
  bool looped = false;
  bool loopFitted = false;   // the exact grid refused; the block-grid snap encoded the loop
  bool loopDropped = false;  // both refused; the row is one-shot and the loop is not in the model
  int rateHz = 0;
  int loopResidualCents = 0;
  std::string note;          // the named fallback reason (empty when the exact grid solved)
  std::string error;         // set when even the last resort failed
};
[[nodiscard]] N64RowEncodeFacts encodeN64RowForTest(std::span<const std::int16_t> pcm,
                                                    std::int64_t loopStartSource, double sourceRate,
                                                    double targetRate);

// The N64 synthetic waves a model's operand range names. SM64 has four (0x80..0x83); Zelda64 has nine
// (0x80..0x88: sawtooth, triangle, sine, square, noise, bell, 8-pulse, 4-pulse, ASM noise; docs/166
// §7.2). `synthesiseSm64Wave` keeps the four-wave contract (an id outside 0x80..0x83 returns empty);
// `synthesiseN64Wave` covers 0x80..0x88 with deterministic approximations for the noise/bell/pulse
// shapes and is what the Zelda64 builder uses.
[[nodiscard]] std::vector<std::int16_t> synthesiseN64Wave(int wave);

// COLLECT the program uses of one decoded Zelda64 sequence. `fontIds` is the sequence's
// gSequenceFontTable list in JSON order (`AudioTables::sequenceFonts[seqId].fontIds`); the channel
// `font` operand maps REVERSED through it (docs/166 §7.4, decomp seqplayer.c:1352-1356):
//   realFontId = fontIds[numFonts - 1 - operand]
// so operand 0 selects the LAST list entry and operand numFonts-1 the first. The same operand law
// classifies the layer instrument (0..0x7D instrument, 0x7E font SFX list, 0x7F drums, 0x80..0x88
// synthetic waves, 0xFF channel-instrument sentinel) and `N64ProgramUse::soundfont` is always a REAL
// font id. SFX uses carry the engine's sfx id as the key: `(layerTransposition << 6) + semitone`
// (decomp seqplayer.c:918-923); the layer's `transpose` commands are tracked for it.
[[nodiscard]] N64ProgramUseList collectZelda64ProgramUses(const MmlSequence& sequence, const MmlAbi& abi,
                                                          std::span<const int> fontIds);

// BUILD the PS1-ADPCM bank for a parsed Zelda64 set (the OotSoundfont twin of the SM64 build). Same
// pipeline, envelopes converted by measured time: the envelope SCRIPT's attack/decay/sustain segment
// times are measured (delay units are the same 240 Hz unit the SM64 script uses, see the cpp), and the
// key-off release comes from `adsrDecayIndex` through the decomp's documented table law
// (decomp heap.c:34-56); docs/166 does not state that table, so the report names the law's origin and
// the per-index rows explicitly instead of hiding it. Uses the same slot/ARAM/report machinery.
[[nodiscard]] Result<N64BankBuild> buildZelda64Bank(const SoundfontSet& set,
                                                    std::span<const N64ProgramUse> uses,
                                                    const N64BankOptions& options = {});

// BUILD the PS1-ADPCM bank for a parsed CONKER `B1` bank (`conker.h`) — the third bank model. `uses` are
// the (instrument, key, velocity) sites the song sounds; a use is resolved with the player's own key +
// velocity search (`conkerLookupSound`), its wave is decoded with the shared VADPCM decoder and transcoded
// through the SAME encode/ARAM/envelope machinery as the other two models. `samples` is the bank's VADPCM
// store (bank 0x17 entry 2); it is read, never copied into the bank.
//
// The law that is Conker's own: a sound's pitch unity is its `keyBase` (+ `detune` cents), not the EAL
// machine's fixed unit 39 (`n_csplayer.c`: `cents = (key - keyMap.keyBase) * 100 + keyMap.detune`), and the
// source rate is the bank header's `sampleRate`. A sound whose key map is a SINGLE key takes a percussion
// program (`kPercussionProgramBase + key`, the played key selects it and does not transpose it); every other
// sound takes a melodic program 0..63. A song needing more than 64 melodic rows is a named refusal.
[[nodiscard]] Result<N64BankBuild> buildConkerBank(const ConkerBank& bank,
                                                    std::span<const std::uint8_t> samples,
                                                    std::span<const ConkerUse> uses,
                                                    const N64BankOptions& options = {});

// The SM64 synthetic waves, exposed because the tests pin their shape without a full import
// (docs/167 §167.5.1a: engine-generated waves are synthesised, not sampled). `wave` is the low id
// (0x80 = sawtooth, 0x81 = triangle, 0x82 = sine, 0x83 = square; docs/165 §7.3, `data.c:340-379`), and
// the returned one-cycle body is 168 samples at 44100 Hz (262.5 Hz, six PSX blocks) — the same
// construction the NDS PSG round uses (docs/121 §3.8). Empty for an id the model does not know.
[[nodiscard]] std::vector<std::int16_t> synthesiseSm64Wave(int wave);

}  // namespace akseq::codec::n64
