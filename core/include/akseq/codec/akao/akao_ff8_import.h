// Akao Sequencer — FF8 (AKAO VERSION_3_1) INPUT DRIVER.
//
// WHAT THIS IS. The first FF8 input path in this build. It reads the song out of a flattened PS-X EXE
// PSF image (a `.minipsf` plus its `ff8.psflib`, which is what the PSF loader hands every caller) and
// converts it into the model the existing player already speaks: an FF7-shaped `Sequence` plus a
// hand-built `AkaoBank`. There is no FF8 player and no dynamic channel allocator on this path: the
// tracks are laid out one per hardware channel exactly as FF7's own driver does it, which is the
// user's instruction ("treat it like a conversion from FF8 to FF7, no dynamic channels").
//
// THE TWO CONVERSION DECISIONS THAT MAKE IT SOUND:
//
//   1. KEY-SPLIT REGIONS ARE BAKED INTO THE SEQUENCE, NOT MODELLED AS INSTRUMENTS. FF8 instruments are
//      16 slots of key-split regions; FF7 instruments are one articulation per program. Every distinct
//      (articulation, composed envelope) the song actually uses becomes one FF7 program, and the
//      converter emits an `0xA1 ProgramChange` before a note whenever the key moves into a different
//      region of the current instrument. The user's words: "the different sample regions should be
//      baked into the sequence, not as instruments".
//
//   2. THE SAMPLE BANK IS SYNTHESIZED, NOT REPLACED PER SONG. FF8's song collection and the two shared
//      collections are repacked into one contiguous SPU image (the ADPCM blocks are copied verbatim and
//      only the arithmetic addresses change), and the articulation records are expressed as FF7
//      0x40-byte-style in-memory records: absolute start/loop addresses, the composed ADSR register,
//      the unity key and a cents fine tune. No sample catalogue and no names: cataloguing is a later job.
//
// WHAT IT DELIBERATELY DOES NOT DO YET (all counted in `Ff8ImportStats` and reported):
//   * the song loop is unrolled into one intro + two loop passes and then left linear, so playback ends
//     where the container's `length` tag says rather than looping for ever;
//   * more than 24 source tracks cannot sound on 24 channels; the overflow is dropped (alias tracks —
//     the doubling tracks FF8 uses instead of FF7's 0xF4 overlay — are dropped first, because they
//     duplicate a part that another track already plays);
//   * the unused FF8 commands are not mapped; they are counted.
//
// WHAT IT BAKES RATHER THAN DROPS (docs/79 section 79.7.2 option A). The FF7 model has no instrument-level
// home for an FF8 drum record's attenuation, pan and reverb-on, nor for a melodic region's volume, nor for
// an instrument's envelope (attack/sustain/release), so those values are written into the converted stream
// as the FF7 driver's own control events immediately before each note (`bakedVolumeEvents` /
// `bakedPanEvents` / `bakedReverbEvents` / `bakedEnvelopeEvents`). The envelope is baked on EVERY note path
// even though the synthesized bank's articulation carries the same composed register: convert-original then
// overrides the bank with identical values (no audible change), and the arranged path - which plays a HOST
// FF7 bank whose articulations the source never chose - gets the source's envelope from the stream instead
// of whichever host program the note landed on (docs/81 sections 81.3 and 81.4.2).
//
// The output is proven by `tests/ff8_import.cpp`: a synthetic in-memory FF8 image checks the parser and
// the converter field by field, and the fixture-backed section opens every song in FF8PSF/ when present
// and asserts each one produces a playable sequence and bank.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_source_instruments.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::akao {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The tally of what the conversion did. Every field that can be non-zero for a real song is here so a
// test can assert it and the UI can tell the user what was lost — a conversion that silently drops a
// track or an effect is indistinguishable from one that decoded it.
struct Ff8ImportStats {
  int sourceTracks = 0;
  int keptTracks = 0;
  int droppedTracks = 0;
  int droppedAliasTracks = 0;

  int sourceEvents = 0;   // events walked, all passes
  int notes = 0;
  int ties = 0;
  int rests = 0;
  int emittedEvents = 0;

  int programs = 0;        // distinct (articulation, envelope) programs in the bank
  int articulations = 0;   // always == programs on this path
  int samples = 0;         // distinct source sample starts copied
  int sampleBytes = 0;     // bytes copied into the synthesized bank
  int sourceCollections = 0;

  int melodicRegionNotes = 0;  // notes whose pitch came from an instrument region
  int directArtNotes = 0;      // notes played by an A1/FE 0A direct articulation
  int drumNotes = 0;
  int programSwitches = 0;     // baked A1 events emitted
  int regionMisses = 0;        // a key that matched no region of the current instrument

  // TRACK CONSOLIDATION. FF8 songs can have more tracks than the 24 PS1 voices because its driver
  // allocates voices dynamically; a static one-channel-per-track conversion has to merge parts that do
  // not overlap in time. `mergedTracks` counts the parts that live in a shared channel beyond one per
  // lane, `mergedLanes` is how many channels those parts occupy, and `mergeFailed` says the overlap was
  // too dense and the old drop-to-24 fallback was used instead.
  int mergedTracks = 0;
  int mergedLanes = 0;
  int droppedEmptyTracks = 0;
  bool mergeFailed = false;

  int droppedCommandEvents = 0;  // FF8 commands with no FF7 player equivalent
  int droppedDrumControl = 0;    // FE 04/05, baked into the notes instead
  // THE INSTRUMENT DEFAULTS THE CONVERSION BAKED INTO THE STREAM (docs/79 section 79.7.2 option A):
  // per drum record its attenuation, pan and reverb-on, per melodic region its volume, and per note path the
  // instrument's envelope (attack rate/mode, sustain rate/mode, release rate). Baked only for a target
  // driver whose profile says the value has no instrument-level home (the FF7 stream does not), and
  // de-duplicated per track, so a constant pan is one event rather than one per hit.
  int bakedVolumeEvents = 0;
  int bakedPanEvents = 0;
  int bakedReverbEvents = 0;
  // The five envelope commands (0xAD/0xB7/0xB1/0xBB/0xB2) written by the bake. Counted per command, so one
  // instrument section that writes its whole envelope contributes five; an unchanged envelope writes none.
  int bakedEnvelopeEvents = 0;
  int loopPasses = 0;
  int aliasJumps = 0;            // backward jumps into another track's stream (inlined)
  int malformedRegions = 0;

  int reverbType = 0;
  int tempoEvents = 0;
  int maxTrackIndexSeen = 0;

  double sequenceSeconds = 0.0;  // the converted sequence's length at its own tempo map

  std::vector<std::string> diagnostics;

  void note(std::string text);
};

// ONE ROW OF THE FF8 MAPPING MODAL: an INSTRUMENT, not a sample.
//
// FF8's instruments are the sixteen bank slots (each a key-split multisample), the direct-articulation
// arts an `A1`/`FE 0A` can name, and the drum kit. The mapping modal lists these, because that is the
// thing a user maps onto an FF7 instrument; a per-sample list would be the wrong granularity (and the
// user said so: "we need it to only play INSTRUMENTs and not samples").
struct Ff8InstrumentRow {
  int id = 0;             // 0..15 = slot, 100+art = direct articulation, 300 = drum kit
  int program = -1;       // the bank program a press on the row's play button auditions
  std::string label;      // "Instrument slot 0", "Direct art 80", "Drum kit"
};

// ONE SOURCE SAMPLE the synthesized bank carries. FF8's samples are addressed by the real driver as
// `collection.spu_dest + art.sample_offset` (SPU byte address), so this record keeps BOTH identities: the
// address the real FF8 driver would key on (spuStart/spuLoop) and the address the synthesized bank puts
// the same bytes at (bankStart/bankLoop). The oracle audit is a set comparison between the two: every
// SSA/LSA the traced driver writes must map onto one of these samples, with the same loop delta.
struct Ff8SampleOrigin {
  int collection = -1;                   // 0 = shared id 0, 1 = shared id 5, 2 = the song collection
  std::uint32_t collectionSpuDest = 0;  // the collection's real driver destination (SPU byte address)
  std::uint32_t sourceOffset = 0;       // sample start relative to collectionSpuDest
  std::uint32_t sourceLength = 0;       // bytes copied: this start to the next sample start
  std::uint32_t sourceLoopOffset = 0;   // loop start relative to collectionSpuDest (== start when one-shot)
  std::uint32_t spuStart = 0;           // real FF8 driver SSA byte address (collectionSpuDest + sourceOffset)
  std::uint32_t spuLoop = 0;            // real FF8 driver LSA byte address
  std::uint32_t bankStart = 0;          // synthesized bank SPU byte address of the sample start
  std::uint32_t bankLoop = 0;           // synthesized bank SPU byte address of the loop start
  int art = -1;                         // the first articulation id that names this start
  std::vector<int> arts;                // every articulation id that aliases this start (filler records)
  // The loop offset each aliasing articulation gives this start. Filler records usually repeat the same
  // fields, but zero-length placeholder samples share a start with the next sample while keeping their own
  // loop, so the canonical art's loop is not necessarily the one the driver selected - the audit has to be
  // able to accept the loop of any art that names this start.
  std::vector<std::pair<int, std::uint32_t>> artLoops;  // (art id, loop offset relative to the destination)
  int unityKey = 60;                    // that art's unity key
  int pitchMultiplierRaw = 0;           // that art's raw s16 pitch multiplier
  std::uint16_t adsr1 = 0;              // that art's own ADSR base (not the composed program envelope)
  std::uint16_t adsr2 = 0;
};

// ONE DRUM-KIT RECORD, keyed by its index in the kit (the note the sequence writes indexes this table).
// The converted program carries the composed envelope, but the ORACLE needs the fields the conversion does
// not model - chiefly `relUnity`, which the real driver uses for the drum's played pitch. Exposed so the
// audit can explain the pitch a trace shows instead of asserting the converted one is right.
struct Ff8DrumVoice {
  int key = 0;
  int art = 0;
  int relUnity = 60;
  int attack = 0;
  int sustainRate = 0;
  int sustainMode = 3;
  int releaseRate = 0;
  int attenuation = 127;
  int panReverb = 0;
};

struct Ff8Import {
  Sequence sequence;
  play::AkaoBank bank;
  Ff8ImportStats stats;
  // Every source sample the bank carries, one per unique (collection, sample start). This is the table the
  // oracle audit compares the real driver's register trace against, and the export path uses it to prove
  // the spliced bank covers the played material.
  std::vector<Ff8SampleOrigin> samples;
  // The song's drum kit, one entry per record (index == key). Empty for a song without a kit.
  std::vector<Ff8DrumVoice> drums;
  // `sourceTrackPrograms[t]` is the bank-program index of every program source track `t` creates, in the
  // order its own walk created them. The converted sequence's `0xA1` operands are the SAME numbers: the
  // walk numbers programs locally, then importFf8 globalises them into the shared table, and a track's
  // i-th program is `sourceTrackPrograms[t][i]`. Exposed because a regression that drops the
  // globalisation still leaves valid-looking program numbers in the sequence; this table is the invariant
  // the test can check.
  std::vector<std::vector<int>> sourceTrackPrograms;
  // The source articulation each baked program came from, parallel to the bank's articulations. The
  // mapping modal shows it so a row can say which FF8 sample/instrument it is; nothing in the player
  // reads it.
  std::vector<int> programArtIds;
  // The instrument rows the mapping modal should offer, and the row each bank program belongs to
  // (parallel to `bank.articulations`). An arranged import redirects a whole row onto the chosen FF7
  // instrument, which is why the mapping is per row and not per program.
  std::vector<Ff8InstrumentRow> instrumentRows;
  std::vector<int> programRow;
  // THE SONG'S OWN INSTRUMENTS, byte for byte: the sixteen key-split slots with their regions, the
  // direct-articulation rows, and the drum-kit records. `instrumentRows` is this same data PROJECTED
  // onto the synthesized bank - one row per instrument a press can audition - which is what an arranged
  // import maps; this is the undigested source shape the instrument tab lists, and what an FF8 OUTPUT
  // driver will have to write back. The two are built from the same parse, so a caller can cross-check
  // the projection against the source. `akao_source_instruments.h` states why both exist.
  SourceInstrumentSet sourceInstruments;
};

// Is this flattened PSF image an FF8 image? The FF8 PSF boot patch leaves its own name in the base
// image ("FF8PATCH.EXE" and "Final Fantasy 8 psf driver v1.0"), and that is checked rather than the
// PS-X EXE text size: the four merged Celebration documents carry the same program under a different
// container, and a size test would reject them while this finds them.
[[nodiscard]] bool looksLikeFf8Image(std::span<const std::uint8_t> image) noexcept;

// ARRANGE: play a converted FF8 song through an FF7 bank instead of its own samples.
//
// `programRow[p]` is the mapping-modal instrument row of bank program `p` (exposed by `Ff8Import`), and
// `mapping` is the user's row -> FF7 program choice. The result is a COPY of `host` whose `programMap`
// redirects every FF8 program to the chosen FF7 articulation, so the sequence does not have to be
// rewritten: its baked A1 program numbers keep working. A row the user left unmapped falls back to the
// FIRST program baked for that row - one host articulation for the whole instrument, because a key-split
// instrument must be ONE sample when arranged (the user's "multi-sample changes ... should be treated as one
// sample"; see `rowFallbackTargets` in the .cpp). The host bank's own samples/articulation data are copied
// unchanged; only the program map differs.
[[nodiscard]] std::shared_ptr<const play::AkaoBank> arrangeFf8BankOnFf7(
    const play::AkaoBank& host, const std::vector<int>& programRow,
    const std::map<int, int>& mapping);

// ARRANGE, SEQUENCE SIDE: make the converted sequence name FF7 programs directly.
//
// THE RULE. Arranged FF8 -> FF7 music simply uses FF7's samples. So the arranged path must not synthesize
// or redirect a bank at all: it rewrites each baked `0xA1` program number to the FF7 program the user
// mapped that instrument row to, and the song then plays through the FF7 host bank the export already
// carries. No per-sample change, no bank splice, no programMap overlay - the row mapping and the
// sequence's own baked program selection are the whole arrangement.
//
// ONE INSTRUMENT = ONE HOST PROGRAM. Every bank program baked for one instrument row (a slot's key-split
// regions, a direct art, the drum kit) rewrites to the SAME target program, so a multisample instrument
// plays ONE FF7 sample instead of changing samples at its split points.
//
// `programRow[p]` is bank program `p`'s instrument row (from `Ff8Import::programRow`) and `mapping` is the
// modal's row -> FF7 program choice. A row left at "no suggestion" falls back to its representative program
// (the first one baked for that row) rather than to each program's own number, for the one-sample rule
// above; any target is masked to the FF7 driver's one-byte, 128-record program space. Returns the number of
// `0xA1` events rewritten.
std::size_t arrangeFf8SequenceOnFf7(Sequence& sequence, const std::vector<int>& programRow,
                                    const std::map<int, int>& mapping);

// THE FF8 RESIDENT SOUND LIBRARY: the driver's own global instruments, built from the BASE IMAGE ALONE.
//
// WHY THIS EXISTS. The local library cache keeps the user's `ff8.psflib` (the driver base: game program plus
// the two resident sample collections) but no per-song overlay. The instrument-mapping modal needs a TARGET
// bank for the ff8 writer whenever the loaded song came from another game (`an N64 song mapped onto FF8's
// instruments`), and `importFf8` cannot build one: its bank is synthesized from the SONG's program walk, and
// a base image has no sequence. The two RESIDENT collections are global by construction - the driver loads
// them at boot for every song - so they ARE an FF8 sound library on their own: shared id 0 (arts 0..17 real,
// the general set) and shared id 5 (arts 32..43, the global strings the import's own comment names).
//
// WHAT IT IS NOT. It is not the whole FF8 library: a song's own collection is per-song overlay data that no
// base image carries. A caller that HAS a full FF8 document should use `importFf8`'s bank instead; this is
// the cached-driver case, and the mapping modal's TARGET column lists exactly these rows.
//
// THE MAPPING CONTRACT. `bank.articulationNames[i]` names row i ("FF8 shared art 3"), and `artIds[i]` is the
// FF8 art id it was built from. `bank.programMap` maps row i to row i (so the modal's OUTPUT audition, which
// plays an articulation index, resolves to the row it names) and additionally maps each source art id to its
// row where that cannot collide with a row index - FF8's `A1` operand IS the art id, so a caller that plays
// this bank with a source sequence's art numbers addresses the same sample the real driver would.
struct Ff8LibraryBank {
  play::AkaoBank bank;
  std::vector<int> artIds;       // row -> the source art id the row was built from
  std::vector<int> collections;  // row -> 0 = shared id 0, 1 = shared id 5
  std::string detail;            // one printable provenance line
};

// Build the resident library from a flattened FF8 base image and its load address (`Program::loadVma`,
// normally 0x80010000). Refuses a non-FF8 image by name; a base image with no resident collection is
// `UnsupportedValue` rather than an empty bank.
[[nodiscard]] Result<Ff8LibraryBank> buildFf8ResidentBank(std::span<const std::uint8_t> image,
                                                          std::uint32_t imageVma);

struct Ff8ImportOptions {
  // CONSOLIDATE TRACKS THAT ARE NOT PLAYING AT THE SAME TIME. FF8 supports more tracks than the PS1 has
  // voices because its driver allocates them dynamically; a static conversion (one channel per track)
  // has to either drop tracks or share a channel between parts that never overlap. On by default, which
  // is the user's request: "merge tracks with empty parts together to fit all tracks". At every handoff
  // the channel's volume/expression/pan/pitch/ADSR/LFO/noise/slur/portamento state is reset, because
  // those are sticky hardware registers and the next part must not inherit the previous part's effect.
  bool mergeEmptyTracks = true;
  // HOW MANY TRACKS THE TARGET MODEL HONOURS. THE DEFAULT IS THE STATIC (FF7) CASE and keeps every
  // existing caller identical: at most 24, which is all a one-channel-per-track driver can sound. When
  // the session's OUTPUT driver is FF8 or FF9, its dynamic allocator has no per-track voice, so the
  // import passes `kMaxModelTracks` (32) and NO track is merged, dropped or truncated — the user's
  // "keeping the tracks". The model carries the extra parts; the Player's allocator places their notes
  // on the same 24 voices per note. Values above 32 are clamped by the importer.
  int maxModelTracks = 24;
};

// Convert one FF8 image. `imageVma` is the flattened image's load address (`Program::loadVma`, normally
// 0x80010000). The image must contain the base program (the psflib) as well as the song overlay, because
// the driver's own length tables are read from it — a `.psf` whose `_lib` did not resolve has no tables
// and is refused with `Code::NoSequence` rather than guessed at.
[[nodiscard]] Result<Ff8Import> importFf8(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                          const Ff8ImportOptions& options = {});

}  // namespace akseq::codec::akao
