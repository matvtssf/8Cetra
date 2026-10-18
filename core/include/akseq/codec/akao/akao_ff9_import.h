// Akao Sequencer — FF9 (AKAO VERSION_3_2) INPUT DRIVER.
//
// WHAT THIS IS. The FF9 input path in this build. It reads the song out of a flattened PS-X EXE PSF
// image (a `.minipsf` plus its psflib, or a self-contained `.psf`, which flatten to the same image) and
// converts it into the model the existing player already speaks: an FF7-shaped `Sequence` plus a
// hand-built `AkaoBank`. There is no FF9 player and no dynamic channel allocator on this path: the
// tracks are laid out one per hardware channel exactly as FF7's own driver does it, which is the user's
// instruction ("treat it like a conversion from FF9 to FF7, no dynamic channels").
//
// THE FF9 DOCUMENT, measured over all 108 documents (docs/69):
//   * the sequence block is at VMA 0x80100000 and the sample collection at VMA 0x80120000 — two fixed
//     places inside the text, found by the boot patch's own call sequence;
//   * the collection's art ids are ABSOLUTE in a 256-entry space: the header's `startArt`/`nArts`
//     declare the window, and 106 documents start at 0 with 96 arts while `209` starts at 96 and `119`
//     at 192 with 32 arts each (docs/72 §2);
//   * there is exactly one collection per song — no shared/global sample bank (docs/72 §6);
//   * the length / FE-width / delta tables are COMPILED IN, because the image's own copies are
//     per-document runtime state pruned to the opcodes that song used (docs/69 §5, docs/71 §3).
//
// THE TWO CONVERSION DECISIONS THAT MAKE IT SOUND (the FF8 round's, carried over):
//
//   1. KEY-SPLIT REGIONS ARE BAKED INTO THE SEQUENCE, NOT MODELLED AS INSTRUMENTS. Every distinct
//      (articulation, composed envelope) the song actually uses becomes one FF7 program, and the
//      converter emits an `0xA1 ProgramChange` before a note whenever the key moves into a different
//      region of the current instrument — or whenever the track selects a different `A1`/`FE 14`
//      program. The user's words: "the different sample regions should be baked into the sequence, not
//      as instruments".
//
//   2. THE SAMPLE BANK IS SYNTHESIZED, NOT REPLACED PER SONG. The song collection is repacked into one
//      contiguous SPU image (the ADPCM blocks are copied verbatim and only the arithmetic addresses
//      change), and the articulation records are expressed as FF7 0x40-byte-style in-memory records:
//      absolute start/loop addresses, the composed ADSR register, the unity key and a cents fine tune.
//      No sample catalogue and no names: cataloguing is a later job (docs/75).
//
// WHAT IT DELIBERATELY DOES NOT DO YET (all counted in `Ff9ImportStats` and reported):
//   * the song loop is unrolled into one intro + two loop passes and then left linear, so playback ends
//     where the container's `length` tag says rather than looping for ever;
//   * more than 24 source tracks cannot sound on 24 channels; the overflow is dropped (alias tracks
//     first) or merged with handoff resets when the merge option is on (default);
//   * `FE 07` CPU-conditional jumps are consumed and fallen through, counted (`conditionalJumps`);
//   * the FF9 commands with no FF7 equivalent are not mapped; they are counted.
//
// WHAT IT BAKES RATHER THAN DROPS (docs/79 section 79.7.2 option A). The FF7 model has no instrument-level
// home for an FF8/FF9 drum record's attenuation, pan and reverb-on, nor for a melodic region's volume, nor
// for an instrument's envelope (attack/sustain/release), so those values are written into the converted
// stream as the FF7 driver's own control events immediately before each note (`bakedVolumeEvents` /
// `bakedPanEvents` / `bakedReverbEvents` / `bakedEnvelopeEvents`). The envelope is baked on EVERY note path
// even though the synthesized bank's articulation carries the same composed register: convert-original then
// overrides the bank with identical values (no audible change), and the arranged path - which plays a HOST
// FF7 bank whose articulations the source never chose - gets the source's envelope from the stream instead
// of whichever host program the note landed on (docs/81 sections 81.3 and 81.4.2).
//
// The output is proven by `tests/ff9_import.cpp`: a synthetic in-memory FF9 image checks the parser and
// the converter field by field, and the fixture-backed section opens every song in FF9PSF/ when present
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
struct Ff9ImportStats {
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
  int sourceCollections = 0;  // 0 or 1 (FF9 has one collection per song)
  int artStart = 0;        // the collection's absolute start art id (docs/72 §2)
  int artCount = 0;        // its art count

  int melodicRegionNotes = 0;  // notes whose pitch came from an instrument region
  int directArtNotes = 0;      // notes played by an A1/FE 0A direct articulation
  int drumNotes = 0;
  int programSwitches = 0;     // baked A1 events emitted
  int regionMisses = 0;        // a key that matched no region of the current instrument

  // TRACK CONSOLIDATION (the FF8 round's algorithm, re-verified on 14 FF9 songs over 24 tracks).
  int mergedTracks = 0;
  int mergedLanes = 0;
  int droppedEmptyTracks = 0;
  bool mergeFailed = false;

  int droppedCommandEvents = 0;  // FF9 commands with no FF7 player equivalent
  int droppedDrumControl = 0;    // FE 04/05, baked into the notes instead
  // THE INSTRUMENT DEFAULTS THE CONVERSION BAKED INTO THE STREAM (docs/79 section 79.7.2 option A):
  // per drum record its attenuation, pan and reverb-on, per melodic region its volume, and per note path the
  // instrument's envelope (attack rate/mode, sustain rate/mode, release rate). De-duplicated per track, so a
  // constant pan is one event rather than one per hit.
  int bakedVolumeEvents = 0;
  int bakedPanEvents = 0;
  int bakedReverbEvents = 0;
  // The five envelope commands (0xAD/0xB7/0xB1/0xBB/0xB2) written by the bake. Counted per command, so one
  // instrument section that writes its whole envelope contributes five; an unchanged envelope writes none.
  int bakedEnvelopeEvents = 0;
  int conditionalJumps = 0;      // FE 07 events consumed and fallen through (docs/71 §5)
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

// ONE ROW OF THE FF9 MAPPING MODAL: an INSTRUMENT, not a sample.
//
// FF9's instruments are the sixteen bank slots (each a key-split multisample), the direct-articulation
// arts an `A1`/`FE 0A` can name, and the drum kit. The mapping modal lists these, because that is the
// thing a user maps onto an FF7 instrument; a per-sample list would be the wrong granularity (and the
// user said so: "we need it to only play INSTRUMENTs and not samples").
struct Ff9InstrumentRow {
  int id = 0;             // 0..15 = slot, 100+art = direct articulation, 300 = drum kit
  int program = -1;       // the bank program a press on the row's play button auditions
  std::string label;      // "Instrument slot 0", "Direct art 192", "Drum kit"
};

// ONE SOURCE SAMPLE the synthesized bank carries. FF9's samples are addressed by the real driver as
// `collection.spu_dest + art.sample_offset` (SPU byte address), so this record keeps BOTH identities: the
// address the real FF9 driver keys on (spuStart/spuLoop) and the address the synthesized bank puts the
// same bytes at (bankStart/bankLoop). The oracle audit is a set comparison between the two: every SSA/LSA
// the traced driver writes must map onto one of these samples, with the same loop delta. FF9 has exactly
// one collection per song (docs/72 §6), so `collection` is always 0 and exists only to keep the row shape
// identical to the FF8 table the audit script already reads.
struct Ff9SampleOrigin {
  int collection = 0;                    // always 0: one collection per FF9 document
  std::uint32_t collectionSpuDest = 0;  // the collection's real driver destination (SPU byte address)
  std::uint32_t sourceOffset = 0;        // sample start relative to collectionSpuDest
  std::uint32_t sourceLength = 0;        // bytes copied: this start to the next sample start
  std::uint32_t sourceLoopOffset = 0;    // loop start relative to collectionSpuDest (== start when one-shot)
  std::uint32_t spuStart = 0;            // real FF9 driver SSA byte address (collectionSpuDest + sourceOffset)
  std::uint32_t spuLoop = 0;             // real FF9 driver LSA byte address
  std::uint32_t bankStart = 0;           // synthesized bank SPU byte address of the sample start
  std::uint32_t bankLoop = 0;            // synthesized bank SPU byte address of the loop start
  int art = -1;                          // the first articulation id that names this start
  std::vector<int> arts;                 // every articulation id that aliases this start (filler records)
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
// FF9's kit record shape is FF8's (docs/72 §4); the converted program carries the composed envelope, but
// the ORACLE needs the fields the conversion does not model - chiefly `relUnity`, which the real driver
// uses for the drum's played pitch. Exposed so the audit can explain the pitch a trace shows instead of
// asserting the converted one is right.
struct Ff9DrumVoice {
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

struct Ff9Import {
  Sequence sequence;
  play::AkaoBank bank;
  Ff9ImportStats stats;
  // Every source sample the bank carries, one per unique sample start. This is the table the oracle audit
  // compares the real driver's register trace against, and the export path uses it to prove the spliced
  // bank covers the played material.
  std::vector<Ff9SampleOrigin> samples;
  // The song's drum kit, one entry per record (index == key). Empty for a song without a kit.
  std::vector<Ff9DrumVoice> drums;
  // `sourceTrackPrograms[t]` is the bank-program index of every program source track `t` creates, in the
  // order its own walk created them. The converted sequence's `0xA1` operands are the SAME numbers: the
  // walk numbers programs locally, then importFf9 globalises them into the shared table, and a track's
  // i-th program is `sourceTrackPrograms[t][i]`. Exposed because a regression that drops the
  // globalisation still leaves valid-looking program numbers in the sequence; this table is the invariant
  // the test can check.
  std::vector<std::vector<int>> sourceTrackPrograms;
  // The source articulation each baked program came from, parallel to the bank's articulations. The
  // mapping modal shows it so a row can say which FF9 art/instrument it is; nothing in the player
  // reads it.
  std::vector<int> programArtIds;
  // The instrument rows the mapping modal should offer, and the row each bank program belongs to
  // (parallel to `bank.articulations`). An arranged import redirects a whole row onto the chosen FF7
  // instrument, which is why the mapping is per row and not per program.
  std::vector<Ff9InstrumentRow> instrumentRows;
  std::vector<int> programRow;
  // THE SONG'S OWN INSTRUMENTS, byte for byte: the sixteen key-split slots with their regions, the
  // direct-articulation rows, and - the only exposure of it on this path - the drum-kit records. The
  // art ids are FF9's ABSOLUTE ids (docs/72 §2), so a direct-art row's `directArt` is the operand the
  // sequence actually writes. `instrumentRows` is this same data PROJECTED onto the synthesized bank;
  // `akao_source_instruments.h` states why both exist.
  SourceInstrumentSet sourceInstruments;
};

// Is this flattened PSF image an FF9 image? There is no string marker in an FF9 image (docs/69 §8), so
// this is structural: an AKAO sequence at VMA 0x80100000 and an AKAO collection at VMA 0x80120000, both
// with headers that bound themselves inside the image. The predicate is false for FF7 and FF8 images
// (their sequence/collection addresses differ), and the FF9 branch runs after the FF8 one in the app.
[[nodiscard]] bool looksLikeFf9Image(std::span<const std::uint8_t> image) noexcept;

// ARRANGE: play a converted FF9 song through an FF7 bank instead of its own samples.
//
// `programRow[p]` is the mapping-modal instrument row of bank program `p` (exposed by `Ff9Import`), and
// `mapping` is the user's row -> FF7 program choice. The result is a COPY of `host` whose `programMap`
// redirects every FF9 program to the chosen FF7 articulation, so the sequence does not have to be
// rewritten: its baked A1 program numbers keep working. A row the user left unmapped falls back to the
// FIRST program baked for that row - one host articulation for the whole instrument, because a key-split
// instrument must be ONE sample when arranged (the user's "multi-sample changes ... should be treated as one
// sample"; see `rowFallbackTargets` in the .cpp). The host bank's own samples/articulation data are copied
// unchanged; only the program map differs.
[[nodiscard]] std::shared_ptr<const play::AkaoBank> arrangeFf9BankOnFf7(
    const play::AkaoBank& host, const std::vector<int>& programRow,
    const std::map<int, int>& mapping);

// ARRANGE, SEQUENCE SIDE: make the converted sequence name FF7 programs directly.
//
// THE RULE (docs/68 §68.5, applied to FF9). Arranged FF9 -> FF7 music simply uses FF7's samples. So the
// arranged path must not synthesize or redirect a bank at all: it rewrites each baked `0xA1` program
// number to the FF7 program the user mapped that instrument row to, and the song then plays through the
// FF7 host bank the export already carries. No per-sample change, no bank splice, no programMap overlay -
// the row mapping and the sequence's own baked program selection are the whole arrangement. The old
// `arrangeFf9BankOnFf7` redirected a COPY of the host bank's program map while leaving FF9 program numbers
// in the sequence, which could not be exported as an FF7 sequence because its programs were not the host's
// (and the export then tried to splice an FF9-sized bank into the FF7 host: "the replacement bank needs
// 483232 byte(s) of the host's sample section, which holds 483216").
//
// ONE INSTRUMENT = ONE HOST PROGRAM. Every bank program baked for one instrument row (a slot's key-split
// regions, a direct art, the drum kit) rewrites to the SAME target program, so a multisample instrument
// plays ONE FF7 sample instead of changing samples at its split points.
//
// `programRow[p]` is bank program `p`'s instrument row (from `Ff9Import::programRow`) and `mapping` is the
// modal's row -> FF7 program choice. A row left at "no suggestion" falls back to its representative program
// (the first one baked for that row) rather than to each program's own number, for the one-sample rule
// above; any target is masked to the FF7 driver's one-byte, 128-record program space. Returns the number of
// `0xA1` events rewritten.
std::size_t arrangeFf9SequenceOnFf7(Sequence& sequence, const std::vector<int>& programRow,
                                    const std::map<int, int>& mapping);

struct Ff9ImportOptions {
  // CONSOLIDATE TRACKS THAT ARE NOT PLAYING AT THE SAME TIME. FF9 supports more tracks than the PS1 has
  // voices because its driver allocates them dynamically; a static conversion (one channel per track)
  // has to either drop tracks or share a channel between parts that never overlap. On by default, which
  // is the user's request: "merge tracks with empty parts together to fit all tracks". At every handoff
  // the channel's volume/expression/pan/pitch/ADSR/LFO/noise/slur/portamento state is reset, because
  // those are sticky hardware registers and the next part must not inherit the previous part's effect.
  bool mergeEmptyTracks = true;

  // THE CONTAINER'S PLAYBACK WINDOW, in seconds (`length` tag), when the caller has it. FF9's sequences
  // repeat counted sections many times, so the execution-order walk can produce a converted timeline
  // much longer than the PSF's own `length` (measured: 17/108 documents match the tag within 3 %, the
  // median is 1.7x, and one document is 32x — docs/76 §5). The tag is what the set intends a listener to
  // hear, so when it is supplied the converted span is CLAMPED to it; without it the sequence keeps its
  // own control-flow length. 0 = no clamp.
  double maxSeconds = 0.0;

  // HOW MANY TRACKS THE TARGET MODEL HONOURS (the FF8 option's twin, and the same reasoning). 24 is the
  // static/FF7 conversion, where a channel per track is all the hardware can offer. When the session's
  // OUTPUT driver is FF9 (or FF8), the dynamic allocator has no per-track voice, so the import passes
  // `kMaxModelTracks` (32) and all source parts are kept — the user's "keeping the tracks". Values above
  // 32 are clamped by the importer.
  int maxModelTracks = 24;

  // Whether to take CPU conditional jumps (FE 07), e.g. for boss battle phase transitions (song 416 Final Battle)
  bool branchConditionalJumps = false;
};

// Convert one FF9 image. `imageVma` is the flattened image's load address (`Program::loadVma`, normally
// 0x80010000). The image must contain both structures: a `.minipsf` whose psflib did not resolve has
// no sequence and is refused with `Code::NoSequence` rather than guessed at.
[[nodiscard]] Result<Ff9Import> importFf9(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                          const Ff9ImportOptions& options = {});

// ---------------------------------------------------------------------------------------------------
// THE SOUND-LIBRARY CENSUS (docs/75). This is the headless half of the "so many samples" design: it
// reports what one document carries and gives every sample payload a STABLE CONTENT HASH, so a caller
// that walks a corpus can dedupe by content (never by offset) and print the resident-vs-library numbers.
//
// It deliberately does not build a bank: a census must not depend on what a conversion happened to use,
// and it must not cost the 25 MiB of bank memory the corpus-wide figure implies.
// ---------------------------------------------------------------------------------------------------
struct Ff9SampleCensus {
  int artStart = 0;
  int artCount = 0;
  int regions = 0;
  int drumRecords = 0;
  int sampleStarts = 0;       // distinct sample offsets in this document's collection
  std::uint64_t sampleBytes = 0;  // the collection's declared sample-data size
  // One entry per distinct sample start: (content hash of the payload bytes, payload length). The hash
  // is the first 64 bits of SHA-256 of the decoded payload, which is all the census needs to dedupe; it
  // is not a cryptographic identity.
  std::vector<std::pair<std::uint64_t, std::uint32_t>> samples;
};

[[nodiscard]] Result<Ff9SampleCensus> censusFf9Document(std::span<const std::uint8_t> image,
                                                        std::uint32_t imageVma);

}  // namespace akseq::codec::akao
