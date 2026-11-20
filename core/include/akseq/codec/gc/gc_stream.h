// Akao Sequencer — GameCube/Wii JAudio streamed audio: the AST (STRM/BLCK) decoder.
//
// THE FORMAT. An AST is a 0x40-byte `STRM` header followed by `BLCK` chunks. Each BLCK holds one slice of every
// channel: `BLCK`, a u32 data size PER CHANNEL, six per-channel ADPCM history pairs (last, penult) at +0x08..+0x1F,
// then the channel data at +0x20: channel 0's bytes, channel 1's bytes, and so on. The ADPCM payload is a sequence
// of 9-byte AFC frames (1 header byte + 8 data bytes = 16 nibbles): the header's high nibble is a scale exponent
// and the low nibble selects one of 16 predictor coefficient pairs (the GameCube AFC table), decoded as
// `((nibble * scale) << 11 + c1*hist1 + c2*hist2) >> 11` with the frame's histories carried per channel. This was
// measured on `room_vol2.ast`: 10080 bytes per channel divide into 1120 frames of 9, and 1120 x 16 x 155 blocks
// matches the header's 2,776,096 samples.
//
// PCM16 streams (format 1) are decoded as interleaved s16. MEASURED 2026-11-19 on Super Mario Galaxy: all 74 of its

// streams are format 1, 16-bit, 32 kHz (59 stereo looped, 4 stereo one-shot, 11 four-channel looped), and 11 of

// them END MID-BLOCK: the encoder writes only the samples that exist, so the last BLCK overruns the file. That

// final block is clamped to the bytes present (whole s16 samples, whole AFC frames), decoded, and the walk stops;

// refusing it lost the whole track.
//
// The decoder returns interleaved float PCM at the stream's own rate and carries the loop points, so the player can
// loop the ambience without resampling metadata.
#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

struct GcStreamInfo {
  std::uint16_t format = 0;      // 0 = BRR ADPCM, 1 = PCM16
  std::uint16_t bitDepth = 0;
  std::uint16_t channels = 0;
  std::uint32_t sampleRate = 0;
  std::uint32_t totalSamples = 0;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  bool loops = false;
};

struct GcStream {
  GcStreamInfo info;
  // Interleaved float samples in [-1, 1], `info.channels` values per frame.
  std::vector<float> pcm;
};

// One streamed-audio file the catalogue can list (the bytes are the AST file verbatim).
struct GcStreamDocument {
  std::string name;                 // "zeldam16.ast"
  std::vector<std::uint8_t> bytes;  // the AST bytes, verbatim
};

// Scan a directory tree for `*.ast` files (the disc layout keeps them in `AudioRes/Stream/`) and return them.
// This is the catalogue seam for discs whose music is streamed (Zelda Collection Japan, Wind Waker demo cues).
[[nodiscard]] Result<std::vector<GcStreamDocument>> listGcStreamsFromDirectory(
    const std::filesystem::path& root);

// Decode an AST/STRM file. Refuses by name: a non-STRM magic, an unsupported format/bit depth, a truncated block,
// a block whose channel data is short, and an output larger than `maxFrames` (a decompression/bomb guard).
[[nodiscard]] Result<GcStream> decodeGcStream(std::span<const std::uint8_t> bytes,
                                              std::size_t maxFrames = 20u * 60u * 48000u);

// Read only the STRM header (rate, channels, total samples, loop points) without decoding audio.
[[nodiscard]] Result<GcStreamInfo> probeGcStream(std::span<const std::uint8_t> bytes);

}  // namespace akseq::codec::gc
