// Akao Sequencer — Standard MIDI File (SMF) import, the two-stage target-aware pipeline (docs/153).
//
// STAGE 1 — ANALYSIS. `analyzeMidiFile` parses the file and reports what it contains: per-channel programs
// and controllers, the RPN/NRPN calibration the file sets for itself, tempo/meter/marker maps, loop points
// and the features with no representation. The MIDI import modal shows this, and the user chooses policies.
//
// STAGE 2 — CONVERSION. `importMidiFile` converts with those policies (docs/153 §153.3). Its existing
// signature stays as a convenience wrapper for callers that do not analyse first; the default choices
// reproduce the merged mode exactly (velocity baked into Expression, the ramp detector on, CC1 dropped),
// which is what the regression tests pin.
//
// The parser is strict: Format 2 and SMPTE division are rejected, truncated chunks fail, and a partial
// import is never reported as success (docs/143 §2).

#ifndef AKSEQ_MIDI_MIDI_IMPORT_H
#define AKSEQ_MIDI_MIDI_IMPORT_H

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::midi {

// ---------------------------------------------------------------------------
// The user's choices (docs/153 §153.3). Defaults are "Match current behaviour": they reproduce today's
// merged import for the same target, so an old caller that constructs default options imports byte for byte
// what it imported before. The modal's Recommended preset changes them.
// ---------------------------------------------------------------------------

enum class MidiEffectChoice : std::uint8_t {
  Native = 0,  // use the target driver's own effect where the capability table allows it
  Baked,       // bake the movement into levels/notes (today's behaviour)
  Off,         // drop it
};

struct MidiLevelChoice {
  enum class Law : std::uint8_t {
    RampDetector = 0,  // today's run detector: dense one-directional streams become fades
    OneToOne,          // every controller change becomes its own set command
    SingleSet,         // only the last value before a note onset matters
  };
  Law law = Law::RampDetector;
  std::int32_t rampGapTicks = 48;  // the docs/143 §4 run law, exposed so the modal can show/edit it
  int rampMaxStep = 24;
  int rampMinEvents = 3;
};

struct MidiPitchChoice {
  // Native = one 0xA4 over the detected gesture's length (driver slide); Baked = stepwise instant A4+D8
  // changes (today's behaviour).
  MidiEffectChoice how = MidiEffectChoice::Baked;
  int minSlideTicks = 2;  // a monotone gesture shorter than this is treated as an instant change
  int minSlideSemitones = 1;
};

struct MidiVibratoChoice {
  MidiEffectChoice how = MidiEffectChoice::Off;  // today CC1 is dropped
  enum class DelayMode : std::uint8_t {
    Detected = 0,  // delay in ticks measured from each note-on to the modulation onset
    Zero,          // vibrato from the note start; the controller sets the depth
    Custom,        // `customDelay` ticks
  };
  DelayMode delayMode = DelayMode::Detected;
  int customDelay = 0;
  bool depthFollowsController = true;  // emit B5 at CC1 changes instead of one fixed depth
  bool useRpn5DepthRange = true;       // scale CC1 through the file's RPN 5 value (GM default ±50 c)
  enum class RateSource : std::uint8_t {
    Detected = 0,  // derive the rate from an oscillating CC1 stream
    Controller,    // use GM2 CC76 when the file carries it
    Default,       // the target's sine default
  };
  RateSource rateSource = RateSource::Detected;
};

struct MidiRepeatChoice {
  MidiEffectChoice how = MidiEffectChoice::Baked;  // today the duplicated bars stay written out
  enum class Scope : std::uint8_t { WholeSong = 0, PerTrack, Both };
  Scope scope = Scope::Both;
  int minPasses = 2;
  int minBars = 1;
  bool exactOnly = true;
  bool preferFileMarkers = true;
};

struct MidiLayoutChoice {
  enum class Mode : std::uint8_t {
    KeepCurrentAllocation = 0,  // today: one new track per overlapping note per channel, up to 64
    VoiceLeading,               // the docs/153 §153.5 splitter
  };
  Mode mode = Mode::KeepCurrentAllocation;
  enum class Overflow : std::uint8_t {
    Consolidate = 0,  // pack non-overlapping tracks into free ones (consolidateTracks), report drops
    KeepAndWarn,      // keep the notation; the export limit dialog deals with it later
    Steal,            // drop the lowest-priority notes to fit the target's voice budget
  };
  Overflow overflow = Overflow::Consolidate;
  bool consolidate = true;
  int maxTracksOverride = 0;  // 0 = the target's own format ceiling
};

struct MidiPatchChoice {
  enum class Source : std::uint8_t {
    CurrentDocument = 0,  // the loaded song's bank/instrument definitions (today)
    SoundFont,            // an SF2 file imported as the session's sound library (docs/153 §153.7)
    GmOnly,               // match the GM definitions only
  };
  Source source = Source::CurrentDocument;
  std::string sf2Path;
  // HOW THE REPORT NAMES THE CATALOGUE ACTUALLY IN FORCE (docs/160). The importer receives a resolved
  // `InstrumentModel` and cannot know whether it came from the output driver's catalogue file, a loaded
  // SoundFont or the standard GM numbering - so the caller fills this in and the patch report prints it.
  // That is the line a user needs to tell "the FF7 catalogue matched GM 73 to program 46" from "there was
  // no catalogue, so the GM number was written as the program". Empty means the caller did not say; the
  // report then falls back to its old generic wording.
  std::string catalogLabel;
};

// AUTO-SLUR (docs/153 §153.11k, the user's 2026-11-04 Cloud Smiles request): MIDI has no slur state, so
// the converter INFERS the driver's 0xCC/0xCD slur for each source track that is one legato voice (the
// strings, brass and winds) and never for a chordal or overlapping part (the piano, the harp). Auto is
// the default because the inference is the whole point of the option; Off leaves the file's own CC 68
// legato as the only slur source.
enum class MidiAutoSlur : std::uint8_t {
  Auto = 0,  // infer slur runs on monophonic legato source tracks (reported per part)
  Off = 1,   // write no inferred slur; the file's own legato controllers still map as before
};

struct MidiImportChoices {
  MidiLevelChoice levels;
  MidiPitchChoice pitch;
  MidiVibratoChoice vibrato;
  MidiEffectChoice tremolo = MidiEffectChoice::Off;
  MidiEffectChoice panLfo = MidiEffectChoice::Off;
  MidiEffectChoice depthSlides = MidiEffectChoice::Off;
  MidiEffectChoice sustainPedal = MidiEffectChoice::Baked;
  MidiEffectChoice legato = MidiEffectChoice::Baked;
  MidiAutoSlur autoSlur = MidiAutoSlur::Auto;
  MidiEffectChoice adsr = MidiEffectChoice::Off;
  MidiEffectChoice tuning = MidiEffectChoice::Baked;
  MidiEffectChoice aftertouch = MidiEffectChoice::Off;
  MidiEffectChoice portamento = MidiEffectChoice::Off;
  MidiEffectChoice reverb = MidiEffectChoice::Native;
  MidiRepeatChoice repeats;
  MidiLayoutChoice layout;
  MidiPatchChoice patches;
  // Markers, cues, text and lyric events go into `Sequence::markers` (editor data; docs/153 §153.3).
  // Default FALSE keeps the convenience wrapper byte-for-byte compatible with the old importer, which
  // dropped them; the modal's Recommended preset turns it on.
  bool importMarkers = false;
};

// Which output driver the imported song is aimed at. Empty means "unknown": the merged default
// (velocity baked into Expression, ramp detection on). docs/143 §3.
struct MidiImportOptions {
  std::string targetDriverId;
  MidiImportChoices choices;
};

// ---------------------------------------------------------------------------
// Stage 1: the analysis the modal shows (docs/153 §153.2).
// ---------------------------------------------------------------------------

struct MidiChannelAnalysis {
  int channel = 0;
  int notes = 0;
  int programChanges = 0;
  int bankMsb = 0;
  int bankLsb = 0;
  int program = -1;  // resolved model program, -1 when no Program Change was seen
  std::string programName;
  bool programResolved = false;
  int bendEvents = 0;
  int bendMin = 8192;
  int bendMax = 8192;
  int bendLast = 8192;
  int bendSemitones = 2;  // RPN 0; GM's default is 2 semitones
  int modulationDepthCents = 50;  // RPN 5; GM's default is 50 cents
  int fineTuneCents = 0;          // RPN 1 (signed)
  int coarseTuneSemitones = 0;    // RPN 2 (signed)
  int sustainEvents = 0;
  int channelPressureEvents = 0;
  int polyPressureEvents = 0;
  int modulationEvents = 0;  // CC 1
  // Peak notes sounding at once on this channel (paired note-on/off spans). The dialog compares the file's
  // peak with the target's voice budget before the user commits (docs/153 §153.5).
  int peakNotes = 0;
  int nrpnVibratoRate = -1;   // GM2 NRPN 0x0108, -1 = not set
  int nrpnVibratoDepth = -1;  // GM2 NRPN 0x0109
  int nrpnVibratoDelay = -1;  // GM2 NRPN 0x010A
  // CC 1 modulation shape (docs/153 §153.3), from the shared detector: what the modal shows and what the
  // converter maps. `constant` means it is already on at the first note (driver delay 0); otherwise
  // `delayTicks` is the median onset offset. `rateHz` is non-zero only for a real oscillation.
  bool vibratoDetected = false;
  bool vibratoConstant = false;
  int vibratoDelayTicks = 0;
  int vibratoDelaySpread = 0;
  double vibratoRateHz = 0.0;
  double vibratoDepthCents = 0.0;
  int vibratoRampCount = 0;
  // Pitch-bend gestures the detector found in this channel's bend stream: the modal offers the driver's
  // own pitch slide only when at least one exists (docs/153 §153.3).
  int pitchSlideCount = 0;
  // CC 68 (legato footswitch) events: the legato mapping is offered only when the file uses it.
  int legatoEvents = 0;
  int ccCounts[128] = {};     // how many times each controller appears on this channel
};

struct MidiTempoPoint {
  std::int32_t tick = 0;
  double bpm = 120.0;
};

struct MidiMeterPoint {
  std::int32_t tick = 0;
  int numerator = 4;
  int denominator = 4;
};

struct MidiTextItem {
  std::int32_t tick = 0;
  std::uint8_t type = 0;  // the meta type: 0x01 text, 0x05 lyric, 0x06 marker, 0x07 cue
  std::string text;
};

struct MidiLoopPoint {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::string kind;  // "marker", "cc111", "cc116"
};

struct MidiDroppedFeature {
  std::string feature;
  int count = 0;
  std::string reason;
};

struct MidiAnalysis {
  std::string songName;
  int format = 0;
  int division = 0;
  int declaredTracks = 0;
  int foundTracks = 0;
  int noteCount = 0;
  int activeChannels = 0;
  // Peak notes sounding at once across all channels: the minimum voice count the target needs.
  int peakNotes = 0;
  std::int32_t lastTick = 0;
  double estimatedSeconds = 0.0;
  std::vector<MidiChannelAnalysis> channels;  // active channels only, in channel order
  std::vector<MidiTempoPoint> tempoChanges;
  std::vector<MidiMeterPoint> meterChanges;
  std::vector<MidiTextItem> texts;
  std::vector<MidiLoopPoint> loopPoints;
  std::vector<MidiDroppedFeature> dropped;
  // Deterministic English diagnostic lines, one per decision class, for the report pane and `--report`.
  std::vector<std::string> lines;
};

// Parse and analyse a MIDI file without converting it. Returns false and fills `error` on any structural
// problem. `targetDriverId` selects the capability summary lines (empty = unknown target).
bool analyzeMidiFile(const std::string& path, const config::InstrumentModel& model,
                     const std::string& targetDriverId, MidiAnalysis& out,
                     std::string* error = nullptr);

// ---------------------------------------------------------------------------
// Stage 2: conversion.
// ---------------------------------------------------------------------------

struct MidiImportResult {
  codec::akao::Sequence sequence;
  // Filled only when the target keeps per-note velocity (the Impulse Tracker writer's input).
  edit::NoteVelocities velocities;
  // Deterministic diagnostics, one line per decision class (docs/143 §9).
  std::vector<std::string> report;
  std::string songName;  // first track-name meta event, empty when the file has none
  // What the chosen policies actually did, one line per family (docs/153 §153.2). Empty for the
  // convenience wrapper, which uses the defaults.
  std::vector<std::string> applied;
};

// Import a Standard MIDI File (.mid, Format 0 or 1, or a RIFF-wrapped .rmi) into the canonical model.
// Returns false and fills `error` on any structural problem — a partial import is never reported as
// success.
bool importMidiFile(const std::string& path, const config::InstrumentModel& model,
                    const MidiImportOptions& options, MidiImportResult& out,
                    std::string* error = nullptr);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_IMPORT_H
