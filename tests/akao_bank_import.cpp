// Akao Sequencer — "Import from input": one source sample brought into a target bank (docs/87 mapping round).
//
// WHAT THIS PINS. The mapping modal's new "Import from input" choice calls
// `play::importArticulationFromBank`, which rewrites a bank: decodes a source articulation's SPU-ADPCM,
// re-encodes it, appends it to the target bank's primary sample section, adds an articulation and a name,
// and maps a program onto it. A bank is what the Player uploads to SPU RAM and what the exporter reads, so
// every one of those changes is measured here on synthetic banks built with the project's own encoder:
//
//   [1] a one-shot import: the section grows by the source stream's bytes, the articulation appends with its
//       tuning and envelope COPIED, its address is the builder's cursor rule (spuDest + offset), the program
//       map points at it, and the target still resolves existing programs unchanged;
//   [2] a looped import: the loop flags round-trip (the new articulation's spuLoop is the loop block's
//       address, and the encoded stream is looped again), because a loop that silently becomes a one-shot
//       changes the instrument's whole character;
//   [3] the extent rule: the imported bytes stop where the NEXT articulation in the same section begins, so
//       the following instrument's bytes are not decoded into this one;
//   [4] the refusals: an image-based target (fixed sections) and a source articulation with no sample are
//       refused with a named error and a NON-mutated target, because a sample that would never be heard must
//       not be accepted as though it had been imported;
//   [5] determinism: the same import into two copies produces identical bytes and addresses.
//
// Fixture-free: both banks are built here from PCM this file generates, through `encodeSpuAdpcm`.

#include "akseq/play/akao_bank.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using akseq::play::AkaoArticulation;
using akseq::play::AkaoBank;
using akseq::play::AkaoSampleCollection;
using akseq::play::AdpcmStream;
using akseq::play::ImportedArticulation;
using akseq::play::encodeSpuAdpcm;
using akseq::play::importArticulationFromBank;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// A waveform with enough movement that the encoder's round trip is worth measuring: a sine plus a ramp.
std::vector<std::int16_t> makePcm(std::size_t samples, double frequency) {
  std::vector<std::int16_t> pcm(samples);
  for (std::size_t i = 0; i < samples; ++i) {
    const double phase = 2.0 * 3.14159265358979 * frequency * static_cast<double>(i) / 44100.0;
    const double value = 9000.0 * std::sin(phase) + 200.0 * (static_cast<double>(i) / 32.0 - 4.0);
    pcm[i] = static_cast<std::int16_t>(value);
  }
  return pcm;
}

// One articulation whose sample occupies [offset, offset + bytes) of the bank's primary section.
AkaoArticulation makeArticulation(std::uint32_t spuStart, std::uint32_t spuLoop, int unityKey) {
  AkaoArticulation art;
  art.spuStart = spuStart;
  art.spuLoop = spuLoop;
  art.unityKey = unityKey;
  art.fineTuneCents = 7;
  art.adsrFields = {1, 2, 3, 4, 5, 0, 1, 2};
  art.adsr = akseq::play::adsrFromFields(art.adsrFields.data());
  art.storedRateHz = 44100;
  return art;
}

// A flat builder-style bank: one primary section at `spuDest`, no `collections`.
AkaoBank makeFlatBank(std::uint32_t spuDest) {
  AkaoBank bank;
  bank.spuDest = spuDest;
  bank.programMap.assign(128, -1);
  return bank;
}

// Encode `pcm` and append it as one articulation named `name`, returning the articulation index.
std::size_t appendSample(AkaoBank& bank, const std::vector<std::int16_t>& pcm, std::int64_t loopStart,
                         const std::string& name, int program, int unityKey) {
  const AdpcmStream encoded = encodeSpuAdpcm(pcm, loopStart);
  const std::uint32_t spuStart = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
  bank.samples.insert(bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
  AkaoArticulation art = makeArticulation(
      spuStart, encoded.looped ? spuStart + static_cast<std::uint32_t>(encoded.loopBlock) * 16u : spuStart,
      unityKey);
  bank.articulations.push_back(art);
  bank.articulationNames.push_back(name);
  bank.programMap[static_cast<std::size_t>(program)] = static_cast<std::int32_t>(bank.articulations.size() - 1);
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  return bank.articulations.size() - 1;
}

// ---------------------------------------------------------------------------------------------------
// [1] A ONE-SHOT IMPORT
// ---------------------------------------------------------------------------------------------------
void oneShotImport() {
  std::printf("[1] a one-shot sample is copied in with its tuning and envelope\n");
  const std::vector<std::int16_t> sourcePcm = makePcm(28 * 12, 220.0);
  AkaoBank source = makeFlatBank(0x2000);
  const std::size_t sourceArt = appendSample(source, sourcePcm, -1, "source tone", 5, 69);
  check(source.articulations.size() == 1, "the source bank holds one articulation");

  AkaoBank target = makeFlatBank(0x1000);
  const std::vector<std::int16_t> targetPcm = makePcm(28 * 4, 440.0);
  appendSample(target, targetPcm, -1, "existing target tone", 3, 60);
  const std::uint32_t oldSampleBytes = target.sampleSize;
  const std::uint32_t expectedAddress = target.spuDest + oldSampleBytes;

  ImportedArticulation imported = importArticulationFromBank(target, source, sourceArt, "imported tone");
  check(imported.ok(), "the import succeeds");
  check(target.articulationCount() == 2, "the target now holds two articulations");
  check(target.articulationNames.size() == 2 && target.articulationNames[1] == "imported tone",
        "the imported articulation keeps its name");
  check(imported.articulation == 1, "the report names the appended articulation index");
  check(target.articulations[1].spuStart == expectedAddress,
        "the sample lands at spuDest + the old section size (the builders' cursor rule)");
  check(imported.spuStart == expectedAddress, "the report carries the address");
  check(target.sampleSize == target.samples.size(), "sampleSize follows the grown section");
  check(target.sampleSize > oldSampleBytes, "the section grew by the encoded stream");
  check(!imported.looped, "a one-shot stays a one-shot");
  check(target.articulations[1].spuLoop == target.articulations[1].spuStart,
        "a one-shot's repeat address is its own start");
  check(target.articulations[1].adsrFields == source.articulations[sourceArt].adsrFields,
        "the envelope fields are copied from the source articulation");
  check(target.articulations[1].unityKey == source.articulations[sourceArt].unityKey &&
            target.articulations[1].fineTuneCents == source.articulations[sourceArt].fineTuneCents,
        "the tuning is copied, so the sample sounds at the pitch it did");
  check(imported.snrDb > 10.0, "the re-encode is measured and is not a different signal");
  check(imported.program >= 0, "a program number was allocated");
  check(target.articulationForProgram(imported.program) == imported.articulation,
        "the target bank's program map resolves the new program to the imported articulation");
  check(target.articulationForProgram(3) == 0, "the target's own program mapping is unchanged");
}

// ---------------------------------------------------------------------------------------------------
// [2] A LOOPED IMPORT
// ---------------------------------------------------------------------------------------------------
void loopedImport() {
  std::printf("[2] a looped sample keeps its loop through the copy\n");
  const std::vector<std::int16_t> sourcePcm = makePcm(28 * 16, 330.0);
  AkaoBank source = makeFlatBank(0x2000);
  const std::size_t sourceArt = appendSample(source, sourcePcm, 28 * 4, "looped source", 1, 65);
  check(source.articulations[sourceArt].spuLoop > source.articulations[sourceArt].spuStart,
        "the synthetic source really is looped");

  AkaoBank target = makeFlatBank(0x1000);
  appendSample(target, makePcm(28 * 8, 550.0), -1, "target", 0, 60);
  const ImportedArticulation imported =
      importArticulationFromBank(target, source, sourceArt, "imported looped", 64);
  check(imported.ok(), "the looped import succeeds");
  check(imported.looped, "the imported sample is still looped");
  check(imported.program == 64, "an explicit program number is honoured");
  const AkaoArticulation& art = target.articulations[imported.articulation];
  check(art.spuLoop > art.spuStart, "the new articulation carries a repeat address above its start");
  // THE LOOP OFFSET IS THE SOURCE'S OWN, in bytes-from-start terms: the encoder re-encodes the identical
  // block-aligned loop, so the distance start -> repeat is unchanged.
  const std::uint32_t sourceOffset = source.articulations[sourceArt].spuLoop -
                                     source.articulations[sourceArt].spuStart;
  const std::uint32_t importedOffset = art.spuLoop - art.spuStart;
  check(importedOffset == sourceOffset, "the loop's byte offset from the sample start is preserved");
  check(target.articulationForProgram(64) == imported.articulation,
        "the explicit program resolves to the imported articulation");
}

// ---------------------------------------------------------------------------------------------------
// [3] THE EXTENT RULE: the next articulation's bytes must not be decoded into this one
// ---------------------------------------------------------------------------------------------------
void extentRule() {
  std::printf("[3] the sample ends where the next articulation begins\n");
  AkaoBank source = makeFlatBank(0x2000);
  appendSample(source, makePcm(28 * 6, 200.0), -1, "first", 1, 60);
  appendSample(source, makePcm(28 * 30, 800.0), -1, "second", 2, 60);
  const std::size_t expectedSamples = 28 * 6;  // the first stream only
  const ImportedArticulation imported =
      importArticulationFromBank(source, source, 0, "copied first into itself");
  check(imported.ok(), "importing into a copy-sized bank succeeds");
  check(imported.samples == expectedSamples,
        "only the first articulation's stream was decoded (" + std::to_string(imported.samples) + " of " +
            std::to_string(expectedSamples) + " PCM samples)");
}

// ---------------------------------------------------------------------------------------------------
// [4] THE REFUSALS
// ---------------------------------------------------------------------------------------------------
void refusals() {
  std::printf("[4] refusals: an image-based target, a sample-less source, a bad index\n");
  const std::vector<std::int16_t> pcm = makePcm(28 * 4, 300.0);
  AkaoBank source = makeFlatBank(0x2000);
  const std::size_t sourceArt = appendSample(source, pcm, -1, "tone", 1, 64);
  // A source articulation with no sample assigned (percussion/noise voices are this shape).
  AkaoArticulation silent;
  silent.spuStart = 0;
  source.articulations.push_back(silent);
  source.articulationNames.emplace_back("no sample");

  // An image-based target: `collections` non-empty means its sections live at fixed SPU addresses.
  AkaoBank image;
  image.spuDest = 0x1010;
  AkaoSampleCollection collection;
  collection.spuDest = 0x1010;
  collection.samples.assign(64, 0);
  image.collections.push_back(collection);
  image.articulations.push_back(source.articulations[0]);
  const std::size_t imageSizeBefore = image.collections[0].samples.size();
  ImportedArticulation refusedImage =
      importArticulationFromBank(image, source, sourceArt, "into image");
  check(!refusedImage.ok(), "an image-based target bank is refused");
  check(refusedImage.error.find("fixed SPU addresses") != std::string::npos,
        "the refusal names the structural reason");
  check(image.collections[0].samples.size() == imageSizeBefore, "a refused import does not mutate the target");

  AkaoBank target = makeFlatBank(0x1000);
  const std::size_t targetArtsBefore = target.articulations.size();
  ImportedArticulation refusedSilent =
      importArticulationFromBank(target, source, source.articulations.size() - 1, "silent");
  check(!refusedSilent.ok(), "a source articulation with no sample is refused");
  check(target.articulations.size() == targetArtsBefore, "the target is unchanged after that refusal");

  ImportedArticulation refusedIndex = importArticulationFromBank(target, source, 999, "bogus");
  check(!refusedIndex.ok(), "an out-of-range source articulation is refused");
  check(target.articulations.empty() && target.samples.empty(), "the target is untouched");
}

// ---------------------------------------------------------------------------------------------------
// [5] DETERMINISM
// ---------------------------------------------------------------------------------------------------
void determinism() {
  std::printf("[5] the same import produces the same bytes and addresses\n");
  const std::vector<std::int16_t> pcm = makePcm(28 * 10, 260.0);
  AkaoBank source = makeFlatBank(0x2000);
  const std::size_t sourceArt = appendSample(source, pcm, 28 * 3, "tone", 1, 66);
  AkaoBank targetA = makeFlatBank(0x1000);
  AkaoBank targetB = makeFlatBank(0x1000);
  const ImportedArticulation a = importArticulationFromBank(targetA, source, sourceArt, "tone");
  const ImportedArticulation b = importArticulationFromBank(targetB, source, sourceArt, "tone");
  check(a.ok() && b.ok(), "both imports succeed");
  check(targetA.samples == targetB.samples, "the encoded sections are byte-identical");
  check(a.spuStart == b.spuStart && a.spuLoop == b.spuLoop && a.program == b.program,
        "the addresses and the allocated program are identical");
}

}  // namespace

int main() {
  std::printf("akao_bank_import: 'Import from input' brings one source sample into a target bank\n");
  oneShotImport();
  loopedImport();
  extentRule();
  refusals();
  determinism();
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
