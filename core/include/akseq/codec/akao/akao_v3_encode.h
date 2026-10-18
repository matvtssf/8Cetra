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
// WHAT THE WRITER DOES NOT WRITE, AND WHY THAT IS THE HONEST ANSWER FOR A CONVERTED SONG: the drum kit
// offset is ZERO (no V3.x kit is carried) and the instrument set is ZERO for FF8. A converted source
// (FF4/FF5/FF6/FF1-3 -> FF7 model -> here) uses direct `A1` articulations only - one articulation per
// program, which is exactly what the canonical model holds - so there is no 16-slot key-split set to
// write and no V3.x drum kit to carry (the FF8/FF9 importers bake drums as programs, docs/83 Section 9).
// Both importers treat a zero offset as "no set" (`akao_ff8_import.cpp` `parseHeader`,
// `akao_ff9_import.cpp` `parseHeader`), so the file is valid.
//
// FF9 IS THE ONE EXCEPTION, AND IT IS NOT COSMETIC: docs/69 Section 8's detection predicate requires a
// NON-ZERO `instrRel` inside the block (all 108 measured documents have a set), so the V3_2 writer emits
// a MINIMAL EMPTY instrument set - sixteen `0xFFFF` slot pointers, no region lists, 0x20 bytes at the end
// of the block - and points `instrRel` at it. Semantically that is still "no instrument set", and it is
// what makes an exported FF9 PSF re-detectable/re-importable by this project instead of falling through
// to the FF7 decoder.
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
inline constexpr int kV3MaxTracks = 32;  // the track mask is one u32 (docs/62 Section 3)

enum class V3Form : std::uint8_t {
  Ff8Overlay = 0,  // descriptor + sequence + collection, for a MiniPSF with `_lib=ff8.psflib`
  Ff9TextTail = 1, // text tail from 0xF0000: sequence at 0, collection at 0x20000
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
};

struct V3SequenceBlock {
  std::vector<std::uint8_t> bytes;  // the block itself: 0x40 header + pointer table + streams (+ pad)
  std::uint32_t blockSize = 0;      // the u16 at +0x06: the block ends at seq + 4 + blockSize
  int tracks = 0;
  int events = 0;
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
  std::vector<std::string> diagnostics;
};

// Serialise a target-vocabulary sequence to a V3.x sequence block.
//
// `bank` (optional) supplies the program -> art-id rewrite described in the file header; pass null only
// when the sequence's `A1` operands are already absolute art ids. Fails with `UnsupportedValue` for an
// opcode that is not V3.x vocabulary, a branch whose destination cannot be resolved, a relative pointer
// that does not fit its field, or a block that does not fit the u16 size field.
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
