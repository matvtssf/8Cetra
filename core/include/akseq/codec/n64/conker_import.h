// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64): the canonical-model import.
//
// WHAT THIS IS. The second tier of the Conker round: a decoded compact sequence (`conker.h`) and the
// game's `B1` bank become the canonical `codec::akao::Sequence` plus a transcoded PS1 bank, exactly the
// shape `importN64Set` produces for the EAL family, so the Player, the editor, the hub and the N64
// renderer all work on it with no second path.
//
// THE MAPPING IS A TRANSLATION, NOT A RE-LABEL. The source is a compact MIDI dialect and its player's
// laws are the game's own (`n_csplayer.c` / `n_cspctrl.c` / `n_seqplayer.c`, read as a GUIDELINE):
//
//   * TIMING. `uspt = tempo / division` microseconds per tick; a note sounds `uspt * duration`. Every
//     sequence in the corpus writes its tempo at tick 0, so the player's 488 us/tick default is never
//     audible. The model's grid is 48 ticks per quarter (`codec::akao::kPpqn`) and the corpus's divisions
//     are 384 and 480, both exact multiples of 48, so a source tick maps to `round(tick * 48 / division)`
//     with no drift. Tempo points become the FF7 `0xE8` period `round(BPM * 214.998204)`
//     (`akao_effect_map.h`), the same conversion the N64 MML and NDS imports use.
//   * NOTES. A note-on's key and its var-length duration are the note's key and gate; the model's note
//     byte carries a pitch class and one of eleven durations, so a longer gate is the note plus a chain of
//     Ties (the shared ladder, `codec::akao::deltaTimeTable`).
//   * INSTRUMENTS. A program change reloads the channel's instrument: `instIndex = (instmajor << 7) +
//     programByte` (CC32 is the major), and it also RESETS the channel's pitch and copies the instrument's
//     volume, pan, priority and bend range into the channel. The engine starts every channel on instrument
//     1 (`__n_initFromBank`), so a note before any program change uses instrument 1. Every note's
//     (instrument, key, velocity) resolves to a bank SOUND through the player's own key + velocity search,
//     and the sound becomes the model's `0xA1` program at that note.
//   * VELOCITY. The engine's voice gain is linear in velocity (`(tremelo * velocity * envGain) >> 6`), so
//     the model's `0xA8 Expression` carries `round(127 * v/127)` (linear, NOT the N64 EAL square law) and
//     is emitted only when it changes.
//   * PITCH BEND. `cents = bendRange * ((msb << 7 | lsb) - 8192) / 8192`, applied to every sounding voice
//     and to every later note: the Player's two PERSISTENT registers `0xC0 Transpose` + `0xD8 Tuning` (the
//     carrier the N64 MML import settled on, 128 tuning units per octave) hold it.
//   * VOLUME / PAN / REVERB / SURROUND. CC7 -> `0xA3 Volume`; CC10 -> `0xAA Pan` (both 0..127 with 64
//     centre on both sides); CC91 -> `0xC2 ReverbOn` + `0xEA ReverbDepth` on the Player's 10240 full-wet
//     scale; CC65's surround bit has no model home and is counted; CC33/34/35 (the per-voice low-pass) are
//     counted AND carried in the result's effect table, which is the Effects tab's material.
//   * LOOPS. The track-local `0x2E`/`0x2D` pair becomes the song loop: one `0xC8 LoopStart` + `0xCA
//     LoopAgain` (or `0xC9 LoopUntil` when the source's pass count is finite) on every kept track.
//
// WHAT IS COUNTED AND NAMED, NOT CARRIED (the N64/NDS report contract): priority, sustain pedal, the
// engine's notify messages, the MP3 trigger pair (the streamed-voice catalogue is a separate feature), the
// aux-bus select, the channel fades (never used by this corpus) and any controller the dispatch table does
// not define. Every class appears in `diagnostics` when non-zero and nowhere is a controller silently
// dropped.
//
// This module is a pure function of its inputs: no file I/O, no UI, no globals (docs/83 section 2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_mp3.h"
#include "akseq/codec/n64/n64_bank.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

// `n64_import.h` includes THIS header (it carries `ConkerFxUsage` as a member), so the conversion at the end is
// declared against a forward declaration rather than including it back.
struct N64Import;

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// ONE (instrument, key, velocity) the song sounds, and the bank sound it selects. `sound` is
// `conkerLookupSound`'s answer (-1: the bank has no sound for it and the engine plays silence).
struct ConkerImportUse {
  int instrument = 0;
  int key = 0;
  int velocity = 0;
  int sound = -1;
};

// One note's site, in the walk's own order: which use it resolved to (or -1).
struct ConkerNoteSite {
  int track = 0;       // the model track index
  int noteOrdinal = 0; // index among that track's notes
  int useIndex = -1;
};

// ONE TRACK'S EFFECT STATE as the song leaves it, plus how often each class moved: the Effects tab's
// per-track material (`conker.h`'s law table). Values are the game's own units (volume/pan 0..127,
// cutoff 0..127 with 64 centre, smoothing 0..63, send 0..127).
// ONE FILTER MOVE, at the tick the song states it (CC33/CC34). The AUDIO needs the timeline, not just the final
// state: `Rock Solid` sweeps the cutoff through the sequence, which is the whole point of the lane.
struct ConkerFilterMove {
  std::int32_t tick = 0;
  int channel = 0;   // the source channel the move belongs to
  int cc33 = 0;      // the resonance amount (0 = the filter is switched OFF; Q = amount/10 in the engine's law)
  int cc34 = 64;     // the cutoff, KEY-TRACKED: 64 puts the corner on the sounding note
  int cc35 = 0;      // the smoothing (time constant), counted for now
};

struct ConkerPriorityMove {
  std::int32_t tick = 0;
  int channel = 0;   // source channel (0..15)
  int priority = 5;  // CC 16 priority (0..255; higher protects voice during stealing)
};

struct ConkerFxTrack {
  int track = 0;
  int volume = 127;
  int pan = 64;
  int priority = 5;
  int reverbSend = 0;
  bool surround = false;
  bool filterEnabled = false;
  int filterResonance = 0;   // the CC33 amount: the engine derives the 2-pole Q from it (amount/10)
  int filterCutoff = 64;
  int filterSmoothing = 0;
  int instrument = 1;
  int volumeSites = 0;
  int panSites = 0;
  int bendSites = 0;
  int reverbSites = 0;
  int filterSites = 0;
  int surroundSites = 0;
};

// The song's whole effect usage: the summed counts (the report) and the per-track rows (the tab).
struct ConkerFxUsage {
  std::vector<ConkerFxTrack> tracks;
  // WHICH SOURCE CHANNEL EACH MODEL TRACK CAME FROM. The import SPLITS a channel across several model tracks
  // when its notes overlap, so anything that maps a model track back to its channel state (the audio's filter
  // events, the Effects tab) must use this rather than the track's own index.
  std::vector<int> modelTrackChannel;
  // THE FILTER AUTOMATION, in tick order, per channel: what makes the filter AUDIBLE.
  std::vector<ConkerFilterMove> filterTimeline;
  // CC 16 priority changes in tick order per source channel, wired into dynamic voice stealing.
  std::vector<ConkerPriorityMove> priorityTimeline;
  int volumeSites = 0;
  int panSites = 0;
  int bendSites = 0;
  int reverbSites = 0;
  int filterEnableSites = 0;
  int filterCutoffSites = 0;
  int filterSmoothingSites = 0;
  int surroundSites = 0;
  int sustainSites = 0;
  int prioritySites = 0;
  int fxBusSites = 0;
  // WHICH AUX BUS THE SONG SELECTS (CC92): the driver's channels name the bus their send feeds (xBusValue),
  // so a song that only ever names bus 0 must NOT be given bus 1's echo - the modelling error that made every
  // song sound like an echo sitting on the mix. -1 = the song never selects one (use bus 0).
  int fxBusValue = -1;
  int fxBusOnes = 0;
  int mp3Sites = 0;
  int notifySites = 0;
  int fadeSites = 0;
  int unmappedSites = 0;
  int reverbDepthMin = 0;
  int reverbDepthMax = 0;
  int cutoffMin = 64;
  int cutoffMax = 64;
};

// ONE STREAMED VOICE the sequence asked for (`conker_mp3.h`). The trigger is a CC26/27 pair in the
// sequence; the audio is a bank-0x16 MP3 the import decoded once and carried as a bank row + a note at
// `triggerTick`. `carried` is false when the caller supplied no stream for this resource, and `why`
// names the reason.
struct ConkerStreamedVoice {
  int resource = -1;
  int major = 0;                // the CC27 value in force when CC26 fired
  int minor = 0;                // the CC26 value (resource = major * 100 + minor)
  int triggerSourceTick = 0;
  int triggerTick = 0;          // model ticks (48 ppqn)
  double triggerSeconds = 0.0;  // the game's own song time at the trigger
  double durationSeconds = 0.0; // decoded stream length
  double gateSeconds = 0.0;     // what the note actually holds (clip end or next trigger)
  int modelTrack = -1;          // the model track the vocal note lives on
  int program = -1;             // the 0xA1 program whose bank row is the vocal sample
  int articulation = -1;        // the bank row index
  int pcmSamples = 0;
  int sampleRate = 0;
  bool carried = false;
  bool cutByNextTrigger = false;
  std::string why;
};

struct ConkerImportStats {
  // ---- the source side ----
  int sourceTracks = 0;
  int sourceNotes = 0;
  int sourceTempos = 0;
  int sourceLoopPairs = 0;
  int sourceDivision = 0;
  // ---- the model side ----
  int tracks = 0;
  int notes = 0;
  int ties = 0;
  int emittedEvents = 0;
  int tempoEvents = 0;
  int volumeEvents = 0;
  int panEvents = 0;
  int expressionEvents = 0;
  int reverbSendEvents = 0;
  // VOICE pans written per note: the game's `__vsPan` (seqplayer.c) adds the SOUND's own `samplePan` to the
  // channel's pan, so a voice's pan byte is not its channel's and each differing note needs its own point.
  int voicePanEvents = 0;
  // NOTES WHOSE GATE THE GAME MATCHES FIFO: a retriggered (channel, key) is released by the i-th
  // note-off of that pair, not by its own (seqplayer.c __lookupVoice matches head-first over a
  // tail-appended list), so a short hit can ring for the length of an older note.
  int fifoRegatedNotes = 0;
  int programChanges = 0;
  int bendCarryEvents = 0;
  int velocityZeroNotes = 0;   // a note-on with velocity 0 is a note-off in this dialect
  int unresolvedNotes = 0;     // no bank sound matched (instrument, key, velocity)
  int suppressedNotes = 0;     // a final key outside 0..127
  int shortGates = 0;          // notes whose wanted gate is below the model ladder's 4-tick floor
  int voicesCreated = 0;       // model tracks the voice split produced (one per simultaneous voice)
  int clippedForTrackCap = 0;  // notes a voice had to shorten because the model ran out of tracks
  int loopStartTick = -1;      // the song loop, in model ticks (-1: none)
  int loopEndTick = -1;
  int loops = 0;               // tracks carrying the 0xC8/0xCA pair
  double sequenceSeconds = 0.0;
  // ---- the streamed MP3 voices ----
  int mp3Triggers = 0;         // CC26 triggers in the sequence
  int mp3StreamsResolved = 0;  // triggers whose resource had a supplied stream
  int mp3StreamsMissing = 0;   // triggers naming a resource the caller did not supply
  int mp3StreamsFailed = 0;    // streams supplied but not decodable
  int mp3ClipsCarried = 0;     // notes emitted on the vocal track
  int mp3BankRows = 0;         // synthetic bank rows appended for vocal samples
  int mp3Notes = 0;            // notes the vocal track carries
  int mp3Tracks = 0;           // 1 when at least one vocal note was emitted
  long long mp3PcmSamples = 0; // decoded mono frames carried
  // True when the sequence's first loop section ended before a later vocal trigger, so the single
  // loop the model can carry would hide the rest of the phase-based song. The import then omits the
  // song loop and plays the linear timeline so every vocal trigger is reachable; named in diagnostics.
  bool mp3PhaseLoopBypassed = false;
  // ---- the bank ----
  bool bankBuildAttempted = false;
  bool bankBuilt = false;
  int bankUses = 0;
  int bankUsesResolved = 0;
  int bankUsesUnresolved = 0;
  int bankArticulations = 0;
  int bankSamples = 0;
  int bankSourceSampleBytes = 0;
  int bankEncodedSampleBytes = 0;
  int bankLoopedSamples = 0;
  int bankLoopFitSamples = 0;
  int bankLoopDropSamples = 0;
  double bankWorstSnrDb = 0.0;
  bool bankWorstSnrCappedAt100 = false;
  bool bankFitsAram = true;
  // The source's own voice ceiling (`maxVoices = 0x2C`, `n_csplayer.c`): the renderer sizes its pool by
  // it the way the N64 MML import carries OoT's 24.
  int notePoolSize = 44;

  std::vector<std::string> diagnostics;
  void note(std::string text);
};

// THE COMPACT-SEQUENCE FAMILY'S OWN WORDS AND DEFAULTS. The mapping below is the SDK compact-sequence player's
// (`csplayer.c`), and Conker's `n_csplayer.c` is that player with Rare's additions - so a game that ships the
// SDK player untouched reads through the SAME import with its own names and its own two defaults. GoldenEye 007
// (`goldeneye.h`) is that game: its engine starts every channel on the FIRST NON-NULL instrument
// (`__initFromBank`), not on instrument 1, and its three music players hold 0x10 voices each. Null keeps
// Conker's values.
struct ConkerFamilyProfile {
  const char* gameName = nullptr;      // "GoldenEye 007"
  const char* versionText = nullptr;   // "GoldenEye 007 (N64 compact MIDI)"
  const char* bankName = nullptr;      // the bank label's prefix: "GoldenEye B1 bank"
  const char* sourceName = nullptr;    // the report's source sentence: "GoldenEye 007 compact sequence"
  int notePoolSize = 44;               // the engine's voice ceiling
  int defaultInstrument = 1;           // the instrument a channel plays before its first program change
  // THE FAMILY'S MIX HEADROOM (2026-11-28): multiplied into the renderer's master volume. GoldenEye's mix
  // sums 24 full-scale voices with no headroom of its own: at the engine's default 0.5 master, 31.47% of the
  // samples of "Intro Eye" sat at full scale (measured, 25 s), and a clipped mix has no note tails left. 0.8
  // brings that song to 0.40 master: 0% clipped, RMS 0.131, which is the USF oracle's own 0.137 (re-measured
  // after the FIFO note-off fix restored the tails; the first calibration, 0.12, was 6 dB too quiet because it was
  // taken against a render that still clipped).
  double mixHeadroom = 1.0;
};

struct ConkerImportOptions {
  bool bakeVelocity = true;
  bool mergeEmptyTracks = true;
  // Build the transcode bank. False maps the MODEL only (the corpus census and any caller that wants the
  // timing without paying 100 sample transcodes per song); the result then has hasBank == false and no
  // 0xA1 programs are emitted, exactly like a degraded bank build.
  bool buildBank = true;
  int targetReverbType = 4;  // the preset a carried send plays through (the N64 MML import's default)
  N64BankOptions bank{};
  std::string songLabel;
  // WHICH Sequence blob of the set image to import (`importConkerSequenceSet`): the S1 order, so 0 is the
  // first compact sequence. Out of range is a named refusal.
  int sequenceIndex = 0;
  // THE MODEL'S TRACK CEILING for the voice split: the canonical model has `kMaxModelTracks` (64) tracks, and
  // a channel whose notes overlap needs one track per simultaneous voice. A song that would need more has the
  // overflowing voices' previous notes CLIPPED (counted, `clippedForTrackCap`) rather than dropped.
  int maxTracks = codec::akao::kMaxModelTracks;
  // Null: Conker's own words and defaults. A sibling game that ships the SDK player states its own.
  const ConkerFamilyProfile* family = nullptr;
  // How the set's B1 bank file writes its pointers (`conker.h`). Conker's is the Rare encoding; the SDK's own
  // bank file is plain, and its ONE control blob is then read as the external blob too.
  ConkerBankPointers bankPointers = ConkerBankPointers::RareEncoded;
  // FOLLOW THE TRACK-LOCAL LOOPS (`expandConkerLoops`, `conker.h`) before mapping: the song the engine PLAYS,
  // with every counted loop expanded and every pattern loop unrolled to the song loop, instead of the linear
  // stream. False keeps Conker's own route, which reads the stream linearly.
  bool expandLoops = false;
  // Compact sequence header layout (`Standard16` vs Banjo-Tooie's `BanjoTooie32` up to 32 tracks).
  ConkerSequenceLayout sequenceLayout = ConkerSequenceLayout::Standard16;
  // THE STREAMED MP3 VOICES (bank 0x16) the generation step carried into the set image. Empty when the
  // caller has no stream bank: the CC26/27 trigger pair is then still counted and named as not carried.
  std::span<const ConkerMp3Blob> mp3Streams{};
  bool importStreamedAudio = true;
};

struct ConkerImport {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;
  N64NativeBank nativeBank;
  ConkerImportStats stats;
  ConkerFxUsage fx;
  // THE LOOPS THE EXPANSION FOLLOWED (`options.expandLoops`); its defaults when it did not run.
  ConkerLoopFacts loopFacts;
  std::vector<ConkerImportUse> uses;
  std::vector<ConkerNoteSite> noteSites;
  std::vector<N64TranscodedSample> samples;
  std::vector<codec::akao::SourceInstrument> instrumentRows;
  std::vector<int> programArtIds;
  std::vector<ConkerStreamedVoice> streamedVoices;
  akseq::edit::NoteVelocities velocities;
  std::string bankLabel;
  std::string versionText;  // "Conker BFD (N64 compact MIDI)"
  std::string gameName;
  bool hasBank = false;
};

// Import one decoded compact sequence with its bank. Refusals (a named Result error, no half import):
// a zero division, an empty sequence (no active track). A BANK-BUILD fault is a degraded VALUE with the
// model intact: `hasBank == false`, `bankLabel` names the reason and the note programs are not emitted.
[[nodiscard]] Result<ConkerImport> importConkerSequence(const ConkerSequence& sequence,
                                                        const ConkerBank& bank,
                                                        std::span<const std::uint8_t> samples,
                                                        const ConkerImportOptions& options = {});

// The same, from the sequence's own bytes (decodes first; the decoder's refusals pass through).
[[nodiscard]] Result<ConkerImport> importConkerSequence(std::span<const std::uint8_t> sequenceBytes,
                                                        const ConkerBank& bank,
                                                        std::span<const std::uint8_t> samples,
                                                        const ConkerImportOptions& options = {});

// THE SET-IMAGE IMPORT: the route the `n64` driver and the UI open route both use. It reads the set's
// `ConkerControl` (the inflated `B1` graph), `Soundfont` (external bank data) and `SampleBank` (VADPCM store)
// blobs, decodes the chosen Sequence blob and runs the same mapper as the single-sequence entry points.
// Refusals: no such blobs (the set is not a Conker set - named), an out-of-range `sequenceIndex`, the
// bank parser's or the decoder's own named codes.
[[nodiscard]] Result<ConkerImport> importConkerSequenceSet(const N64SetImage& set,
                                                          const ConkerImportOptions& options = {});
[[nodiscard]] Result<ConkerImport> importConkerSequenceSet(std::span<const std::uint8_t> setImageBytes,
                                                          const ConkerImportOptions& options = {});

// A SOUND FROM THE BANK'S INSTRUMENT 0 (the game's sound-effect list) as a one-note document.
//
// THE KEY-MAP SEARCH DOES NOT APPLY HERE, and that is measured, not assumed: instrument 0's 1,762 records
// carry degenerate key maps (`velocityMin 0, velocityMax 0, keyMin 1, keyMax 0`), so NO (key, velocity) pair
// matches any of them - the game's effect engine selects a sound by INDEX (`alSndpPlay`), not by note. The
// row therefore states the sound index directly, and the document's note is `keyBase` (the sound's own unity
// key, so it plays at its recorded rate).
struct ConkerSoundImportOptions {
  int sound = 0;         // the bank's flat sound index (instrument 0's list is its first 1,762 records)
  int velocity = 127;
  int gateTicks = 48;
  bool buildBank = true;
  N64BankOptions bank{};
  int targetReverbType = 4;
  std::string songLabel;
  // THE NOTE THE DOCUMENT PLAYS, when the FAMILY states its own pitch law. -1 (the default) keeps the sound's
  // keyBase, which is the sequence player's law (`cents = (key - keyBase)*100 + detune`, so a note at keyBase
  // plays the sample detuned by `detune`). GoldenEye 007's EFFECT engine is a different machine (`snd.c`):
  // `alCents2Ratio(keyBase*100 + detune - 6000)` - keyBase 60 is the recorded rate and the -6000 is the
  // engine's `DEFAULT_SETUP_PITCH_SHIFT` - so the caller passes the note key that reproduces that rate
  // (`n64_sfx.h`'s `N64SfxRow::pitchKey`, measured 2026-11-28). This is a CALLER's law, not a default:
  // Conker's effects keep the sequence-player reading until its own engine is measured the same way.
  int noteKey = -1;
  // THE SOUND'S OWN WET FRACTION (0..127), when the family carries it: GoldenEye's `snd.c` sends
  // `(keyMax & 0x0F) * 8` through the AL aux bus. -1 (the default) writes no reverb event.
  int reverbSend = -1;
};

[[nodiscard]] Result<ConkerImport> importConkerSound(const ConkerBank& bank,
                                                     std::span<const std::uint8_t> samples,
                                                     const ConkerSoundImportOptions& options);

// THE EFFECTS TAB'S TEXT, from the same data the tab draws: the song's measured effect usage (per track, with
// the site counts) and, when the caller has the ROM, the game's own aux-bus parameters. Deterministic English
// lines, one per fact - the report convention every other module uses, so a headless check can pin what the tab
// is supposed to show before any widget exists.
[[nodiscard]] std::string conkerFxReport(const ConkerFxUsage& usage, const ConkerFxParameters* reverb);

// CONVERT a Conker import into the family-wide `N64Import` every consumer reads (the `n64` driver, the hub
// adoption funnel, the Sound Effects tab). One implementation, used by BOTH the set-image route and the SFX
// route, so the two cannot produce different shapes.
void fillN64ImportFromConker(N64Import& out, ConkerImport&& in);

// ============================================================================================================
// THE COMPACT-SEQUENCE WRITER (2026-11-28, docs/222 §7)
// ============================================================================================================
//
// The canonical model back to the SDK's compact byte stream (`conker_write.cpp`). The N64 output driver's MML
// dialect cannot express this family, and an export of an EDITED Conker/GoldenEye document needs a real encoder;
// this is it. The doc comment in the implementation states the format and the conversion law; what a caller has
// to know:
//
//   * WARNING: `channelOfTrack` is the import's own model-track -> source-channel map
//     (`ConkerFxUsage::modelTrackChannel`). The model is monophonic per track while a compact track is not, so a
//     song whose import split one channel across several tracks (GoldenEye's "Dam": 33 model tracks from 15
//     channels) can only go back through that map. Without it, model track i becomes channel i, and a document
//     with more than 16 tracks is a named refusal instead of a guess.
//   * the written division is `options.compactDivision` (384 for this family) and compact ticks are model ticks
//     times `options.tickScale` (8), so timing is exact at 48 ppqn.
//   * THE RESULT IS NOT CLAIMED BYTE-IDENTICAL TO THE SOURCE, and cannot be: the model has already been through
//     the voice split, the expression bake and the tie ladder. The contract is `decode → model` equivalence -
//     the same notes at the same ticks, the same controls, the same song loop - which the gate checks, and the
//     report counts every class the dialect cannot express.
struct ConkerWriteOptions {
  int compactDivision = 384;   // the family's division (GoldenEye: 384 on all 59 sequences)
  int tickScale = 8;           // model ticks per compact tick (48 ppqn * 8 = 384)
  int bendRangeCents = 200;    // the bank's bend range (GoldenEye's one instrument states 200)
  int maxTracks = 16;          // the dialect's channel ceiling (documentation; the array is kConkerMaxTracks)
};

struct ConkerWriteReport {
  int tracks = 0;           // channels written
  int mergedTracks = 0;     // model tracks folded into them
  int notes = 0;            // note-ons written
  int ties = 0;             // ties folded into a note's duration
  int rests = 0;            // rests folded into a delta
  int programChanges = 0;
  int volumeEvents = 0;     // 0xA3 -> CC7
  int panEvents = 0;        // 0xAA -> CC10
  // VOICE pans written per note: the game's `__vsPan` adds the SOUND's `samplePan` to the channel's pan
  // (`seqplayer.c`), so a bank whose sounds state their own placement needs one Pan point per differing note.
  int voicePanEvents = 0;
  int reverbEvents = 0;     // 0xEA -> CC91
  int derivedEvents = 0;    // 0xC2 (implied by its 0xEA) and other events that need no byte
  int tempoEvents = 0;
  int bends = 0;
  int loopTracks = 0;       // channels carrying the loop pair
  int droppedEvents = 0;    // every class the dialect cannot carry (each one named in `diagnostics`)
  std::vector<std::string> diagnostics;
};

[[nodiscard]] Result<std::vector<std::uint8_t>> writeConkerSequence(const codec::akao::Sequence& model,
                                                                    const std::vector<int>* channelOfTrack = nullptr,
                                                                    const ConkerWriteOptions& options = {},
                                                                    ConkerWriteReport* report = nullptr);

}  // namespace akseq::codec::n64
