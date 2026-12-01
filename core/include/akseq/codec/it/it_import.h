// Akao Sequencer — Impulse Tracker (.it): the IMPORT driver (Module -> the FF7-shaped model).
//
// =============================================================================
// WHAT THIS IS
// =============================================================================
//
// The semantic heart of the .it support: `codec::it::Module` is the byte-level source (orders, patterns,
// instruments, samples, decoded PCM — see `it_module.h`), and this file turns it into the canonical song the
// rest of the project already plays:
//
//   * `codec::akao::Sequence` — every IT channel becomes one TRACK (up to 64, `kMaxModelTracks`), one note at a
//     time, with the IT timeline walked into absolute model ticks;
//   * `play::AkaoBank` — from `buildItBank` (`it_bank.h`): the module's native PCM and exact loop points in
//     `sourcePcm` for the IT software mixer, plus one PSX-ADPCM articulation per module sample for the PSX target
//     and the writer (docs/227);
//   * `config::InstrumentModel` — the Samples/Instruments tabs' model, also from `buildItBank`;
//   * `edit::NoteVelocities` — the user's per-note Velocity tab, filled from the volume column's Set Volume.
//
// The mapping decisions and their evidence are recorded in `docs/140-it-import.md`; the format authority is
// ITTECH.TXT plus the official 1990s source (https://github.com/herrnst/impulsetracker), which is what every
// per-tick law below is cited against. There is no IT player in this repository, so nothing here claims audio
// parity that was not measured — the corpus census in docs/140 is the evidence.
//
// =============================================================================
// THE TIMING LAW (one sentence, and the whole model follows)
// =============================================================================
//
// IT's tick is `2.5 / tempo` seconds and a beat (quarter note) is `60 / tempo` seconds, i.e. exactly
// **24 ticks per beat**. So the import sets `Sequence::ppqn = 24` and one MODEL TICK is one IT TICK; the model's
// BPM then equals the tracker's tempo and the Player's tempo law (period -> BPM -> seconds per tick) reproduces
// IT's wall-clock exactly. There is no time quantization: every note/effect lands on the IT tick it belongs to.
// The initial tempo and every `Txx` change are emitted as `0xE8` Tempo events (`edit::periodForBpm(bpm, 24)`);
// `Axx` (ticks per row) changes the WALK's row spacing and emits no event, because it does not change the BPM.
//
// =============================================================================
// WHAT IS BAKED, WHAT IS CARRIED, WHAT IS DROPPED
// =============================================================================
//
// BAKED (the model has no byte for it, so it is written as per-tick events):
//   * the volume envelope (25 points, sustain loop, normal loop, carry) -> `0xA3` Volume events, composed with
//     the note volume, sample global volume, instrument global volume, channel volume, global volume and the
//     note-fade component; the tracker's VOLUME column effects and tremolo compose into the same events;
//   * the pan envelope -> `0xAA` Pan events, composed with the channel/instrument/sample pan, pitch-pan
//     separation, pan slides and panbrello;
//   * the pitch envelope, vibrato, sample autovibrato, arpeggio and portamento -> `0xD8` Tuning (fine, 0.09375
//     semitone = 9.375 cents) plus `0xA4` PitchSlide (whole semitones) events;
//   * the volume/pitch/pan envelopes' sustain and loop points are evaluated per tick exactly as IT's
//     `UpdateEnvelope` does (linear interpolation between nodes, sustain holds until key-off, loop on/off).
//
// CARRIED (the model has an exact equivalent): tempo (`0xE8`), pan sets (`0xAA`), program changes (`0xA1` from
// the bank resolver), volume-column fine slides baked into the level, note spans as Note + Tie events.
//
// DROPPED, each one counted per class and NAMED in the diagnostics: `Zxx` filter/resonance and the IT 2.14
// filter envelope (no model equivalent), `Oxx`/`SAx` sample offset (the bank does not expose a start offset),
// NNA "continue"/"fade"/"note off" past notes (the model is one note per track, so the past note is cut — the
// one-note-per-track rule the user asked for), DCT/DCA, MIDI macros (`Zxx`, `SFx`), `S9x` surround, and the
// `S1x`/`S2x` S3M leftovers IT itself ignores.
//
// ARMING THE MODEL LFOs: 0xB4/0xB8/0xBC ARE used, by the user's 2026-10-24 ruling: "vibrato should be mapping
// to its own effect not baking to the pitch wheel (tremolo and vibrato should be their own effects with their
// own tabs which we should be able to wire to)". H/U vibrato becomes 0xB4/0xB5/0xB6, R tremolo becomes
// 0xB8/0xB9/0xBA and Y panbrello becomes 0xBC/0xBD/0xBE, all emitted at row boundaries by
// `syncNativeLfos`; the rack's Vibrato/Tremolo/Pan rows then exist and are editable, and the Player uses its
// own AKAO LFO path. `it_lfo_map.h` holds the one forward+inverse mapping (shared with the writer) and docs/140
// §4 records the laws and the documented approximations: the PSX vibrato depth is asymmetric (+2x/-1x) where
// IT's is symmetric, the sine form ramps in over three cycles, and the rate operand is a quantised divisor
// (6.25/code) - so the RATE and PEAK DEPTH are matched, not the shape. The sample autovibrato (a per-sample
// effect the corpus does not use) is still baked.
//
// =============================================================================
// NO REVERB
// =============================================================================
//
// Impulse Tracker has no reverb unit (the user's item 8). The imported sequence sets `reverbType = 0`, emits no
// `0xC2`/`0xC3` reverb-send events, and leaves `Sequence::snesEcho` absent.
//
// =============================================================================
// THE NOTE / EVENT LAYOUT (what the rest of the project reads)
// =============================================================================
//
// * one TRACK per IT channel that sounds, in ascending channel order, `VoiceKind::Melodic` unless the samples
//   it resolves to name themselves as drum/kit/percussion material;
// * every note is one `Category::Note` event whose `duration` is the note's SOUNDING span in ticks, followed by
//   `Category::Tie` events while the span exceeds one delta-time-table entry (the NDS import's scheme); the
//   Player's `NoteOff` lands at `tick + writtenTicksOfNote`, so `audibleTicksOfNote` and the audio agree;
// * events are sorted by (tick, rank), `Event::offset` = the event's index in the track (the NDS convention),
//   `Track::reachedEnd = true`, a `0xA0` End event closes every track;
// * a song loop is the canonical infinite pair: `0xC8` LoopStart at the loop tick and `0xCA` LoopAgain at the
//   jump tick, `Track::loops = true`, `loopPoint`/`loopEnd` = those events' offsets; the Player loops it;
// * `NoteVelocities` is keyed by (track, the note event's offset), set AFTER the offsets are assigned.
//
// =============================================================================
// CONTRACT
// =============================================================================
//
// Pure function of the `Module`: no file I/O, no UI, no globals (docs/83 §2). Fails only for a module that
// cannot be mapped at all (no order list / no patterns); everything recoverable is counted in the stats and
// named in the diagnostics. Deterministic output: no floating-point formatting, stable ordering, so a test can
// pin exact ticks.

#ifndef AKSEQ_CODEC_IT_IT_IMPORT_H
#define AKSEQ_CODEC_IT_IT_IMPORT_H

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_bank.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::it {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// --- THE TIMING LAW (see the header comment) ------------------------------------------------
inline constexpr int kItModelPpqn = 24;   // one model tick = one IT tick, model BPM = IT tempo
inline constexpr int kItTicksPerBeat = 24;

// --- LIMITS ---------------------------------------------------------------------------------
//
// The timeline walk is bounded so that a malformed or pathological module cannot exhaust memory. Each cap is
// also reported in the stats/diagnostics, so the corpus test can assert the caps never bind on real music.
inline constexpr int kItMaxTimelineTicks = 2500000;   // > 2 hours at 50 ticks/s; a real song is < 60k
inline constexpr int kItMaxRowsWalked = 524288;       // row visits across all orders (pattern-loop expansion)
inline constexpr int kItMaxOrderVisits = 4096;        // order positions walked before a jump is a loop
inline constexpr int kItPatternLoopCap = 1024;        // total SBx repeat expansions in one module
inline constexpr int kItMaxNoteTies = 512;            // ties per note before it is truncated (192-tick each)
inline constexpr int kItMaxBakedEventsPerTrack = codec::akao::kMaxEventsPerTrack;

// The volume-column Set Volume -> Velocity law (user item 7): IT 0..64 -> model 1..127, 127 when absent.
inline constexpr int kVoiceColumnFull = 64;
[[nodiscard]] constexpr int velocityForVolumeColumn(int volume) noexcept {
  if (volume < 0) return 127;
  const int clamped = volume > kVoiceColumnFull ? kVoiceColumnFull : volume;
  const int v = (clamped * 127 + 32) / 64;   // round to nearest
  return v < 1 ? 1 : (v > 127 ? 127 : v);
}

// THE LFO CLASSES the user's item 4 is about. Every site is counted in one of these, as
// armed / baked / dropped, so "all LFOs supported" is a number rather than an adjective.
enum class ItLfoClass : std::uint8_t {
  Vibrato = 0,      // Hxy/Uxy + the volume column's vibrato, S3x waveform
  Tremolo,          // Rxy, S4x waveform
  Panbrello,        // Yxy, S5x waveform
  Autovibrato,      // Sample::vibrato*, applied per note through the resolved sample
  Count
};

// One LFO class's tally.
struct ItLfoStat {
  int sites = 0;      // sites seen in the module (cells / notes / samples)
  int armed = 0;      // written as the model's own 0xB4/0xB8/0xBC LFO effect (the user's 2026-10-24 ruling)
  int baked = 0;      // written as per-tick pitch/volume/pan events (sample autovibrato only now)
  int dropped = 0;    // could not be represented at all (reported)
};

// ONE EFFECT CLASS's tally. `seen` counts occurrences in cells; carried/approximated/dropped count what
// happened to them. carried + approximated + dropped == seen for every class (asserted by the corpus test).
struct ItEffectStat {
  int seen = 0;
  int carried = 0;
  int approximated = 0;
  int dropped = 0;
};

// THE VOLUME COLUMN's command classes (ITTECH.TXT "Volume/panning": 0..64 set volume, 65..74 fine up,
// 75..84 fine down, 85..94 slide up, 95..104 slide down, 105..114 pitch down, 115..124 pitch up, 128..192
// pan, 193..202 tone porta, 203..212 vibrato depth).
enum class ItVolumeColumnClass : std::uint8_t {
  SetVolume = 0,
  FineVolumeUp,
  FineVolumeDown,
  VolumeSlideUp,
  VolumeSlideDown,
  PitchSlideDown,
  PitchSlideUp,
  SetPanning,
  Portamento,
  VibratoDepth,
  Count
};

// The effect-column letters. 'A'..'Z' map to 0..25; `S` subcommands get their own table because IT gives them
// sixteen independent meanings (waveforms, pattern delay/loop, note cut/delay, NNA, envelope switches).
inline constexpr int kItEffectLetters = 26;
inline constexpr int kItEffectSubcommands = 16;

struct ItImportStats {
  // THE SOURCE.
  int sourceChannels = 0;   // channels that carried at least one cell
  int sourceOrders = 0;     // order-list entries walked
  int patternsWalked = 0;   // distinct pattern play-throughs
  int rowsWalked = 0;       // row visits (pattern-loop repeats included)
  int sourceCells = 0;      // cells carrying anything at all
  int timelineTicks = 0;    // the mapped song length in IT/model ticks
  double sequenceSeconds = 0.0;  // the wall-clock length, integrated through the tempo map

  // THE MODEL.
  int keptTracks = 0;
  int droppedTracks = 0;        // channels that never sounded (same rule as the NDS import)
  int droppedChannels = 0;      // channels past `ItImportOptions::maxModelTracks`
  int notes = 0;                // Category::Note events emitted
  int ties = 0;                 // Category::Tie events emitted
  int emittedEvents = 0;        // every event written across all tracks
  int tracksTruncated = 0;      // tracks whose baked events hit kItMaxBakedEventsPerTrack

  // TIMELINE / CONTROL FLOW.
  int tempoEvents = 0;          // 0xE8 events (initial + Txx changes + tempo-slide steps)
  int speedChanges = 0;         // Axx (ticks per row) changes
  int loops = 0;                // infinite song-loop pairs emitted
  int patternLoops = 0;         // SBx repeats expanded
  int patternDelays = 0;        // S6x (ticks) + SEx (rows) sites
  int noteDelays = 0;           // SDx sites
  int noteCuts = 0;             // SCx sites
  int keyOffs = 0;              // note-off (255) cells
  int noteFades = 0;            // note-fade (253) cells
  int noteCutsColumn = 0;       // cut (254) cells
  int nnaContinuedNotes = 0;   // NNA 1 notes left to ring instead of cut (one-shot samples only)
  int invalidNotes = 0;          // note bytes outside 0..119 (diagnosed, ignored)
  int retriggersBaked = 0;      // Qxy retriggers written as repeated note events
  int arpeggioTicks = 0;        // Jxy ticks baked into pitch events
  int tremorSites = 0;          // Ixy (tremor: on/off gating, baked into the level)
  int channelVolumeEvents = 0;  // Mxx/Nxy channel-volume changes applied
  int globalVolumeEvents = 0;   // Vxx/Wxy global-volume changes applied
  int programSwitches = 0;      // 0xA1 events emitted
  int programNotes = 0;         // notes that emitted a program change
  // THE TRACKER FILTER (docs/221). `Zxx`/`SFx` are resolved through the module's own MIDI macro
  // configuration; these are the sites and the model events that came out of it.
  int filterZCommands = 0;      // Z cells seen
  int filterCutoffEvents = 0;   // 0xE1 model events emitted
  int filterResonanceEvents = 0;  // 0xE2 model events emitted
  int filterResets = 0;         // FA/FC/FF internal reset messages executed
  int filterNonFilterZ = 0;     // Z cells whose macro carries no filter message (MIDI/plugin only)
  int filterMacroUnresolved = 0;  // Z cells whose macro used a variable this program cannot resolve
  int filterInstrumentDefaults = 0;  // instruments whose IFC/IFR set bit was decoded into the model
  int filterEnvelopeInstruments = 0; // instruments whose pitch envelope is a filter envelope
  int instrumentEnvelopes = 0;  // instruments whose 25-point envelopes reached the model
  // GFF SLURS (the user's "if a note uses the GFF (full speed G) command that should be a note slur"): a note
  // cell with effect G + param 0xFF retunes the sounding voice with the canonical 0xCC SlurOn / 0xCD SlurOff
  // pair INSTEAD of a tone-portamento glide. `slurFallbacks` counts a GFF cell with no sounding note on its
  // channel (it becomes a normal note and is named in the diagnostics).
  int slurNotes = 0;
  int slurFallbacks = 0;

  // THE BAKED AUTOMATION.
  int volumeEvents = 0;         // 0xA3 Volume events
  int panEvents = 0;            // 0xAA Pan events
  int pitchSlideEvents = 0;     // 0xA4 PitchSlide events
  int tuningEvents = 0;         // 0xD8 Tuning events
  int expressionEvents = 0;     // 0xA8 Expression events (kept at 127; reserved)
  int volumeEnvelopeNotes = 0;  // notes whose volume envelope was baked
  int panEnvelopeNotes = 0;     // notes whose pan envelope was baked
  int pitchEnvelopeNotes = 0;   // notes whose pitch envelope was baked
  int fadeOutNotes = 0;         // notes whose NNA fade-out component was baked
  int adsrResets = 0;           // transparent/articulation ADSR re-statements after a program change

  // THE LFOs (user item 4).
  std::array<ItLfoStat, static_cast<std::size_t>(ItLfoClass::Count)> lfos{};

  // THE EFFECT COLUMN AND THE VOLUME COLUMN.
  std::array<ItEffectStat, kItEffectLetters> effects{};
  std::array<ItEffectStat, kItEffectSubcommands> subcommands{};
  std::array<ItEffectStat, static_cast<std::size_t>(ItVolumeColumnClass::Count)> volumeColumn{};

  // WHAT WAS REPORTED.
  int droppedEvents = 0;        // cells that produced nothing (every one is named in the diagnostics)
  int undefinedEffects = 0;     // effect bytes outside 1..26 (a corpus test hard failure when > 0)
  int approximatedEvents = 0;   // effects/notes that were represented approximately
  int clampedValues = 0;        // an operand outside its range was clamped (counted, reported)
  bool capsBound = false;       // any walk cap in this header actually bound

  int channelsDroppedByMute = 0;  // channels the module disables (header channel-muted bit)

  // The bank's own census, copied so `docs/140` and the shell's import report can quote it without holding the
  // whole `ItBankResult`. -1 when no bank was built.
  int bankPrograms = -1;
  int bankSamples = -1;
  int bankEncodedBytes = -1;
  int bankOctaveCopies = -1;
};

// THE OPTIONS. The defaults are the production values; the test target and the headless report narrow them.
struct ItImportOptions {
  // The model's track ceiling (0xA0.. this file never exceeds codec::akao::kMaxModelTracks).
  int maxModelTracks = codec::akao::kMaxModelTracks;
  // Build the PSX bank (`buildItBank`) as part of the import. The four stats above stay -1 when false; the
  // sequence is then mapped without program changes (every note keeps the track's program 0).
  bool buildBank = true;
  // Bake the envelopes/LFOs. False is for a test that wants the bare timeline; the production path is true.
  bool bakeAutomation = true;
  // Bake fast per-tick pitch with 0xD8 Tuning (see docs/140 §4); false writes only 0xA4 whole-semitone slides.
  bool finePitchBaking = true;
  // Emit a 0xA0 End event and set `Track::reachedEnd` (always on in production; a test may want the bare list).
  bool appendEnd = true;
  // Drop a channel whose notes all landed on muted/disallowed channels instead of keeping an empty track.
  bool dropEmptyTracks = true;
  // The bank build's options (only read when `buildBank`).
  ItBankOptions bank{};
};

// THE RESULT. Every field the driver adapter copies is here, named as `driver::ImportedSong` names it.
struct ItImport {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;
  config::InstrumentModel instrumentModel;
  edit::NoteVelocities velocities;
  std::string songName;    // the module's 26-byte song name
  std::string versionText; // "IT 2.15" / "OpenMPT 1.29" (from itVersionText)
  ItImportStats stats;
  std::vector<std::string> diagnostics;  // ordered English text; every dropped class is named here
  bool hasBank = false;      // true when buildItBank produced articulations
  std::string bankLabel;     // English description ("Impulse Tracker sample bank (N programs, M octave copies)")
  std::string error;         // "" when ok (kept so a caller can move the result without an exception)
  [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// THE IMPORT. `module.header.useInstruments == false` (sample mode) is handled: the instrument column is then a
// sample number, there are no instrument envelopes and the bank derives one melodic instrument per sample.
//
// The diagnostics are also reachable as `result.diagnostics`; `stats` is the counted form of the same facts.
[[nodiscard]] Result<ItImport> importIt(const Module& module, const ItImportOptions& options = {});

// The IT effect letter as text ("A".."Z"), never null. Exposed for the tests and the report's effect table.
[[nodiscard]] const char* itEffectName(int letter) noexcept;

}  // namespace akseq::codec::it

#endif  // AKSEQ_CODEC_IT_IT_IMPORT_H
