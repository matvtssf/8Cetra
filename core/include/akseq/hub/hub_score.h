// Akao Sequencer — the neutral hub score, schema v0 (docs/154, docs/156 increment 3).
//
// The hub is the intermediate the ordered H2+ work projects every source through: source ticks + tempo and
// meter maps (never seconds-only, docs/154 D-hub-1), pitch as MIDI note + cents, levels as 0..1, namespaced
// instrument/sample ids, typed effect lanes in physical units, and a per-(target, family, field) fidelity map
// written by the planner. This module is the schema's home: the C++ types plus the deterministic JSON
// writer/reader that every adapter and the later `.8CT` HUB0 chunk will use.
//
// SCOPE OF INCREMENT 3: the schema and its serialisation, with a round-trip and strict failure tests. It does
// NOT write any source adapter yet (H2a..H2d are the next increments) and no product code path reads a hub
// score. Every field's comment states its unit; a field that a source cannot fill is `null` in JSON and
// `std::optional` (or a `has_*` flag) here — never a fabricated default.

#ifndef AKSEQ_HUB_HUB_SCORE_H
#define AKSEQ_HUB_HUB_SCORE_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::hub {

// SCHEMA V1 (docs/189 P2, 2026-11-13) added hub PROGRAM IDENTITY: `HubProgramChange` on every track. The
// writer emits v1; the reader keeps accepting v0, because a `.8CT` file written before the bump must still
// open — a v0 document simply has no program list.
inline constexpr int kHubSchemaVersion = 1;
inline constexpr int kHubOldestReadableSchemaVersion = 0;

struct HubProvenance {
  std::string sourceDriver;     // "ff7", "ff5", "midi", "it", ... ("" when unknown)
  std::string sourceName;       // display title only
  std::string sourceContainer;  // the file the native anchor came from ("" when unknown)
  std::string decodedAt;        // ISO-8601 local time of the projection, informational
  bool nativeAnchor = false;    // this score's native projection is byte-faithful for the source
};

struct HubTempoPoint {
  std::int32_t tick = 0;
  double bpm = 120.0;
};

struct HubMeterPoint {
  std::int32_t tick = 0;
  int numerator = 4;
  int denominator = 4;  // the actual denominator (4, 8, ...), not the power of two
};

enum class HubLoopKind : std::uint8_t { None = 0, Infinite = 1, Counted = 2 };
[[nodiscard]] const char* hubLoopKindName(HubLoopKind kind) noexcept;
[[nodiscard]] std::optional<HubLoopKind> hubLoopKindFromName(const std::string& name);

struct HubLoop {
  HubLoopKind kind = HubLoopKind::None;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  int executions = 1;  // meaningful only for Counted
};

struct HubTiming {
  int ticksPerQuarter = 48;  // THE SOURCE'S base (docs/154 D-hub-1)
  std::int32_t lengthTicks = 0;
  std::vector<HubTempoPoint> tempoMap;
  std::vector<HubMeterPoint> meterMap;
  HubLoop loop;
};

struct HubNote {
  std::int32_t startTick = 0;
  std::int32_t durationTicks = 0;
  double pitch = 60.0;  // MIDI note + cents (60.5 = +50 cents)
  double velocity = 1.0;  // 0..1; 1 = the source's default
  // THE SOURCE CONNECTS THIS NOTE TO THE PREVIOUS ONE WITHOUT A NEW ATTACK (a slur/legato span). A target that
  // renders notes literally would retrigger, which is audibly wrong for every driver whose slur is a real
  // pitch-continuous voice; an export can instead extend the previous note and move the pitch. Schema v1 gained
  // it as an optional field: a document written before it reads as `false` (no claim), never as a parse error.
  bool slurred = false;
};

// A PROGRAM CHANGE (schema v1, docs/189 P2): the track switches to `program`'s instrument at `tick`. The AKAO
// model already carries this as a `0xA1` Control event with one operand byte; the hub stored NO assignment at
// all in v0, only the instrument LIBRARY (`HubInstrument`), which is why a hub could not yet drive playback's
// instrument choice. `instrumentId` matches a `HubInstrument::id` when the projection could resolve it (empty
// when the bank was not supplied); `program` is the source model's own number (-1 = only the id is known, e.g.
// a source that has ids but no numeric program).
struct HubProgramChange {
  std::int32_t tick = 0;
  int program = -1;
  std::string instrumentId;
};

enum class HubLevelParam : std::uint8_t { Volume = 0, Expression = 1, Pan = 2, ReverbSend = 3 };
[[nodiscard]] const char* hubLevelParamName(HubLevelParam param) noexcept;
[[nodiscard]] std::optional<HubLevelParam> hubLevelParamFromName(const std::string& name);

struct HubControlPoint {
  std::int32_t tick = 0;
  HubLevelParam param = HubLevelParam::Volume;
  double value = 1.0;    // volume/expression/reverb 0..1, pan -1..1
  int fadeTicks = 0;     // >0: a ramp over this many ticks
};

// The typed effect lanes. Each carries only what the source can state, in physical units.
struct HubVibrato {
  std::int32_t tick = 0;
  int delayTicks = 0;
  double rateHz = 0.0;     // 0 = no oscillation measured (depth automation only)
  double depthCents = 0.0; // peak-to-peak
  int shape = 0;           // source form index (0 = sine, 1 = triangle)
  bool freeRunning = false;  // true when phase anchors to lane start rather than resetting per note
  int fadeTicks = 0;       // >0: linear depth ramp from 0 to depthCents over fadeTicks after delayTicks
};

// THE CAPCOM SNES TREMOLO (LFO $1A type 1). depthDb is the attenuation at the LFO trough (peak is
// nominal, VGMTrans's TremoloGainMode::NoBoost); rateHz is the tremolo frequency (twice the vibrato
// step, per CapcomSnesDefinitions.h kTremoloBaseHz = 2 * kLfoStepHz).
struct HubTremolo {
  std::int32_t tick = 0;
  double rateHz = 0.0;
  double depthDb = 0.0;
  int shape = 0;
  bool freeRunning = true;
};

struct HubPanLfo {
  std::int32_t tick = 0;
  double rateHz = 0.0;  // 0 = no oscillation (off / depth only)
  double depth = 0.0;   // normalized +- pan swing (0..1 around track pan)
  int shape = 0;        // FF7/AKAO LFO form index (9 = triangle)
};

struct HubPitchSlide {
  std::int32_t tick = 0;
  std::int32_t durationTicks = 0;
  double endPitch = 60.0;  // MIDI note + cents
};

struct HubAdsrLane {
  std::int32_t tick = 0;
  double attackSeconds = 0.0;
  double decaySeconds = 0.0;
  double sustainLevel = 0.0;  // 0..1
  double releaseSeconds = 0.0;
  bool exponentialAttack = false;
  double sustainDecaySeconds = 0.0;  // >0: S-DSP SR/PSX sustain-decrease exponential decay from sustainLevel to silence
  bool linearRelease = false;  // true for N64 constant-slope linear key-off release (default false = exponential GAIN/SPU)
};

// THE TRACK'S RESONANT LOW-PASS (2026-11-28). Every source in this project that has a filter states these two
// quantities and a target must apply both, so this is the CENTRAL statement of the lane - Impulse Tracker's Zxx
// cutoff and resonance, and Conker's CC34/CC33 per-voice low-pass:
//
//   * the CUTOFF is `cutoffHz` when the source states a frequency (a tracker's Zxx), and `cutoffSemitones` when it
//     is KEY-TRACKED - Conker's law, `n_csplayer.c`: `filterPitch = 440 * 2^((cents/100 + CC34 - 64)/12)`, where
//     64 puts the corner exactly on the sounding note. A consumer resolves the key-tracked form per voice.
//   * the RESONANCE is normalized 0..1 (`play::ResonantFilter::resonanceForQ` converts a source's own Q).
//   * `enabled` is false when the source SWITCHES THE FILTER OFF, which is not the same statement as "cutoff
//     fully open" - Conker's CC33 = 0 disables it, and a bypassed filter must be bit-transparent.
struct HubFilterPoint {
  std::int32_t tick = 0;
  double cutoffHz = 0.0;
  double cutoffSemitones = 0.0;
  double resonance = 0.0;
  bool enabled = false;
  int fadeTicks = 0;
};

// THE TRACK'S NOTE-ALLOCATION PRIORITY (2026-12-18, docs/200 §200.17). The N64 (EAD AudioSeq) driver
// gives every channel two priorities: `notePriority` (set by `notepri` low nibble / `setnotepriority`;
// default 3) carried by a sounding note, and `someOtherPriority` (high nibble; default 1) the note takes
// when it is released/decaying. The note pool's allocator steals a voice only when its priority is strictly
// lower than the incoming note's, so a low-priority instrument's release tails are the recycling pool and a
// higher-priority melody is protected. A lane point states both values from its tick on; an empty lane
// means the source stated no priority and the engine keeps its own default.
struct HubPriorityPoint {
  std::int32_t tick = 0;
  int priority = 3;         // the channel's notePriority while a note is sounding
  int releasePriority = 1;  // the priority a released (decaying) note carries
};

struct HubTrack {
  int id = 0;
  std::string name;  // empty when the source has none; never invented
  // "melodic" or "percussion". A percussion track's note keys are events, not pitches (docs/40 §3, the AKAO
  // model's own VoiceKind), so a target projection must not transpose or re-pitch them as melodic notes.
  std::string voiceKind = "melodic";
  std::vector<HubNote> notes;
  // THE TRACK'S PROGRAM TIMELINE (schema v1, docs/189 P2): which instrument the track is sounding at which
  // tick. Schema v0 carried the instrument library but no assignment, so a hub could not say which instrument
  // a note uses — the missing link for hub-driven playback and for a target renderer's instrument choice.
  std::vector<HubProgramChange> programs;
  std::vector<HubControlPoint> controls;
  std::vector<HubVibrato> vibratos;
  std::vector<HubTremolo> tremolos;
  std::vector<HubPanLfo> panLfos;
  std::vector<HubPitchSlide> slides;
  std::vector<HubAdsrLane> envelopes;
  // THE RESONANT LOW-PASS lane (HubFilterPoint below).
  std::vector<HubFilterPoint> filters;
  // THE NOTE-ALLOCATION PRIORITY lane (HubPriorityPoint above).
  std::vector<HubPriorityPoint> priorities;
  // AKAO full-length-note (legato) mode (0xD0 on FF7, FE 1A on FF8): suppresses the -2 tick gate cut.
  bool legatoMode = false;
  std::int32_t endTick = 0;
};

struct HubRegion {
  int lowKey = 0;
  int highKey = 127;
  std::string sample;  // namespaced sample id
  double volume = 1.0;
  // THE SOURCE'S OWN PITCH MULTIPLIER for this region (a frequency ratio; 1.0 = the sample at its root key). The
  // GameCube JAS drum table's `Pmap` +0x08 is the measured source (docs/194 §194.7); other adapters leave it 1.0.
  // The engine applies it to the playback step AFTER the key has selected the region, so it never changes which
  // drum/sample a key picks.
  double pitchRatio = 1.0;
  std::optional<double> pan;     // -1..1; null = inherit the track
  std::optional<int> reverb;     // 0/1; null = inherit
  // THE REGION'S VELOCITY WINDOW, 0..127, FULL RANGE BY DEFAULT (2026-12-01).
  //
  // A JAudio instrument can split ONE key range into velocity LAYERS: several waves for the same keys, selected by
  // how hard the note was played (`GcVelocityRegion::baseVelocity` is the layer's upper bound, the previous layer's
  // is its floor — the same "chain ordered by bound" shape key regions use). Until this round the projection kept
  // only the first layer and said so, so a velocity split was a source fact lost before any writer saw it, and both
  // the SF2 export and the MIDI file were flat by construction.
  //
  // A region with the FULL range is what every hub written before this field has, and JSON writes the two numbers
  // only when they differ from it, so an old document stays byte-identical and an old reader sees one layer.
  int velocityLow = 0;
  int velocityHigh = 127;
};

struct HubDrumRecord {
  int key = 35;
  std::string sample;
  int relUnityKey = 60;
  int volume = 100;
  std::optional<double> pan;
  std::optional<int> reverb;
};

struct HubInstrument {
  std::string id;    // namespaced by the producing adapter
  std::string name;
  enum class Kind : std::uint8_t { Melodic = 0, Drum = 1 } kind = Kind::Melodic;
  int gmBank = -1;
  int gmPatch = -1;
  std::vector<HubRegion> regions;
  std::vector<HubDrumRecord> drumRecords;
  // THE INSTRUMENT'S OWN PITCH-LFO (docs/246 §246.2): the Rare compact-sequence families' ALInstrument
  // vibrato oscillator. Per NOTE: it restarts at every note-on of this instrument, after delaySeconds, as a
  // sine at rateHz with a peak-to-peak swing of depthCents. Zero rate/depth = the instrument has none (and
  // every pre-existing bank reads so). A source VALUE the bank states, not a track command: it belongs to
  // the instrument, hence here rather than in HubTrack::vibratos.
  double vibratoRateHz = 0.0;
  double vibratoDepthCents = 0.0;  // peak-to-peak
  double vibratoDelaySeconds = 0.0;
};

struct HubSampleLoop {
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  bool repeat = false;
};

struct HubSample {
  std::string id;  // namespaced
  std::string name;
  std::string encoding;  // "psx_adpcm", "pcm_s16", "brr", "it_sample"
  std::uint32_t sampleRate = 44100;
  int rootKey = 60;
  int tuneCents = 0;
  // The size of the sample in its SOURCE encoding, when the source states it; 0 = unknown. The budget
  // projection (docs/156 increment 9) refuses to estimate a target footprint from a missing size rather than
  // inventing one.
  std::uint32_t encodedBytes = 0;
  HubSampleLoop loop;
  std::string dataRef;  // e.g. "embedded:0" for the `.8CT` blob, "" when not stored
  // Source articulation stored rate (e.g. N64 22050 Hz when PSX ADPCM bank folds rate shift into rootKey).
  // 0 when same as sampleRate; used so key-tracked filter base keys recover the driver's physical keyBase.
  std::uint32_t storedRateHz = 0;
};

struct HubFidelityEntry {
  std::string target;
  std::string family;
  std::string field;  // "*" for the whole family
  std::string support;  // "native" | "translated" | "approximated" | "baked" | "dropped"
  std::string reason;
};

// THE S-DSP ECHO, when the source is a Super Famicom AKAO driver (docs/154, the model's own SnesEchoState).
// It is a per-song effect, not a track lane, so it lives on the score. Physical units where the hardware
// states them: the delay is the EDL 16 ms unit, the feedback is the raw signed 8-bit EFB register (the
// hardware stores it signed; masking it to 0..127 turned a decaying echo into a growing one), the volume is
// EVOL 0..127 normalised to 0..1, and the FIR coefficients are the eight signed registers as written.
struct HubEchoVolumePoint {
  std::int32_t tick = 0;
  double volume = 0.0;  // EVOL magnitude 0..1 (same unit as HubEchoState::volume)
};
struct HubEchoState {
  bool enabled = false;              // FLG echo-write enable (bit 5 CLEAR means enabled)
  int delayUnits16Ms = 0;            // EDL, 0..15
  int feedbackSigned = 0;            // EFB, raw signed 8-bit
  double volume = 0.0;               // EVOL magnitude 0..127 -> 0..1
  // SIGNED PER-CHANNEL EVOL: negative means that channel's wet return is phase-inverted.
  double volumeLeft = 0.0;
  double volumeRight = 0.0;
  bool volumeSplit = false;
  std::array<int, 8> fir{};
  std::uint8_t routingMask = 0;      // EON: bit v = voice v sends to the echo
  std::string source;                // diagnostic provenance, never invented for a source that has none
  // ECHO VOLUME AUTOMATION (2026-12-19): the SNES drivers' `$F2 EchoVolume` / `0xEA ReverbDepth` events
  // rewrite EVOL mid-song. A Player has always followed those cues (snesEcho_.setVolumeFromDepth); the hub
  // carried only the static snapshot volume, so the native S-DSP engine could not. Empty = static `volume`.
  std::vector<HubEchoVolumePoint> volumePoints;
};

// THE S-DSP NOISE GENERATOR STATE (docs/254, the Super SNESMOD driver).
//
// One 15-bit LFSR is shared by all eight voices; NON ($3D) selects which voices output it instead of their
// BRR sample, and FLG.NCK ($6C bits 0..4) gives the one clock.  The SNESMOD Snapshots store no live DSP
// registers (their block is all zeros), so the state is driven only by the decoded commands:
//   S09       noise ON for the current voice    (NON bit set)
//   S0A       noise OFF for the current voice   (NON bit clear)
//   S0B/S0C   noise ON / OFF for all voices     (NON = $FF / $00)
//   S1x/S2x   noise clock x / x+16              (FLG.NCK)
// The voice mask bits are the S-DSP voice slots, which for the fixed-slot S-DSP session are the plan
// track ids.  An absent state means the source stated no noise routing (every other family).
struct HubNoiseMaskPoint {
  std::int32_t tick = 0;
  std::uint8_t voiceMask = 0;
};
struct HubNoiseClockPoint {
  std::int32_t tick = 0;
  std::uint8_t clock = 0;  // FLG.NCK, 0..31
};
struct HubNoiseState {
  std::uint8_t voiceMask = 0;  // initial NON
  std::uint8_t clock = 0;      // initial FLG.NCK (0 = generator stopped)
  std::vector<HubNoiseMaskPoint> maskPoints;
  std::vector<HubNoiseClockPoint> clockPoints;
};

// THE S-DSP PMON ROUTING STATE (docs/254, Super SNESMOD S05-S08).
//
// PMON ($2D) is one bit per voice: bit v makes voice v's pitch follow voice v-1's output (bit 0 is
// ignored).  The SNESMOD snapshots store no live DSP registers, so S05-S08 are the only source:
//   S05       PMON ON for the current voice     (bit set)
//   S06       PMON OFF for the current voice    (bit clear)
//   S07/S08   PMON ON / OFF for all voices      (PMON = $FF / $00)
// The bits are the fixed S-DSP voice slots, the same voice ids as the noise state.  Absent = the source
// stated no pitch-modulation routing.
struct HubPitchModMaskPoint {
  std::int32_t tick = 0;
  std::uint8_t voiceMask = 0;
};
struct HubPitchModState {
  std::uint8_t voiceMask = 0;  // initial PMON
  std::vector<HubPitchModMaskPoint> maskPoints;
};

struct HubScore {
  int schemaVersion = kHubSchemaVersion;
  HubProvenance provenance;
  HubTiming timing;
  // TRUE WHEN THE SOURCE ENGINE'S VELOCITY-TO-GAIN LAW IS THE SQUARED ONE (N64 EAD AudioSeq: OoT/MM/SM64
  // `velocitySquare = (vel/127)^2`, docs/166 §4.6). `HubNote::velocity` always stays the musical 0..1 velocity
  // byte/127 so MIDI/SF2 exports keep the source accent; the rendering engine applies this law when it turns
  // the velocity into a voice gain. False = linear (Conker's compact engine and every other source's default).
  bool velocitySquared = false;
  std::optional<HubEchoState> echo;  // null when the source has no S-DSP echo (every PlayStation source)
  // null when the source states no S-DSP noise routing (every family except SNESMOD today)
  std::optional<HubNoiseState> noise;
  // null when the source states no S-DSP PMON routing
  std::optional<HubPitchModState> pitchModulation;
  std::vector<HubTrack> tracks;
  std::vector<HubInstrument> instruments;
  std::vector<HubSample> samples;
  std::vector<HubFidelityEntry> fidelity;
};

// Deterministic pretty JSON (two-space indent, stable order). On failure `error` gets one sentence.
[[nodiscard]] std::optional<std::string> hubScoreToJson(const HubScore& score,
                                                        std::string* error = nullptr);
// Strict reader: rejects an unknown schema version, wrong types, missing required fields, unknown enum names,
// trailing garbage and truncated input. Every rejection names the JSON path.
[[nodiscard]] std::optional<HubScore> hubScoreFromJson(const std::string& json,
                                                       std::string* error = nullptr);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_HUB_SCORE_H
