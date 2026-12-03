// Akao Sequencer — GameCube JAudio: the OUTPUT-SIDE PS1 bake (the named fallback target).
//
// WHERE THIS SITS IN THE PIPELINE. The input side does NOT convert samples: `gc_hub_material.h` hands the hub
// the source's sample bytes in their own encoding ("gc_adpcm4"), and a target engine converts only what it
// cannot sound (docs/189 D189-4). This module is that conversion for the PlayStation engine, i.e. the
// OUTPUT-side bake used when a GC song plays through the named PS1 SPU fallback until a GameCube DSP renderer
// exists (docs/189 D189-6, the user's "we'll probably have to support the DSP but that seems like something
// we'd do later"). It decodes GC ADPCM4, resamples to the target rate, and re-encodes with
// `play::encodeSpuAdpcm`.
//
// WHAT IS MEASURED AND WHAT IS NOT. The instrument/key-region/velocity-region/wave resolution and the
// ADPCM4 both are measured (`[V]`); the GC envelope material (OSCT/ENVT, the v1 oscillator tables) is `[?]`,
// so this mapping uses the same transparent envelope the IT import uses (a measured S-DSP shape: instant
// attack, full sustain, shortest release — `it_bank.cpp`'s `noEnvelopeAdsrFields`) and reports it. The
// velocity region's volume/pitch scaling and percussion maps are not projected in this increment either;
// each is a named report line, never a silent default (S-13).
//
// Pure function of bytes plus a caller-supplied wave-archive loader (the loader owns file I/O; docs/83 §2).

#pragma once

#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/gc_material.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::gc {

struct GcPsxBakeOptions {
  // The SPU RAM destination the mapped sample section is written at (the importers use 0x1010).
  std::uint32_t spuDest = 0x1010;
  // The rate the PSX engine sounds at; a GC wave at another rate is resampled to this one.
  double targetRate = 44100.0;
  // For PCM targets like Impulse Tracker: skip unused palette programs, skip PSX ADPCM encoding & loop-block
  // resampling, skip 16 kHz ARAM compaction, and publish exact hub PCM in `bank.sourcePcm` with matching
  // `(sampleRate = effRate, rootKey = baseUnity)`.
  bool pcmOnlyForUsedPrograms = false;
};

// Returns a wave archive's bytes by its WSYS name ("ZeldaPakSE_0.aw", ...). The caller (the set loader)
// owns the file I/O; the codec stays a pure function of the bytes it is given.
using GcWaveArchiveLoader = std::function<std::span<const std::uint8_t>(std::string_view archiveName)>;

struct GcPsxBakeStats {
  std::size_t instrumentsSeen = 0;
  std::size_t articulations = 0;     // instruments that produced a mapped sample
  std::size_t instrumentsSkipped = 0;
  std::size_t wavesMissing = 0;
  std::size_t samplesResampled = 0;
  std::size_t samplesLooped = 0;
  std::size_t encodedBytes = 0;
};

struct GcPsxBakeResult {
  play::AkaoBank bank;
  GcPsxBakeStats stats;
  std::vector<std::string> report;  // import-report lines: what was not projected, and the counts
};

// Bake one bank of an audio archive to PSX ADPCM for the PS1 fallback engine. A bank with no
// mappable instrument is a named refusal.
[[nodiscard]] Result<GcPsxBakeResult> bakeGsBankToPsxAdpcm(const GcAudioArchive& archive,
                                                        const GcBank& source,
                                                        const GcWaveArchiveLoader& loadArchive,
                                                        const GcPsxBakeOptions& options = {});

// ONE INSTRUMENT THE SONG ACTUALLY USES, named by the document's own (bank, program) pair.
struct GcInstrumentRequest {
  int bankId = -1;
  int program = -1;
};

// Bake only the requested (bank, program) instruments into ONE bank whose program slots are the request
// indices: `programMap[slot]` is the articulation the fallback Player should sound for that slot. This is the
// multi-bank fallback (a TP document selects its bank per track), and it also keeps the baked bank to the
// instruments the song uses instead of every row of every bank.
[[nodiscard]] Result<GcPsxBakeResult> bakeGcSelectedInstruments(
    const GcAudioArchive& archive, const std::vector<GcInstrumentRequest>& requests,
    const GcWaveArchiveLoader& loadArchive, const GcPsxBakeOptions& options = {});

// Bake any hub-native PCM song (Wii BRSAR/RBNK or JAI v1) into a portable `play::AkaoBank` so the session,
// mapping modal, Convert Original, and PSX/SNES/N64 targets share one source sample bank instead of failing
// with "missing sample bank". `programAdsrFields` optionally supplies custom 8-byte AKAO ADSR fields by
// program id (otherwise uses the documented transparent full-sustain envelope).
[[nodiscard]] Result<GcPsxBakeResult> bakeHubMaterialToAkaoBank(
    const hub::HubScore& score, const play::GcNativeMaterial& material,
    const std::map<int, std::array<std::uint8_t, 8>>& programAdsrFields = {},
    const GcPsxBakeOptions& options = {});

}  // namespace akseq::codec::gc
