// Akao Sequencer — GameCube JAudio: the INPUT-SIDE material for the central hub (source encoding preserved).
//
// WHERE THIS SITS IN THE PIPELINE. An input driver's job is to hand the hub the source's material in the
// source's own encoding; an output target converts only what it cannot sound (docs/189 D189-2/D189-4: "material
// keeps its source encoding until an engine needs it"). So this module does NOT transcode: every sample it
// emits is a `GcHubSampleMaterial` whose `frames` are the wave's GC ADPCM4 bytes exactly as stored in the
// `.aw`, with its loop points, sample rate and root key, and whose `encoding` is "gc_adpcm4" — the token a hub
// sample carries until a target engine decodes it. Instrument regions point at those samples by id.
//
// The measured facts behind the material come from `gc_audio_archive.h` (docs/194 §194.6): the bank's
// instrument/key-region/velocity-region records name (wsysId, waveId); the wave system maps that to an `.aw`
// archive plus start/length/rate/loop/root key; the frames are GC ADPCM4 (9 bytes / 16 samples).
//
// WHAT IS NOT REPRESENTED (named, never defaulted): this module carries samples and key/velocity regions only;
// the instrument envelope is projected by `gc_import` as hub ADSR lanes (docs/194 §194.11) and the JAS
// pitch/pan/FX oscillators are still not sounded. Velocity-region pitch scaling is a separate named gap. Each is
// a report line; a later increment either measures them or the hub projection records them as not projected.
//
// Pure function of bytes plus a caller-supplied wave-archive loader.

#pragma once

#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// One sample in its SOURCE encoding, as the hub will carry it.
struct GcHubSampleMaterial {
  std::string id;            // namespaced: "gc:<bankId>:<archive>#<waveIndex>"
  std::string name;          // the `.aw` archive name + wave index (the source's own naming, never invented)
  std::string encoding;      // "gc_adpcm4" until a target engine converts it (docs/189 D189-4)
  std::uint32_t sampleRate = 44100;
  int rootKey = 60;
  std::uint32_t encodedBytes = 0;
  bool loops = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t sampleCount = 0;
  std::vector<std::uint8_t> frames;  // GC ADPCM4 frames, exactly as stored
};

// One instrument region: a key span selecting a sample, with the source's own velocity-region volume.
struct GcHubRegion {
  int lowKey = 0;
  int highKey = 127;
  std::string sample;      // matches a GcHubSampleMaterial::id
  double volume = 1.0;     // the velocity region's volume, clamped to 0..1 for the hub level law
  // The source's own pitch multiplier (the JAS drum table's `Pmap` +0x08; docs/194 §194.7). 1.0 everywhere else,
  // including every melodic region, so the hub's default is the old behaviour.
  double pitchRatio = 1.0;
  // The drum key's pan (-1..1) from the Pmap byte at +0x0C; unset for melodic regions (the hub then inherits the
  // track's pan).
  std::optional<double> pan;
  // THE REGION'S VELOCITY WINDOW, 0..127 (2026-12-01). A JAudio key region can split its keys into velocity
  // layers; each layer is projected as its own region with this window, and the hub carries it on to the SF2
  // export's `velRange` zones. The full range is the neutral value every one-layer instrument has.
  int velocityLow = 0;
  int velocityHigh = 127;
};

struct GcHubInstrumentMaterial {
  std::string id;          // "gc:<bankId>:program<program>"
  int program = 0;
  bool percussion = false;
  std::vector<GcHubRegion> regions;
};

struct GcHubMaterial {
  std::vector<GcHubSampleMaterial> samples;
  std::vector<GcHubInstrumentMaterial> instruments;
  std::vector<std::string> notProjected;  // report lines for the facts this increment cannot carry
};

struct GcHubMaterialOptions {
  // A corrupt archive claiming gigabytes must be a named refusal, not an allocation.
  std::uint32_t maxEncodedBytes = 64u * 1024u * 1024u;
};

// What this module needs from the caller: the bytes of one `.aw` wave archive by its WSYS name.
using GcWaveArchiveLoader = std::function<std::span<const std::uint8_t>(std::string_view archiveName)>;

// The bank with this id, or nullptr (the driver picks the bank the sequence's 0xE2 command names).
[[nodiscard]] const GcBank* findBank(const GcAudioArchive& archive, int bankId);

// Build the hub material for one bank: samples in source encoding, instruments with key regions.
[[nodiscard]] Result<GcHubMaterial> buildHubMaterial(const GcAudioArchive& archive, const GcBank& source,
                                                     const GcWaveArchiveLoader& loadArchive,
                                                     const GcHubMaterialOptions& options = {});

}  // namespace akseq::codec::gc
