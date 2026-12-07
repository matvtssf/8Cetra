// Akao Sequencer — N64 set-image container tests (N4a).
//
// Synthetic section (always runs, CI-runnable, no game data): the set envelope's deterministic layout, the
// build→parse round trip and blob identity, abiHint preservation, the empty/single/multi-blob cases, every
// named refusal, a DELIBERATE-BREAK case (a mutated offset table must be refused by name, never read out of
// bounds), and the AudioTables descriptor payload round trip + refusals.
//
// Real-directory section (fixture-gated, docs/167 §167.9.3): when AKSEQ_N64_DIR is set (a CMake define or the
// environment variable) the loader is run over the user's extracted directory and the image is parsed back.
// Absent, the whole test exits 3 so CTest reports SKIPPED (never a vacuous PASS): the synthetic checks above
// still run and must pass first.
//
// What each group would catch if broken (AGENTS §5):
//   * layout/determinism: a builder that emits payloads in caller order, forgets the 4-byte alignment, or
//     writes an offset relative to the wrong base fails the pinned offset/size checks;
//   * round trip: a parse that copies from the wrong base or forgets a blob fails blob identity and counts;
//   * refusals: a validator that only checks the magic (not the bounds) fails the truncated/overlap/mutated
//     cases or reports the wrong Code — the deliberate-break case names the exact over-read it prevents;
//   * descriptor payload: a serializer that forgets a field (medium/cache/shortData) or an aux array fails
//     the round-trip equality; a parser that trusts the offsets fails the out-of-range cases;
//   * real directory: a loader that only recognises one game's extraction layout fails to build a set at all.

#include "akseq/codec/n64/n64_set.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::N64BlobKind;
using akseq::codec::n64::N64DescriptorEntry;
using akseq::codec::n64::N64DescriptorKind;
using akseq::codec::n64::N64DescriptorTable;
using akseq::codec::n64::N64SetBlob;
using akseq::codec::n64::N64SetImage;
using akseq::codec::n64::N64SetInput;
using akseq::codec::n64::Result;

// "NOT AN ABI", for the two pins that need a hint both the builder and the parser refuse. The value has to
// stay OUTSIDE MmlAbiId: those pins first used 7, which became MmlAbiId::Dk64 on 2026-11-28 (36add03d), and
// from then on the code was right to accept it and the pins were wrong. The wire field is a byte, so 0xFF
// is used and the largest member is pinned well below it - a new ABI that reaches it has to come here.
constexpr std::uint32_t kNotAnAbiWire = 0xFFu;
static_assert(static_cast<unsigned>(MmlAbiId::BanjoTooie) < 0xF0,
              "kNotAnAbiWire must stay outside MmlAbiId: raise nothing, add the member below 0xF0");

int gFailures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

std::vector<std::uint8_t> bytesOf(std::initializer_list<int> values) {
  std::vector<std::uint8_t> out;
  out.reserve(values.size());
  for (const int value : values) out.push_back(static_cast<std::uint8_t>(value));
  return out;
}

std::uint32_t readU32LE(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

void writeU32LE(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFFu);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

N64SetInput input(N64BlobKind kind, const char* name, const std::vector<std::uint8_t>& bytes) {
  return N64SetInput{kind, name, std::span<const std::uint8_t>(bytes)};
}

// Expect a named refusal from parseSetImage (the exact Code, an empty value and non-empty detail).
void expectParseRefused(std::span<const std::uint8_t> bytes, Code expected, const std::string& what) {
  const Result<N64SetImage> result = akseq::codec::n64::parseSetImage(bytes);
  const bool ok = !result.ok() && result.error.code == expected && !result.error.detail.empty();
  if (!ok) {
    std::printf("  refused with %s (\"%s\")\n",
                akseq::base::codeName(result.error.code), result.error.detail.c_str());
  }
  check(ok, what);
}

void expectPayloadRefused(std::span<const std::uint8_t> payload, Code expected, const std::string& what) {
  const auto result = akseq::codec::n64::parseAudioTables(payload);
  const bool ok = !result.ok() && result.error.code == expected && !result.error.detail.empty();
  if (!ok) {
    std::printf("  refused with %s (\"%s\")\n",
                akseq::base::codeName(result.error.code), result.error.detail.c_str());
  }
  check(ok, what);
}

// A three-blob image used by most refusal cases: AudioTables, Sequence, Soundfont.
std::vector<std::uint8_t> sampleImageBytes() {
  const std::vector<std::uint8_t> tables = bytesOf({1, 2, 3, 4});
  const std::vector<std::uint8_t> sequence = bytesOf({0xAA, 0xBB});
  const std::vector<std::uint8_t> soundfont = bytesOf({0x10, 0x20, 0x30});
  const N64SetInput inputs[] = {
      input(N64BlobKind::AudioTables, "tables", tables),
      input(N64BlobKind::Sequence, "seq0", sequence),
      input(N64BlobKind::Soundfont, "font", soundfont),
  };
  const Result<N64SetImage> image =
      akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Oot, "synthetic", "three blob sample");
  if (!image.ok()) return {};
  return image->bytes;
}

// ---- group 1: the wire layout + determinism ------------------------------------------------

void testEnvelopeLayout() {
  std::printf("-- envelope layout --\n");
  const std::vector<std::uint8_t> tables = bytesOf({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
  const std::vector<std::uint8_t> sequence = bytesOf({0xA1, 0xA2, 0xA3});
  // Caller order: Sequence first, AudioTables second. The builder's canonical order is kind value, so the
  // AudioTables blob (kind 0) must come first regardless.
  const N64SetInput inputs[] = {input(N64BlobKind::Sequence, "seq", sequence),
                                input(N64BlobKind::AudioTables, "tables", tables)};
  const Result<N64SetImage> image =
      akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Sm64, "layout-test", "note");
  check(image.ok(), "build succeeds");
  if (!image.ok()) return;
  const N64SetImage& set = *image;
  // header 20 + 2 records 32 = 52; AudioTables payload 10 bytes at 52; align4(62)=64; Sequence 3 bytes at 64.
  const std::size_t expectedSize = 20u + 2u * 16u + 10u + 3u + 2u;  // 52 + 10 + pad2 + 3 = 67
  check(set.bytes.size() == expectedSize,
        "image size is 67 bytes (20 header + 32 table + 4 pad + 10 + 3 + 2): got " +
            std::to_string(set.bytes.size()));
  check(readU32LE(set.bytes, 0) == akseq::codec::n64::kN64SetMagic, "magic is \"N64S\"");
  check(readU32LE(set.bytes, 4) == akseq::codec::n64::kN64SetVersion, "version is 1");
  check(readU32LE(set.bytes, 8) == 2u, "blobCount is 2");
  check(readU32LE(set.bytes, 12) == static_cast<std::uint32_t>(MmlAbiId::Sm64), "abiHint wire value is sm64");
  check(readU32LE(set.bytes, 16) == 0u, "flags are 0");
  check(set.blobs.size() == 2u, "two blob descriptors");
  check(set.blobs[0].kind == N64BlobKind::AudioTables && set.blobs[1].kind == N64BlobKind::Sequence,
        "canonical order: AudioTables before Sequence");
  check(set.blobs[0].offset == 52u && set.blobs[0].size == 10u, "AudioTables payload at 52, 10 bytes");
  check(set.blobs[1].offset == 64u && set.blobs[1].size == 3u, "Sequence payload at 64, 3 bytes");
  check(set.bytes[62] == 0 && set.bytes[63] == 0, "alignment padding is zero");
  check(std::equal(std::span<const std::uint8_t>(set.blob(N64BlobKind::AudioTables)).begin(),
                   std::span<const std::uint8_t>(set.blob(N64BlobKind::AudioTables)).end(), tables.begin()),
        "AudioTables payload bytes round-trip");
  check(std::equal(std::span<const std::uint8_t>(set.blob(N64BlobKind::Sequence)).begin(),
                   std::span<const std::uint8_t>(set.blob(N64BlobKind::Sequence)).end(), sequence.begin()),
        "Sequence payload bytes round-trip");

  // Determinism: the same content in the same order is byte-identical; different kind order is too, because
  // the builder canonicalises; same-kind caller order is preserved (and therefore matters).
  const Result<N64SetImage> again =
      akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Sm64, "layout-test", "note");
  check(again.ok() && again->bytes == set.bytes, "building the same inputs twice is byte-identical");
  const std::vector<std::uint8_t> other = bytesOf({9, 9, 9});
  const N64SetInput swapped[] = {input(N64BlobKind::AudioTables, "tables", tables),
                                 input(N64BlobKind::Sequence, "seq", sequence)};
  const Result<N64SetImage> sameContentOtherOrder =
      akseq::codec::n64::buildSetImage(swapped, MmlAbiId::Sm64, "layout-test", "note");
  check(sameContentOtherOrder.ok() && sameContentOtherOrder->bytes == set.bytes,
        "a different kind order builds the same bytes (canonical order)");
  const N64SetInput twoSequencesAB[] = {input(N64BlobKind::Sequence, "a", sequence),
                                        input(N64BlobKind::Sequence, "b", other)};
  const N64SetInput twoSequencesBA[] = {input(N64BlobKind::Sequence, "b", other),
                                        input(N64BlobKind::Sequence, "a", sequence)};
  const Result<N64SetImage> ab =
      akseq::codec::n64::buildSetImage(twoSequencesAB, MmlAbiId::Sm64, "x", "");
  const Result<N64SetImage> ba =
      akseq::codec::n64::buildSetImage(twoSequencesBA, MmlAbiId::Sm64, "x", "");
  check(ab.ok() && ba.ok() && ab->bytes != ba->bytes, "same-kind caller order is preserved (images differ)");

  // An unknown abi hint cannot be built (kNotAnAbiWire at the top of the file says why that value).
  const Result<N64SetImage> badAbi =
      akseq::codec::n64::buildSetImage(inputs, static_cast<MmlAbiId>(kNotAnAbiWire), "x", "");
  check(!badAbi.ok() && badAbi.error.code == Code::CorruptHeader, "build refuses an unknown abi hint by name");

  // abiHint is preserved for every known ABI, and source/locator are report-only (not serialised).
  for (const MmlAbiId abi : {MmlAbiId::Unknown, MmlAbiId::Sm64, MmlAbiId::Oot, MmlAbiId::Mm}) {
    const Result<N64SetImage> built =
        akseq::codec::n64::buildSetImage(inputs, abi, "source-name", "locator-note");
    const Result<N64SetImage> parsed = built.ok() ? akseq::codec::n64::parseSetImage(built->bytes)
                                                  : Result<N64SetImage>{};
    check(built.ok() && built->abiHint == abi && parsed.ok() && parsed->abiHint == abi,
          "abiHint survives build and parse: " + std::to_string(static_cast<int>(abi)));
    check(built.ok() && built->sourceName == "source-name" && built->locatorNote == "locator-note",
          "sourceName/locatorNote kept on the built image");
  }
}

// ---- group 2: round trips and blob identity ------------------------------------------------

void testRoundTrips() {
  std::printf("-- round trips --\n");
  const std::vector<std::uint8_t> tables = bytesOf({4, 3, 2, 1});
  const std::vector<std::uint8_t> seqA = bytesOf({0xD3, 0x60});
  const std::vector<std::uint8_t> seqB = bytesOf({0xD3, 0x20, 0xFF});
  const std::vector<std::uint8_t> font = bytesOf({1, 1, 1, 1, 1});
  const std::vector<std::uint8_t> bank = bytesOf({2, 2});
  const std::vector<std::uint8_t> sfx = bytesOf({3});
  const std::vector<std::uint8_t> provenance = bytesOf({'l', 'a', 'y', 'o', 'u', 't'});
  const N64SetInput inputs[] = {
      input(N64BlobKind::EngineTable, "provenance", provenance),
      input(N64BlobKind::Soundfont, "font", font),
      input(N64BlobKind::Sequence, "seqA", seqA),
      input(N64BlobKind::AudioTables, "tables", tables),
      input(N64BlobKind::Sequence, "seqB", seqB),
      input(N64BlobKind::SampleBank, "bank", bank),
      input(N64BlobKind::SfxTable, "sfx", sfx),
  };
  const Result<N64SetImage> built = akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Oot, "multi", "n");
  check(built.ok(), "multi-blob build succeeds");
  if (!built.ok()) return;
  const Result<N64SetImage> parsed = akseq::codec::n64::parseSetImage(built->bytes);
  check(parsed.ok(), "multi-blob image parses");
  if (!parsed.ok()) return;
  check(parsed->bytes == built->bytes, "parsed image keeps the exact wire bytes");
  check(parsed->blobs.size() == 7u, "parsed image describes 7 blobs");
  check(parsed->blobCount(N64BlobKind::Sequence) == 2u, "two Sequence blobs");
  check(parsed->blobCount(N64BlobKind::AudioTables) == 1u && parsed->blobCount(N64BlobKind::Soundfont) == 1u &&
            parsed->blobCount(N64BlobKind::SampleBank) == 1u && parsed->blobCount(N64BlobKind::SfxTable) == 1u &&
            parsed->blobCount(N64BlobKind::EngineTable) == 1u,
        "one blob for each other kind");
  const auto sameBytes = [](std::span<const std::uint8_t> lhs, const std::vector<std::uint8_t>& rhs) {
    return lhs.size() == rhs.size() && std::equal(lhs.begin(), lhs.end(), rhs.begin());
  };
  check(sameBytes(parsed->blob(N64BlobKind::AudioTables, 0), tables), "AudioTables blob identity");
  check(sameBytes(parsed->blob(N64BlobKind::Sequence, 0), seqA), "Sequence[0] blob identity");
  check(sameBytes(parsed->blob(N64BlobKind::Sequence, 1), seqB), "Sequence[1] blob identity (caller order)");
  check(sameBytes(parsed->blob(N64BlobKind::Soundfont, 0), font), "Soundfont blob identity");
  check(sameBytes(parsed->blob(N64BlobKind::SampleBank, 0), bank), "SampleBank blob identity");
  check(sameBytes(parsed->blob(N64BlobKind::SfxTable, 0), sfx), "SfxTable blob identity");
  check(sameBytes(parsed->blob(N64BlobKind::EngineTable, 0), provenance), "EngineTable blob identity");
  check(parsed->blob(N64BlobKind::Sequence, 2).empty(), "blob() out-of-range index returns an empty span");
  check(parsed->blob(N64BlobKind::Sequence, -1).empty(), "blob() negative index returns an empty span");
  check(parsed->blob(N64BlobKind::AudioTables, 1).empty(), "blob() beyond a kind's count returns empty");
  check(parsed->blob(N64BlobKind::SfxTable).size() == 1u, "blob() default index is 0");

  // Every wire offset in the parsed image is 4-byte aligned and inside the image.
  bool offsetsSane = true;
  for (const auto& blob : parsed->blobs) {
    if ((blob.offset % 4u) != 0u || blob.offset > parsed->bytes.size() ||
        blob.size > parsed->bytes.size() - blob.offset) {
      offsetsSane = false;
    }
  }
  check(offsetsSane, "every parsed blob offset/size is aligned and inside the image");

  // Single blob.
  const N64SetInput one[] = {input(N64BlobKind::Sequence, "only", seqA)};
  const Result<N64SetImage> single = akseq::codec::n64::buildSetImage(one, MmlAbiId::Sm64, "single", "");
  const Result<N64SetImage> singleParsed = single.ok() ? akseq::codec::n64::parseSetImage(single->bytes)
                                                       : Result<N64SetImage>{};
  check(single.ok() && singleParsed.ok() && singleParsed->blobs.size() == 1u &&
            sameBytes(singleParsed->blob(N64BlobKind::Sequence), seqA),
        "single-blob image round-trips");

  // Zero-length payload blob: the envelope may carry it; it is still that kind for the kind count.
  const std::vector<std::uint8_t> empty;
  const N64SetInput zeroLength[] = {input(N64BlobKind::Sequence, "empty", empty),
                                    input(N64BlobKind::AudioTables, "tables", tables)};
  const Result<N64SetImage> zeroBuilt = akseq::codec::n64::buildSetImage(zeroLength, MmlAbiId::Sm64, "z", "");
  const Result<N64SetImage> zeroParsed = zeroBuilt.ok() ? akseq::codec::n64::parseSetImage(zeroBuilt->bytes)
                                                        : Result<N64SetImage>{};
  check(zeroBuilt.ok() && zeroParsed.ok() && zeroParsed->blobCount(N64BlobKind::Sequence) == 1u &&
            zeroParsed->blob(N64BlobKind::Sequence).empty(),
        "zero-length Sequence blob round-trips");

  // Empty image: an envelope-valid bundle with no blobs, which parse refuses as NoSequence (an importer cannot
  // work) — the builder still emits the deterministic header-only image.
  const Result<N64SetImage> emptyBuilt = akseq::codec::n64::buildSetImage({}, MmlAbiId::Unknown, "empty", "");
  check(emptyBuilt.ok() && emptyBuilt->bytes.size() == 20u,
        "empty input list builds the 20-byte header-only image");
  if (emptyBuilt.ok()) {
    expectParseRefused(emptyBuilt->bytes, Code::NoSequence, "header-only image is refused as NoSequence");
  }
}

// ---- group 3: named refusals on mutated envelopes -----------------------------------------

void testRefusals() {
  std::printf("-- envelope refusals --\n");
  const std::vector<std::uint8_t> good = sampleImageBytes();
  check(good.size() > 48u, "sample image built for refusals");
  if (good.size() < 48u) return;

  expectParseRefused(std::span<const std::uint8_t>(), Code::TooSmall, "empty byte span is TooSmall");
  {
    std::vector<std::uint8_t> bytes = good;
    bytes[0] = 'X';
    expectParseRefused(bytes, Code::BadSignature, "bad magic is BadSignature");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 4, 2u);
    expectParseRefused(bytes, Code::UnsupportedVersion, "unknown version is UnsupportedVersion");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 8, 0xFFFFFFu);
    expectParseRefused(bytes, Code::CorruptHeader, "blob table out of range is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 20 + 8, 0x7FFFFFFFu);  // first record size
    expectParseRefused(bytes, Code::CorruptHeader, "blob past the end is CorruptHeader (truncated)");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 20 + 4, static_cast<std::uint32_t>(bytes.size()));  // first record offset = end
    expectParseRefused(bytes, Code::CorruptHeader, "blob offset at the image end with a size is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 20 + 4, 0u);  // offset into the header
    expectParseRefused(bytes, Code::CorruptHeader, "blob offset inside the header table is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    const std::uint32_t firstOffset = readU32LE(bytes, 20 + 4);
    writeU32LE(bytes, 20 + 4, firstOffset + 1u);  // misaligned
    expectParseRefused(bytes, Code::CorruptHeader, "misaligned blob offset is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    const std::uint32_t firstOffset = readU32LE(bytes, 20 + 4);
    writeU32LE(bytes, 20 + 16 + 4, firstOffset);  // second blob starts where the first does
    expectParseRefused(bytes, Code::CorruptHeader, "overlapping payloads are CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 20, 9u);  // unknown kind
    expectParseRefused(bytes, Code::CorruptHeader, "unknown blob kind is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 16, 1u);  // flags
    expectParseRefused(bytes, Code::CorruptHeader, "unknown flags are CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 12, kNotAnAbiWire);  // abi hint
    expectParseRefused(bytes, Code::CorruptHeader, "unknown abi hint is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 20 + 12, 1u);  // reserved
    expectParseRefused(bytes, Code::CorruptHeader, "non-zero reserved field is CorruptHeader");
  }
  {
    // DELIBERATE BREAK (docs/168 N4a): the offset table is mutated to point far outside the image. A parser
    // that trusted it would read out of bounds; this parser must REFUSE BY NAME (CorruptHeader, detail names
    // the blob) before any read. If the check fails, the failure text prints the code/detail actually seen.
    std::vector<std::uint8_t> bytes = good;
    writeU32LE(bytes, 20 + 4, 0xFFFFFFF0u);
    writeU32LE(bytes, 20 + 8, 16u);
    expectParseRefused(bytes, Code::CorruptHeader,
                       "deliberate break: offset table mutated out of range is refused by name");
  }
  {
    // A missing Sequence blob is a named NoSequence refusal.
    const std::vector<std::uint8_t> tables = bytesOf({1, 2});
    const std::vector<std::uint8_t> font = bytesOf({3});
    const N64SetInput inputs[] = {input(N64BlobKind::AudioTables, "tables", tables),
                                  input(N64BlobKind::Soundfont, "font", font)};
    const Result<N64SetImage> built = akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Oot, "n", "");
    check(built.ok(), "no-sequence image builds (envelope is valid)");
    if (built.ok()) {
      expectParseRefused(built->bytes, Code::NoSequence, "missing Sequence blob is NoSequence");
    }
  }
  // A valid image still parses after all that (the refusal cases must not have corrupted the sample builder).
  check(akseq::codec::n64::parseSetImage(good).ok(), "the unmutated sample image still parses");
}

// ---- group 4: AudioTables descriptor payload ----------------------------------------------

N64DescriptorTable makeTable(N64DescriptorKind kind, std::size_t entryCount) {
  N64DescriptorTable table;
  table.kind = kind;
  table.entries.resize(entryCount);
  for (std::size_t i = 0; i < entryCount; ++i) {
    table.entries[i].romAddr = static_cast<std::uint32_t>(100u + i);
    table.entries[i].size = static_cast<std::uint32_t>(1000u + i);
    table.entries[i].medium = 2;
    table.entries[i].cachePolicy = static_cast<std::int8_t>(-2);
    table.entries[i].shortData1 = static_cast<std::int16_t>(-3);
    table.entries[i].shortData2 = static_cast<std::int16_t>(0x1234);
    table.entries[i].shortData3 = static_cast<std::int16_t>(-7);
  }
  return table;
}

void testAudioTablesPayload() {
  std::printf("-- AudioTables descriptor payload --\n");
  N64DescriptorTable fontTable = makeTable(N64DescriptorKind::SoundfontTable, 2);
  N64DescriptorTable seqTable = makeTable(N64DescriptorKind::SequenceTable, 1);
  seqTable.aux = bytesOf({7, 8, 9, 10});
  N64DescriptorTable fontList;
  fontList.kind = N64DescriptorKind::SequenceFontList;
  fontList.aux = bytesOf({0, 5, 1, 33});
  const std::vector<N64DescriptorTable> tables = {fontTable, seqTable, fontList};
  const auto serializer = akseq::codec::n64::serializeAudioTables(tables, MmlAbiId::Oot);
  check(serializer.ok(), "descriptor tables serialise");
  if (!serializer.ok()) return;
  const std::vector<std::uint8_t>& payload = *serializer;
  check(payload.size() >= 16u && payload[0] == 'N' && payload[1] == '6' && payload[2] == '4' && payload[3] == 'D',
        "payload magic is \"N64D\"");
  check(readU32LE(payload, 4) == akseq::codec::n64::kN64AudioTablesVersion, "payload version is 1");
  check(readU32LE(payload, 8) == static_cast<std::uint32_t>(MmlAbiId::Oot), "payload abi is oot");
  check(readU32LE(payload, 12) == 3u, "payload tableCount is 3");
  const auto samePayload = akseq::codec::n64::serializeAudioTables(tables, MmlAbiId::Oot);
  check(samePayload.ok() && samePayload->size() == payload.size() &&
            std::equal(samePayload->begin(), samePayload->end(), payload.begin()),
        "serialising twice is byte-identical");

  const auto parsed = akseq::codec::n64::parseAudioTables(payload);
  check(parsed.ok(), "payload parses");
  if (!parsed.ok()) return;
  check(parsed->size() == 3u, "payload carries 3 tables");
  if (parsed->size() != 3u) return;
  bool fieldsMatch = true;
  for (std::size_t t = 0; t < tables.size(); ++t) {
    const N64DescriptorTable& expectedTable = tables[t];
    const N64DescriptorTable& actualTable = (*parsed)[t];
    if (expectedTable.kind != actualTable.kind || expectedTable.aux != actualTable.aux ||
        expectedTable.entries.size() != actualTable.entries.size()) {
      fieldsMatch = false;
      break;
    }
    for (std::size_t e = 0; e < expectedTable.entries.size(); ++e) {
      const N64DescriptorEntry& expected = expectedTable.entries[e];
      const N64DescriptorEntry& actual = actualTable.entries[e];
      if (expected.romAddr != actual.romAddr || expected.size != actual.size ||
          expected.medium != actual.medium || expected.cachePolicy != actual.cachePolicy ||
          expected.shortData1 != actual.shortData1 || expected.shortData2 != actual.shortData2 ||
          expected.shortData3 != actual.shortData3) {
        fieldsMatch = false;
      }
    }
  }
  check(fieldsMatch, "every descriptor field and aux array round-trips (incl. signed medium/cache/shortData)");

  // Empty payload (zero tables) is valid: 16-byte header only.
  const auto emptySerializer =
      akseq::codec::n64::serializeAudioTables(std::span<const N64DescriptorTable>(), MmlAbiId::Sm64);
  check(emptySerializer.ok() && emptySerializer->size() == 16u, "zero-table payload is the 16-byte header");
  const auto emptyParsed =
      akseq::codec::n64::parseAudioTables(emptySerializer.ok() ? *emptySerializer : std::vector<std::uint8_t>{});
  check(emptyParsed.ok() && emptyParsed->empty(), "zero-table payload parses to no tables");

  // Refusals.
  expectPayloadRefused(std::span<const std::uint8_t>(), Code::TooSmall, "short payload is TooSmall");
  {
    std::vector<std::uint8_t> bad = payload;
    bad[0] = 'X';
    expectPayloadRefused(bad, Code::BadSignature, "bad payload magic is BadSignature");
  }
  {
    std::vector<std::uint8_t> bad = payload;
    writeU32LE(bad, 4, 2u);
    expectPayloadRefused(bad, Code::UnsupportedVersion, "unknown payload version is UnsupportedVersion");
  }
  {
    std::vector<std::uint8_t> bad = payload;
    writeU32LE(bad, 12, 1000u);
    expectPayloadRefused(bad, Code::CorruptHeader, "payload tableCount out of range is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bad = payload;
    writeU32LE(bad, 16 + 4, 0xFFFFu);  // first table entryCount
    expectPayloadRefused(bad, Code::CorruptHeader, "payload entryCount out of range is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bad = payload;
    writeU32LE(bad, 16 + 8, static_cast<std::uint32_t>(bad.size()));  // first table entryOffset
    expectPayloadRefused(bad, Code::CorruptHeader, "payload entry array outside the payload is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bad = payload;
    writeU32LE(bad, 16 + 12, static_cast<std::uint32_t>(bad.size()));  // first table auxOffset
    writeU32LE(bad, 16 + 16, 4u);                                      // first table auxSize
    expectPayloadRefused(bad, Code::CorruptHeader, "payload aux array outside the payload is CorruptHeader");
  }
  {
    std::vector<std::uint8_t> bad = payload;
    writeU32LE(bad, 16 + 12, readU32LE(bad, 16 + 8));  // aux starts where the entry array starts
    writeU32LE(bad, 16 + 16, 4u);
    expectPayloadRefused(bad, Code::CorruptHeader, "overlapping payload arrays are CorruptHeader");
  }
  {
    std::vector<N64DescriptorTable> many(66);
    for (N64DescriptorTable& table : many) table.kind = N64DescriptorKind::SequenceTable;
    const auto result = akseq::codec::n64::serializeAudioTables(many, MmlAbiId::Oot);
    check(!result.ok() && result.error.code == Code::CorruptHeader,
          "serializer refuses more tables than its cap (named)");
  }
  {
    N64DescriptorTable broken;
    broken.kind = static_cast<N64DescriptorKind>(99);
    const N64DescriptorTable one[] = {broken};
    const auto result = akseq::codec::n64::serializeAudioTables(one, MmlAbiId::Oot);
    check(!result.ok() && result.error.code == Code::CorruptHeader,
          "serializer refuses an unknown descriptor kind (named)");
  }
}

// ---- group 5: extracted-directory loader refusals (no fixture) ---------------------------

void testLoaderRefusals() {
  std::printf("-- loader refusals (no fixture) --\n");
  std::error_code ec;
  const std::filesystem::path missing =
      std::filesystem::temp_directory_path(ec) / "akseq_n64_set_does_not_exist_9f3a71b";
  if (!ec) {
    const auto result = akseq::codec::n64::buildSetFromExtractedFiles(missing, MmlAbiId::Unknown);
    check(!result.ok() && result.error.code == Code::Io,
          "missing directory is an Io refusal (named), not an empty set");
  }
  // An existing directory with none of the two extraction layouts is refused by name (BadSignature). We create
  // and remove our own empty temp directory; nothing else is written and no user data is touched.
  const std::filesystem::path emptyDir =
      std::filesystem::temp_directory_path(ec) / "akseq_n64_set_empty_layout_9f3a71b";
  if (!ec) {
    std::filesystem::create_directories(emptyDir, ec);
    if (!ec) {
      const auto result = akseq::codec::n64::buildSetFromExtractedFiles(emptyDir, MmlAbiId::Unknown);
      check(!result.ok() && result.error.code == Code::BadSignature,
            "empty directory is a BadSignature refusal (unrecognised layout)");
      std::filesystem::remove(emptyDir, ec);
    }
  }
}

// ---- group 6: real extracted directory (fixture gate, docs/167 §167.9.3) -----------------

std::string environmentText(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) == 0 && value != nullptr) {
    std::string out(value);
    std::free(value);
    return out;
  }
  return std::string();
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

std::string fixtureDirectory() {
  const std::string env = environmentText("AKSEQ_N64_DIR");
  std::string root = env;
#ifdef AKSEQ_N64_DIR
  if (root.empty()) root = std::string(AKSEQ_N64_DIR);
#endif
  if (root.empty()) return std::string();
  // THE FIXTURE VARIABLE NAMES THE REPOSITORY ROOT for every other N64 gate (the SM64 ROM lives under
  // `Mario64N64/`, the OoT ROM under `Zelda64N64/`, and the research extraction under the gitignored
  // `scratch/`). This gate wants an EXTRACTED SET DIRECTORY, so it accepts either the set itself (the old
  // convention) or resolves the two documented extraction locations from the root; a root with no extraction
  // yields an empty answer, and the section SKIPs (exit 3) - never a failure for a fixture that is not there.
  const auto isExtracted = [](const std::filesystem::path& dir) {
    std::error_code inner;
    return std::filesystem::is_regular_file(dir / "segments" / "Audioseq", inner) ||
           (std::filesystem::is_regular_file(dir / "sound_data.ctl", inner) &&
            std::filesystem::is_regular_file(dir / "sound_data.tbl", inner));
  };
  const std::filesystem::path candidate(root);
  if (isExtracted(candidate)) return candidate.string();
  const std::filesystem::path censusOot = candidate / "scratch" / "n64" / "work" / "census" / "oot";
  if (isExtracted(censusOot)) return censusOot.string();
  const std::filesystem::path extractionOot = candidate / "scratch" / "n64" / "work" / "oot";
  if (isExtracted(extractionOot)) return extractionOot.string();
  return std::string();
}

void testRealExtractedDirectory() {
  std::printf("-- real extracted directory (fixture-gated) --\n");
  const std::string directory = fixtureDirectory();
  if (directory.empty()) {
    std::printf("SKIP n64_set: real extracted-directory section (AKSEQ_N64_DIR is not set)\n");
    return;
  }
  std::string detail;
  const auto built = akseq::codec::n64::buildSetFromExtractedFiles(directory, MmlAbiId::Unknown, &detail);
  if (!built.ok()) {
    std::printf("  loader refused with %s (\"%s\")\n", akseq::base::codeName(built.error.code),
                built.error.detail.c_str());
    check(false, "the fixture directory loads as an N64 set");
    return;
  }
  check(true, "the fixture directory loads as an N64 set");
  const N64SetImage& set = *built;
  std::printf("  layout report:\n%s", set.locatorNote.c_str());
  std::size_t sequenceBlobs = 0;
  std::size_t otherBlobs = 0;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind == N64BlobKind::Sequence) {
      ++sequenceBlobs;
    } else {
      ++otherBlobs;
    }
  }
  std::printf("  built set image: %zu bytes, %zu blob(s) (%zu sequence, %zu other)\n", set.bytes.size(),
              set.blobs.size(), sequenceBlobs, otherBlobs);
  check(!set.bytes.empty(), "the built set image is non-empty");
  check(set.abiHint != MmlAbiId::Unknown, "the loader derived an ABI from the layout");
  check(set.blobCount(N64BlobKind::Sequence) >= 1u, "the set carries at least one Sequence blob");
  check(set.blobCount(N64BlobKind::AudioTables) == 1u, "the set carries one AudioTables blob");
  check(set.blobCount(N64BlobKind::EngineTable) == 1u, "the set carries a provenance EngineTable blob");

  // The descriptor payload is the loader's own sub-format: parse it back and cross-check the sequence count
  // against the packed Sequence blobs (self-consistency, no hard-coded corpus numbers).
  const auto tables = akseq::codec::n64::parseAudioTables(set.blob(N64BlobKind::AudioTables));
  check(tables.ok(), "the AudioTables blob parses with parseAudioTables");
  if (tables.ok()) {
    std::size_t sequenceEntries = 0;
    std::size_t fontOrCtlEntries = 0;
    for (const N64DescriptorTable& table : *tables) {
      if (table.kind == N64DescriptorKind::SequenceTable) {
        for (const N64DescriptorEntry& entry : table.entries) {
          if (entry.size != 0) ++sequenceEntries;
        }
      } else if (table.kind == N64DescriptorKind::Sm64SequenceTable) {
        sequenceEntries = table.entries.size();
      } else if (table.kind == N64DescriptorKind::SoundfontTable ||
                 table.kind == N64DescriptorKind::Sm64CtlTable) {
        fontOrCtlEntries = table.entries.size();
      }
    }
    check(sequenceEntries == set.blobCount(N64BlobKind::Sequence),
          "descriptor sequence table entry count equals the packed Sequence blob count (" +
              std::to_string(sequenceEntries) + " vs " + std::to_string(set.blobCount(N64BlobKind::Sequence)) +
              ")");
    check(fontOrCtlEntries > 0u, "descriptor payload carries the soundfont/ctl records");
  }

  const auto parsed = akseq::codec::n64::parseSetImage(set.bytes);
  check(parsed.ok(), "the built image parses back");
  if (!parsed.ok()) return;
  check(parsed->bytes == set.bytes, "parse(build(dir)) preserves the exact wire bytes");
  check(parsed->blobs.size() == set.blobs.size(), "parse(build(dir)) preserves the blob count");
  check(parsed->blobCount(N64BlobKind::Sequence) == set.blobCount(N64BlobKind::Sequence),
        "parse(build(dir)) preserves the Sequence blob count");
  bool identity = true;
  for (const N64SetBlob& blob : set.blobs) {
    const auto lhs = set.blob(blob.kind);
    const auto rhs = parsed->blob(blob.kind);
    if (lhs.size() != rhs.size() || !std::equal(lhs.begin(), lhs.end(), rhs.begin())) identity = false;
  }
  check(identity, "every blob kind's payload survives build→parse");
}

}  // namespace

int main() {
  std::printf("n64_set: N64 set-image container tests (docs/168 N4a)\n");
  testEnvelopeLayout();
  testRoundTrips();
  testRefusals();
  testAudioTablesPayload();
  testLoaderRefusals();

  const std::string directory = fixtureDirectory();
  const bool fixturePresent = !directory.empty();
  if (fixturePresent) testRealExtractedDirectory();

  if (gFailures != 0) {
    std::printf("FAIL n64_set: %d failure(s)\n", gFailures);
    return 1;
  }
  if (!fixturePresent) {
    std::printf("SKIP n64_set: synthetic section passed; real extracted-directory section skipped "
                "(no AKSEQ_N64_DIR)\n");
    return 3;  // CTest maps 3 to SKIPPED (SKIP_RETURN_CODE 3); never a vacuous pass
  }
  std::printf("PASS n64_set: all checks green\n");
  return 0;
}
