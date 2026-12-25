// Akao Sequencer — the MIDI/SF2 export's own target (docs/205).
//
// THE USER'S LAW, 2026-11-16: "The output midi/sf2 should not be baked from individual output drivers, but from
// the main central hub format that the internal import from uses." So this module reads `hub::HubScore` and
// nothing else: the notes and their velocities, the program timeline, the key/velocity regions and samples, the
// typed effect lanes and the ADSR lanes all come from the one document every input driver already projects
// into. A source family is never asked for a second, export-shaped model, and a driver cannot be "supported by
// the exporter" in isolation - if its hub projection is right, its export is right.
//
// WHAT LANDS IN THE MIDI FILE
//   * notes at the hub's own ticks, with the hub's velocity as MIDI velocity (1..127);
//   * program changes from the hub's program timeline; percussion on channel 10 and in SF2 bank 128, with the
//     SAME patch numbers on both sides (a kit whose preset number disagrees with the program change is the
//     TP "wrong voice samples" failure);
//   * pitch: fractional hub pitches (cents) and pitch slides through the pitch wheel at a configurable range;
//     a slide that leaves the range is clamped and counted, never silently dropped;
//   * vibrato: either CC1 modulation (a depth ramp that spends the lane's delay fading in, with the LFO rate
//     baked into the SF2 as Hz) or the LFO sampled into pitch-wheel events;
//   * slurs (HubNote::slurred) as a pitch-wheel move on the still-sounding note instead of a retrigger;
//   * level lanes as General MIDI controllers: volume CC7, expression CC11 (also the destination for volume
//     fades when the option is on), pan CC10, reverb send CC91, vibrato depth CC1.
//
// WHAT LANDS IN THE SF2 FILE
//   * one preset per hub instrument, in the document's own patch space, melodic in bank 0 and drum kits in
//     bank 128;
//   * one instrument zone per hub key region, with the region's sample, attenuation, pan, tuning and root key;
//     a key-selected kit piece sounds at unity (the JAS/GM law: the KEY picks the piece, it does not transpose
//     it), which is the other half of the TP octave failure;
//   * the ADSR lane in force for that preset's notes, baked as the SF2 volume envelope (attack/decay/sustain/
//     release), sampled per note so automation inside the song becomes separate presets instead of being lost;
//   * the vibrato LFO's rate in Hz (freqModLFO) when modulation mode is chosen, so CC1's depth ramp runs at the
//     song's own speed.
//
// The plan (`HubExportPlan`) is built once and used by BOTH writers, which is what makes the pair agree.

#ifndef AKSEQ_EXPORT_HUB_EXPORT_H
#define AKSEQ_EXPORT_HUB_EXPORT_H

#include "akseq/hub/hub_score.h"
#include "akseq/sf2/sf2_export.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::play {
struct AkaoBank;
}

namespace akseq::exporter {

// HOW THE SONG'S VIBRATO REACHES THE TARGET. The user named both: "the user can choose to have modulation be
// used for vibrato LFO commands (where the delay would be utilized, the modulation depth would fade in the same
// way as it would in the sequence.. LFO speed would be baked as Hz into the SF2), or they can have the pitch LFOs
// baked into the pitch wheel."
enum class VibratoBake : std::uint8_t {
  Modulation = 0,  // CC1 depth ramp + freqModLFO baked into the SF2
  PitchWheel = 1,  // the LFO itself sampled into pitch-wheel events (exact depth and shape)
};
[[nodiscard]] const char* vibratoBakeName(VibratoBake bake) noexcept;
[[nodiscard]] std::optional<VibratoBake> vibratoBakeFromName(const std::string& name);

// HOW THE MIDI FILE'S TRACKS ARE LAID OUT (the user's 2026-12-03 request, extended to four choices).
//
//   Off              one MTrk per source track; past fifteen melodic parts the extra tracks wrap onto the same
//                    channels (nothing is dropped, but a single VST/SoundFont instance sees controller and
//                    notational interference).
//   PackIdle         split every melodic track into its sounding phrases and pack them in time onto a minimal
//                    set of MIDI tracks/channels, restating the instrument, level and bend state at each
//                    handoff so the previous phrase's controllers never bleed into the next. Songs that already
//                    fit keep their own tracks where possible (the previous slot is reused first).
//   MatchVolumePan   one MIDI track/channel per instrument AND mix (Volume, Expression, Pan timelines and pan
//                    LFOs). Tracks that share an instrument and an identical mix merge and keep their panning;
//                    tracks that pan or ride level differently stay separate.
//   SameInstrument   one MIDI track/channel per distinct instrument. Panning is dropped (two merged parts would
//                    otherwise fight over CC10) and the report states how much was omitted.
enum class ConsolidationMode : std::uint8_t {
  Off = 0,
  PackIdle = 1,
  MatchVolumePan = 2,
  SameInstrument = 3,
};
[[nodiscard]] const char* consolidationModeName(ConsolidationMode mode) noexcept;
[[nodiscard]] std::optional<ConsolidationMode> consolidationModeFromName(const std::string& name);

struct MidiSf2ExportOptions {
  VibratoBake vibrato = VibratoBake::Modulation;
  // THE PITCH-WHEEL RANGE, in semitones. Written as the RPN 0 value at each melodic channel's start and used
  // to scale every bend this module emits, so a player that honours RPN reproduces the exported pitch exactly.
  double pitchBendRangeSemitones = 12.0;
  // Slurs become a bend on the still-sounding note instead of a new note-on. Off: a slurred hub note retriggers.
  bool slursToPitchWheel = true;
  bool bakePitchSlides = true;
  // Bake the hub ADSR lane in force at each note into the SF2 preset that note selects.
  bool envelopesIntoSf2 = true;
  // The hub's velocity is the source's own accent; off writes a flat 100 like a channel that carries none.
  bool translateVelocity = true;
  // PERCUSSION ON MIDI CHANNEL 10 (the owner, 2026-12-01: "using channel 10 for drum mapping should be an optional
  // setting in the midi export modal, the problem is of course some games might use multiple drum maps and that would
  // be a problem").
  //
  // ON (the default): every percussion track is routed to MIDI channel 10 and all its kits merge into ONE preset, with
  // each distinct piece re-keyed from 36 upward (see `assignDrumPiece`). That is what a General MIDI player expects,
  // and it is why a second kit cannot keep its own program - channel 10 has no per-track program on a real GM device.
  //
  // OFF: percussion stays on its own track channels as ordinary melodic presets in bank 0, one per source kit, with
  // the source's own keys and pitches. Several kits then coexist (the multiple-drum-map case), at the cost of GM
  // players not recognising the part as percussion - which is exactly why this is a setting and not a decision.
  bool percussionOnDrumChannel = true;
  // A hub level point with a fade length is a slide. On: it is written as CC11 (expression) over CC7 (volume),
  // so the track's static level survives. Off: CC7, the plain volume controller.
  bool volumeSlidesToExpression = true;
  // The other level lanes to their General MIDI controllers (pan CC10, reverb send CC91, vibrato CC1).
  bool effectsToGmCc = true;
  // HOW THE FILE'S TRACKS AND CHANNELS ARE LAID OUT (see `ConsolidationMode` above). Off is the historical
  // one-track-per-source-track writer; the three consolidation modes trade some separation for a file that fits
  // MIDI's fifteen melodic channels. Off by default: the modes change the file's layout, and the user asked for
  // an option, not for a new default.
  ConsolidationMode consolidation = ConsolidationMode::Off;
  // Loop markers in the MIDI file (meta Marker events), so a DAW can loop the song where the source does.
  bool loopMarkers = true;
  // Pitch-wheel (and pan-CC) sampling density for a baked LFO: points per LFO CYCLE.
  //
  // THE STEP LAW IS WHY THIS IS NOT 8 (2026-12-01). A sine sampled `n` times per cycle moves at most
  // `(depth/2) * 2*pi/n` cents between points, so the old default spent 8 points on a cycle: a 40-cent vibrato
  // stepped by ~15.7 cents every point, which is audible as a stair-step wobble on a slow AKAO vibrato (the AKAO
  // rates are 4-8 Hz). At 32 points the step is ~3.9 cents - under the ~5-cent just-noticeable difference - and the
  // cost is confined to the LFO's own span (a 4 s lane emits 32 x 4 x rate points instead of 8 x ...).
  //
  // It stays an option because file size is the trade: a 12 Hz vibrato over a long song is 384 bend events per
  // second at this density.
  int bendSamplesPerCycle = 32;
};

// THE BAKED ENVELOPE of one preset variant, in the hub's physical units.
struct HubExportEnvelope {
  double attackSeconds = 0.0;
  double decaySeconds = 0.0;
  double sustainLevel = 1.0;   // 0..1
  double releaseSeconds = 0.0;
  double sustainDecaySeconds = 0.0;  // >0: an exponential fall from sustain to silence (PSX/S-DSP law)
  bool exponentialAttack = false;
  bool linearRelease = false;  // true: constant-slope key-off release (N64), not exponential
};

// ONE SF2 INSTRUMENT ZONE: a key range sounding one hub sample with the source's own level and ratio.
//
// THE SAMPLE'S OWN PITCH IS THE PCM ROW'S, not the zone's: the row knows the rate and root its PCM was decoded
// at (a bank row decoded from PSX-ADPCM is 44100 with the bank's key; a native GC decode is the wave's own rate
// and base key). The zone adds only what the REGION states - the JAS pitch ratio, in cents.
struct HubExportZone {
  int lowKey = 0;
  int highKey = 127;
  // THE REGION'S VELOCITY WINDOW (hub::HubRegion's own, full range by default). Written as the SF2 `velRange`
  // generator so a source instrument that splits ONE key range into velocity layers reaches the SoundFont as the
  // same number of layers; a zone with the full window writes no generator and is what every export before
  // 2026-12-01 produced.
  int velocityLow = 0;
  int velocityHigh = 127;
  std::string sampleId;
  double volume = 1.0;      // hub region volume (linear); written as initialAttenuation
  double ratioCents = 0.0;  // 1200*log2(region pitchRatio); 0 for most regions
  std::optional<double> pan;  // -1..1
  // THE SF2 overridingRootKey. A key-selected kit piece sounds at a stated pitch, not at the key's: `soundingKey`
  // is that pitch (the record's own unity key for an AKAO kit, the sample's root for a JAS kit where the piece is
  // simply at unity), and the writer derives `root = key + sampleRoot - soundingKey` from it. Otherwise the row's
  // own root is used and both fields are ignored.
  int rootKey = 60;
  bool rootIsKey = false;
  int soundingKey = 60;
  // A MERGED KIT PIECE CARRIES ITS OWN ENVELOPE. Every percussion track shares MIDI channel 10, so the export puts
  // the whole song's kit in ONE preset; each piece is then its own zone and can keep the ADSR lane in force where
  // its hits are. Empty/false means "use the preset variant's envelope" (the melodic path).
  HubExportEnvelope envelope;
  bool envelopeBaked = false;
};

// ONE PRESET. Its `patch` is what both writers use: the MIDI sends Program Change `patch` (channel 10 for drum)
// and the SF2 carries a preset at (bank 0 melodic / 128 drum, patch). A melodic variant is one instrument plus the
// envelope/LFO lanes it bakes; **drums are ONE merged variant for the whole song** (see `HubExportPlan`'s report):
// every percussion track shares MIDI channel 10, so per-kit programs would let one kit's change sound another
// kit's samples.
struct HubExportVariant {
  int patch = 0;
  bool drum = false;
  std::string name;
  std::string instrumentId;
  HubExportEnvelope envelope;
  bool envelopeBaked = false;
  double lfoRateHz = 0.0;
  double lfoDepthCents = 0.0;
  bool lfoBaked = false;
  std::vector<HubExportZone> zones;
};

struct HubExportNote {
  std::int32_t startTick = 0;
  std::int32_t durationTicks = 0;
  double pitch = 60.0;    // MIDI note + cents
  double velocity = 1.0;  // 0..1
  int variant = -1;       // index into HubExportPlan::variants, -1 = the source states no instrument
  bool slurred = false;
  // -1 = round(pitch). A drum note states the key its merged-kit piece was ASSIGNED, because the song's kits are
  // merged into one preset and two hubs can name the same key for different pieces.
  int key = -1;
};

struct HubExportProgramPoint {
  std::int32_t tick = 0;
  int variant = 0;
};

// WHETHER THE MIDI FILE WILL SHARE CHANNELS. MIDI has fifteen melodic channels (channel 10 is the kit); the writer
// assigns one per part, and past fifteen the extra parts share. `totalMelodicParts` is what the chosen
// `ConsolidationMode` actually allocates - one per source track for Off, one per packed slot for PackIdle, one per
// instrument+mix for MatchVolumePan and one per distinct instrument for SameInstrument - so the warning the Export
// dialog shows and the warning the writer's report prints describe the same file.
struct MidiChannelWrapSummary {
  int totalMelodicParts = 0;
  int availableChannels = 15;
  int sharedChannels = 0;
  bool wrapped = false;
};
[[nodiscard]] MidiChannelWrapSummary summarizeMidiChannelWrap(const hub::HubScore& score,
                                                              const MidiSf2ExportOptions& options);

// REBUILD THE EXPORT'S INSTRUMENT GROUPING FROM THE BANK'S OWN INSTRUMENT LAYOUT.
//
// Some projections (the N64 one in particular) publish one `psx:art:<n>` per articulation with a full 0..127
// region, because the playback engine resolves programs through the bank. That is correct for playback but loses
// the source bank's declaration that several articulations are ONE key-mapped instrument (a guitar's pre-sampled
// phrases, or a percussive kit). The IT writer already uses `bank.instrumentLayout`; the MIDI/SF2 export did not,
// so every phrase became a separate preset and every program change in a phrase was repeated.
//
// This edits a LOCAL export copy: it appends one synthetic `psx:group:<entry>` instrument per group and remaps
// the tracks' program changes to it. An articulation whose notes ever fall outside its layout key range stays
// separate (the key must never select another phrase's sample); at least two playable regions are needed to group.
// Returns the number of grouped instruments created; `report`, when given, receives one summary line.
std::size_t applyBankInstrumentLayoutForExport(hub::HubScore* score, const play::AkaoBank& bank,
                                               std::vector<std::string>* report = nullptr);

// THE EFFECTIVE MIDI LAYOUT OPTIONS AFTER SOURCE GROUPING. When the bank grouping restored a real
// source-instrument layout and the requested `Off` layout would put several of those instruments on one MIDI
// channel, the writer has to restate the program before nearly every note. Use PackIdle in that one case: it
// fits the phrases into distinct track/channel slots while keeping track panning. Every other requested option
// (including an explicit PackIdle/MatchVolumePan/SameInstrument) is returned unchanged.
[[nodiscard]] MidiSf2ExportOptions effectiveMidiSf2OptionsForGroupedSource(
    const hub::HubScore& score, const MidiSf2ExportOptions& requested, bool restoredSourceGrouping);

struct HubExportPlan {
  std::vector<HubExportVariant> variants;
  std::vector<std::vector<HubExportNote>> notes;             // per hub track, tick-sorted
  std::vector<std::vector<HubExportProgramPoint>> programs;  // per hub track, tick-sorted
  std::vector<std::string> report;
  std::size_t notesWithNoInstrument = 0;
  std::size_t variantsOverPatchLimit = 0;
  // THE PITCH-BEND RANGE THIS SONG NEEDS, in semitones: the widest note-relative excursion any of its own slides
  // asks for (0 when it has none). The MIDI writer writes the LARGER of this and the caller's option as RPN 0, so
  // a wide dive is exported at its true depth instead of being clipped at an arbitrary 12 semitones — the
  // `slidesClamped` count then only reports what the format itself cannot hold (96 semitones). The value lives on
  // the PLAN because both writers read the plan and the range must not differ between two runs of one song.
  double pitchBendRangeSemitones = 0.0;
};

// Build the one plan both writers read. Deterministic: the same hub and options produce the same patch numbers,
// zone order and variant order, which is what lets a check compare two exports byte-for-byte.
[[nodiscard]] bool buildHubExportPlan(const hub::HubScore& score, const MidiSf2ExportOptions& options,
                                      HubExportPlan* plan, std::string* error);

// Write `<path>.mid` from the hub + plan. Returns false and fills `error` on I/O failure only.
[[nodiscard]] bool exportMidiFromHub(const std::string& path, const hub::HubScore& score,
                                     const HubExportPlan& plan, const MidiSf2ExportOptions& options,
                                     std::vector<std::string>* report, std::string* error);

// THE SF2 HALF, in the SF2 module (`core/src/sf2/sf2_export.cpp`) because it owns the chunk format. `samples`
// are the already-decoded PCM rows the session holds, matched to the plan's zones by `Sf2PcmSample::id` (the
// hub sample id). A zone whose sample is absent is dropped and counted, never aliased onto a neighbour.
[[nodiscard]] bool exportSf2FromHub(const std::string& path, const hub::HubScore& score, const HubExportPlan& plan,
                                    const std::vector<sf2::Sf2PcmSample>& samples,
                                    const MidiSf2ExportOptions& options, std::vector<std::string>* report,
                                    std::string* error);

}  // namespace akseq::exporter

#endif  // AKSEQ_EXPORT_HUB_EXPORT_H
