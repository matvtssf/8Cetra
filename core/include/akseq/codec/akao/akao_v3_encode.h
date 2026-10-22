// Akao Sequencer — the shared AKAO VERSION_3_x sequence + collection WRITER (FF8 V3_1 / FF9 V3_2).
//
// WHY ONE WRITER FOR TWO DRIVERS. docs/77 Section 3: the three PlayStation AKAO drivers share one opcode
// vocabulary, and FF8 and FF9 differ only in the `E` block and three `FE` sub-ops. The sequence block and
// the sample collection are the same layout in both games (docs/62 Sections 2-6 for FF8, docs/71
// Section 1 and docs/72 Sections 1-5 for FF9), so the encoder is written once and parameterised by
// `V3EncodeOptions::version` / `::form`. Only the *container form* differs, and that is where the FF8 and
// FF9 output drivers part.
//
// THE INPUT. `encodeV3Song` takes the sequence that `mapEffects` produced: a `Sequence` whose `Event`
// opcodes are already V3.x opcodes, whose `Event::offset` fields are *event identities* (not byte
// offsets), and whose branch destinations are in `Event::target` as those identities. The two `0xFE`
// commands whose operands do not fit `Event::raw` use `Event::target` for the part that does not fit —
// see the per-sub-opcode table below. The collection is written from `play::AkaoBank`, which already
// stores the sample section as one contiguous SPU image with ABSOLUTE start/loop addresses in every
// articulation (core/include/akseq/play/akao_bank.h): the writer expresses those addresses RELATIVE to
// the collection's own SPU destination, which is exactly the inverse of what `buildBank` does in
// `akao_ff8_import.cpp`.
//
// THE TWO FORMS (docs/83 Section 6):
//
//   * `V3Form::Ff8Overlay` — bytes for a MiniPSF whose `_lib` is `ff8.psflib`:
//       `[u32 2][u32 0x14][u32 seqBlockSize][u32 collectionOffset][u32 collectionSize]`
//       then the sequence block at +0x14, then the collection. The descriptor's values are docs/62
//       Section 2.2's, measured over 86/86 documents: desc[3] = 0x14 + 4 + desc[2]; desc[4] =
//       0x40 + 16*nArts + sampleSize minus up to three trailing all-zero 16-byte blocks.
//   * `V3Form::Ff9TextTail` — the part of the PS-X EXE text image from text offset 0xF0000 on, for a
//       self-contained PSF: the sequence block at the tail's offset 0 (text 0xF0000, VMA 0x80100000) and
//       the collection at the tail's offset 0x20000 (text 0x110000, VMA 0x80120000), then the standard
//       0x20 trailing zero pad (docs/69 Sections 2 and 3). THE CALLER PREPENDS THE BASE TEXT
//       (`driverBase[0 .. 0xF0000)`, the user's own driver + boot patch) and wraps the result in a PSF
//       header, which is why this form is a "tail" and not a full image.
//
// THE INSTRUMENT SET: FF8 KEEPS THE ZERO OFFSET, FF9 WRITES THE 16-SLOT SET THE CALLER ASKS FOR.
//
// docs/69 Section 8's FF9 detection predicate requires a NON-ZERO `instrRel` inside the block (all 108
// measured documents have a set), so V3_2 always writes the sixteen-slot POINTER TABLE and points
// `instrRel` at it. What sits behind the pointers depends on `V3EncodeOptions::instrumentSetMode`:
//
//   * `Empty` (the default, and the pre-Phase-2 behaviour): sixteen `0xFFFF` pointers and no region
//     lists. A song that uses direct `A1` arts exports byte-identically to before this increment.
//   * `Declared` (`V3EncodeOptions::instrumentSet`): exactly the source's own slots and 8-byte region
//     records. This is the Phase-2 writer increment docs/104 Section 4.5.3 describes: a VAB program is
//     one key-split instrument whose tones carry the key ranges and one articulation each (docs/104
//     Section 4.5.2), and the converter that read that table can now write it instead of flattening the
//     program to one sample. A declared-but-empty set is the same empty set as `Empty`, so a caller that
//     wants direct arts only can say so explicitly.
//   * `DerivePerProgram`: one slot per PROGRAM THE SEQUENCE ACTUALLY NAMES (`A1`/`FE 0A`), in first-use
//     order, each a single region covering the full 0..127 key range at that program's articulation and
//     the articulation's own envelope (the four bytes are derived as the identity of the ADSR
//     composition, docs/72 Section 7). This is the fallback for a bank that carries no source grouping:
//     a well-formed instrument set instead of the empty one, strictly additive because the sequence's
//     direct `A1` art selection is untouched. More than sixteen named programs: the first sixteen become
//     slots and the rest keep their direct `A1` art; the count is reported in the block's diagnostics
//     (docs/104 Section 4.5.4). It is NOT the default because it changes an export's bytes and makes a
//     re-import see one instrument row per program; `Empty` is what keeps existing exports byte-identical.
//
// The drum-kit offset stays ZERO (no V3.x kit is carried; the FF8/FF9 importers bake drums as programs,
// docs/83 Section 9). The FF8 writer keeps `instrRel = 0` as docs/83 Section 6 specifies, so a V3_1
// overlay is byte-identical to before this increment; a declared/derived set is ignored there with a
// diagnostic.
//
// `minimumBlockBytes` pads the block to the FF9 detection predicate's minimum (`blockSize >= 0x100`,
// docs/69 Section 8) without changing what any track means.
//
// The `0xFE` REPRESENTATION, because `Event::raw` is three bytes and two sub-opcodes need four:
//
//   FE 00 Tempo              raw[0]=0x00, raw[1..2]=u16 period, operandBytes=3
//   FE 01 TempoFade          raw[0]=0x01, raw[1]=duration, Event::target = u16 target period
//   FE 02 ReverbDepth        raw[0]=0x02, raw[1..2]=u16 depth, operandBytes=3
//   FE 03 ReverbDepthFade    raw[0]=0x03, raw[1]=duration, Event::target = u16 target depth
//   FE 06 Jump               raw[0]=0x06, operandBytes=3 (placeholder), Event::target = destination identity
//   FE 07 CpuConditionalJump raw[0]=0x07, raw[1]=condition, operandBytes=2, Event::target = destination
//   FE 08/09 LoopBranch/Break raw[0]=0x08/0x09, raw[1]=count, operandBytes=2, Event::target = destination
//   FE 0A ProgramChangeNoAttack raw[0]=0x0A, raw[1]=art id, operandBytes=2
//   FE 15 TimeSignature      raw[0]=0x15, raw[1..2]=the two FF7 operands, operandBytes=3
//   FE 16 Measure            raw[0]=0x16, raw[1..2]=the two FF7 operands, operandBytes=3
//
// A branch destination is written RELATIVE to the ADDRESS OF ITS s16 PAYLOAD, which is the base the
// project's own importers use (`akao_ff8_import.cpp`: `target = pc + 2 + rel` for `FE 06`, i.e. the
// address of the first payload byte; docs/64 Section 4.4 "base = operand address"). For `FE 07/08/09`
// the payload's first byte is the condition/count, so the s16 starts one byte later (`pc + 3`).
//
// THE A1 REWRITE. A `ProgramChange` in the FF7 model names a PROGRAM; a V3.x `A1` names an ABSOLUTE ART
// ID (docs/62 Section 4.1, docs/70 Section 5). The collection is written in articulation order
// (`bank.articulations[0..n-1]`, art ids `startArt + index`), so the writer rewrites every `A1`/`FE 0A`
// operand through `bank.articulationForProgram` into that art id. That single rule makes an FF7/FF4/FF5/
// FF6/FF8/FF9-sourced bank export its own articulations instead of whatever the FF7 modulo rule would
// have selected.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_v3_capabilities.h"
#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::akao {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// Layout constants, all from docs/62 Section 2/3 and docs/71 Section 1 / docs/69 Section 2.
inline constexpr std::uint32_t kV3HeaderSize = 0x40;
inline constexpr std::uint32_t kV3TrackTableOffset = 0x40;
inline constexpr std::uint32_t kV3Ff8OverlayDescriptorSize = 0x14;
inline constexpr std::uint32_t kV3Ff9SequenceOffset = 0x00000;   // text 0xF0000 -> VMA 0x80100000
inline constexpr std::uint32_t kV3Ff9CollectionOffset = 0x20000;  // text 0x110000 -> VMA 0x80120000
inline constexpr std::uint32_t kV3Ff9TrailingPad = 0x20;
// kV3MaxTracks lives in akao_seq.h beside kMaxTracks/kMaxModelTracks — this header is not
// includable from Qt TUs (the V3InstrumentSetSpec member `slots` collides with Qt's keyword macro).

enum class V3Form : std::uint8_t {
  Ff8Overlay = 0,  // descriptor + sequence + collection, for a MiniPSF with `_lib=ff8.psflib`
  Ff9TextTail = 1, // text tail from 0xF0000: sequence at 0, collection at 0x20000
};

// ---------------------------------------------------------------------------------------------------
// THE V3_2 INSTRUMENT SET, described by the caller (docs/72 Section 3).
//
// WHY THIS IS A CALLER INPUT AND NOT DERIVED FROM `AkaoBank`. A VAB program (docs/100 Section 3.2) is one
// key-split multisample: its tones carry the `[min,max]` key ranges and each tone is one articulation, so
// the mapping to FF9's record is direct (docs/104 Section 4.5.2). That grouping lives in the SOURCE
// reader, not in the FF7-shaped bank, whose programs are flat `(articulation, envelope)` pairs. The
// converter that can reproduce the split therefore declares it here; a caller that cannot (or does not)
// gets the automatic derivation the writer documents at the top of this file.
//
// REGIONS REFERENCE AN ARTICULATION BY INDEX into `bank.articulations`, not by absolute art id, because
// the writer is the one that knows the collection's `startArt`: it writes `startArt + index` into the
// record, exactly as it rewrites every `A1` operand. Indices stay valid even when the caller chooses a
// different art window for the export.
//
// THE FOUR ENVELOPE FIELDS: -1 means "identity for this articulation" - the writer derives the bytes that
// make the driver's composition (docs/72 Section 7) reproduce the articulation's own ADSR1/ADSR2 exactly,
// so a region that declares no envelope cannot change how the sample sounds. A caller carrying source
// region bytes passes 0..127 (attack: 0..255, bit 7 = exponential flag), sustainMode one of 0/3/5/7 and
// releaseRate 0..31.
struct V3InstrumentRegionSpec {
  int articulation = 0;  // index into `bank.articulations`; the record carries `startArt + this`
  int keyLow = 0;        // 0..127 inclusive
  int keyHigh = 127;     // 0..127 inclusive, >= keyLow
  int attack = -1;       // -1 = derive the identity composition from the articulation
  int sustainRate = -1;
  int sustainMode = -1;
  int releaseRate = -1;
  // The region's volume/attenuation byte (docs/79 Section 79.3.1): 0 = no scaling (unity), nonzero =
  // raw/128 on top of the track's volume. 0 is therefore the value that cannot change the direct-art sound.
  int volume = 0;
};

// ONE INSTRUMENT SLOT: up to 63 region records in the driver's first-match order (a 64th entry would be
// where the format's all-zero terminator is read, so 63 is the most this writer emits).
struct V3InstrumentSlotSpec {
  std::vector<V3InstrumentRegionSpec> regions;
};

// THE WHOLE SET: at most sixteen slots. Slots with no regions are written as `0xFFFF` ("unused").
struct V3InstrumentSetSpec {
  std::vector<V3InstrumentSlotSpec> slots;
};

// WHAT THE V3_2 WRITER SHOULD PUT IN THE 16-SLOT INSTRUMENT SET (see the file header for each mode).
enum class V3InstrumentSetMode : std::uint8_t {
  Empty = 0,           // sixteen 0xFFFF pointers: the pre-Phase-2 bytes, and the default
  DerivePerProgram = 1,  // one full-range single-region slot per program the sequence names (fallback)
  Declared = 2,          // exactly `V3EncodeOptions::instrumentSet`
};

struct V3EncodeOptions {
  config::AkaoVersion version = config::AkaoVersion::V3_1;
  V3Form form = V3Form::Ff8Overlay;
  std::uint16_t sequenceId = 1;
  std::uint16_t reverbType = 4;  // every measured FF8 song uses 4 (docs/62 Section 3); so does FF9
  std::uint32_t collectionId = 0;
  // Where the collection's samples live in SPU RAM. 0x2B000 is the measured FF8 song-collection
  // destination (docs/62 Section 6.1); FF9's measured default is 0x3100 (docs/72 Section 1).
  std::uint32_t spuDest = 0x2B000;
  // The absolute art id of the collection's first record. 0 is what every FF9 document and FF8's
  // shared collection 0 use; the collection writer rejects a window that leaves the target's art space.
  std::uint32_t startArt = 0;
  std::uint16_t masterVolume = 127;
  // FF8 descriptor[4] excludes up to three trailing all-zero 16-byte blocks of the sample section
  // (docs/62 Section 2.2, measured 86/86). The bytes are still written; only the declared size shrinks.
  bool trimTrailingZeroBlocks = true;
  // The sequence block is padded to at least this many bytes. The FF9 detection predicate requires
  // `blockSize >= 0x100` (docs/69 Section 8), so the default keeps a short converted song re-detectable.
  std::uint32_t minimumBlockBytes = 0x104;
  // V3_2 ONLY: which instrument set the export carries (see `V3InstrumentSetMode`). The default keeps an
  // export byte-identical to the pre-Phase-2 writer. `Declared` requires `instrumentSet` to be non-null;
  // `DerivePerProgram` ignores it. When `instrumentSet` is non-null the set is treated as declared no
  // matter what this says, so a caller cannot forget the mode. IGNORED FOR V3_1, whose overlay keeps the
  // zero offset.
  V3InstrumentSetMode instrumentSetMode = V3InstrumentSetMode::Empty;
  const V3InstrumentSetSpec* instrumentSet = nullptr;
  // V3_2 ONLY: the measured capability of the driver base the export will be laid over (see
  // akako_v3_capabilities.h and docs/109 section 7). When non-null, encodeV3Song translates model LFO
  // forms to forms the base actually renders, drops modulator families the base cannot render audibly
  // (named in the diagnostics) and refuses commands the base cannot execute. NULL (the default) keeps
  // the writer byte-for-byte as it was before the capability rule existed.
  const V3DriverCapabilities* driverCapabilities = nullptr;
};

struct V3SequenceBlock {
  std::vector<std::uint8_t> bytes;  // the block itself: 0x40 header + pointer table + streams (+ pad)
  std::uint32_t blockSize = 0;      // the u16 at +0x06: the block ends at seq + 4 + blockSize
  int tracks = 0;
  int events = 0;
  // V3_2: what the instrument set carries. `instrumentSlots` counts slots with a non-empty region list
  // (0 is the old empty set: sixteen pointers worth 0xFFFF, e.g. a sequence with no program changes);
  // `instrumentRegions` counts the 8-byte region records. 0/0 for FF8, which writes no set.
  int instrumentSlots = 0;
  int instrumentRegions = 0;
  std::vector<std::string> diagnostics;
};

struct V3CollectionBlock {
  std::vector<std::uint8_t> bytes;  // header + 0x10-byte art records + sample payload
  std::uint32_t sampleSize = 0;     // the u32 at +0x14
  std::uint32_t startArt = 0;       // the u32 at +0x18
  int arts = 0;                     // the u32 at +0x1C
  std::uint32_t spuDest = 0;        // the u32 at +0x10
  // The value FF8's descriptor[4] should carry (the declared size after the trailing-zero trim).
  std::uint32_t declaredSize = 0;
  std::vector<std::string> diagnostics;
};

struct V3Encoded {
  config::AkaoVersion version = config::AkaoVersion::V3_1;
  V3Form form = V3Form::Ff8Overlay;
  std::vector<std::uint8_t> bytes;
  V3SequenceBlock sequence;
  V3CollectionBlock collection;
  std::uint32_t sequenceOffset = 0;    // offset of the sequence block inside `bytes`
  std::uint32_t collectionOffset = 0;  // offset of the collection inside `bytes`
  // The capability rule's effect on the events (0 when no capabilities were supplied): model LFO forms
  // rewritten to a form id the base renders, and modulator events dropped because no form of their
  // class is audible on the base.
  int translatedModulatorForms = 0;
  int droppedModulatorEvents = 0;
  std::vector<std::string> diagnostics;
};

// Serialise a target-vocabulary sequence to a V3.x sequence block.
//
// `bank` (optional) supplies the program -> art-id rewrite described in the file header; pass null only
// when the sequence's `A1` operands are already absolute art ids. A null bank also means the writer cannot
// derive an instrument set (its regions name articulations), so V3_2 then writes the empty 16 x `0xFFFF`
// set unless `options.instrumentSet` declares one. Fails with `UnsupportedValue` for an opcode that is not
// V3.x vocabulary, a branch whose destination cannot be resolved, a relative pointer that does not fit its
// field, a malformed/oversized instrument set, or a block that does not fit the u16 size field.
[[nodiscard]] Result<V3SequenceBlock> encodeV3Sequence(const Sequence& sequence,
                                                       const play::AkaoBank* bank,
                                                       const V3EncodeOptions& options);

// Serialise the bank as a V3.x sample collection. Fails with `UnsupportedValue` when the art window
// leaves the target's art-id space (FF8: 128, FF9: 256 — docs/62 Section 6.1, docs/72 Section 2) or when
// the bank is empty.
[[nodiscard]] Result<V3CollectionBlock> encodeV3Collection(const play::AkaoBank& bank,
                                                           const V3EncodeOptions& options);

// The whole thing: map-free (the caller passes the sequence `mapEffects` produced) sequence + collection
// in the container form the target needs. `bytes` is the FF8 overlay or the FF9 text tail.
[[nodiscard]] Result<V3Encoded> encodeV3Song(const Sequence& targetVocabularySequence,
                                             const play::AkaoBank& bank,
                                             const V3EncodeOptions& options);

}  // namespace akseq::codec::akao
