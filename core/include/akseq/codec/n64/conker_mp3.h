// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64): the streamed MP3 voices.
//
// WHAT THE GAME DOES (measured on the US ROM, the decompilation read as a guideline):
//   * A compact sequence carries the MP3 trigger pair as controllers: CC27 sets the player's major and
//     CC26 asks for `major * 100 + value` (`n_cspctrl.c`: `__n_cspMP3Major` / `__n_cspMP3Trigger`).
//     The call is `__conker_audio_1263C(id, 0x7fff, 0x40)` — volume full, pan centre.
//   * The stream's BYTES are not in the sequence. They live in asset bank 0x16, one record per stream
//     (453 non-empty records). The game decodes MPEG-2 Layer III in software and mixes the PCM itself.
//   * Some streams carry embedded lip-sync records: after any frame whose copyright bit is set, one
//     NUL-terminated record precedes the next frame. A normal MP3 decoder cannot skip those, so this
//     module rebuilds a clean frame stream before handing it to the decoder.
//
// The import decodes each triggered stream ONCE and carries the PCM as a bank sample plus a note at the
// trigger tick, so playback and every export hear the vocal the sequence asks for.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/conker.h"

#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// One MP3 request the sequence makes. `resource` is the value the game's adapter resolves in bank 0x16.
struct ConkerMp3Trigger {
  int sourceTick = 0;
  int resource = -1;
  int major = 0;
  int minor = 0;
};

// Every CC26 trigger in the sequence, in the order the player sees them. CC27 is global to the player
// and persists until the next CC27, exactly as `seqp->field36` does.
[[nodiscard]] std::vector<ConkerMp3Trigger> conkerMp3Triggers(const ConkerSequence& sequence);

// One decoded stream, downmixed to mono (the corpus is mono; a stereo stream is averaged).
struct ConkerMp3Pcm {
  std::vector<std::int16_t> pcm;
  int sampleRate = 0;
  int sourceChannels = 0;
  int frames = 0;
  int framesWalked = 0;   // MPEG frames the clean stream carries
  int cueRecords = 0;     // embedded NUL-terminated records skipped after copyright frames
  int trailingBytes = 0;  // bytes after the last walked frame (cue/tag data or a truncated frame)
};

// Decode one raw bank-0x16 stream: walk its frames, strip the embedded cue records, then decode the clean
// frame stream with dr_mp3. A stream with no decodable frame is refused by name.
[[nodiscard]] Result<ConkerMp3Pcm> decodeConkerMp3Stream(std::span<const std::uint8_t> bytes);

// The set-image blob for one stream: a 4-byte big-endian resource id followed by the original stream bytes.
struct ConkerMp3Blob {
  int resource = -1;
  std::span<const std::uint8_t> bytes;
};

[[nodiscard]] Result<ConkerMp3Blob> parseConkerMp3Blob(std::span<const std::uint8_t> blob);
[[nodiscard]] std::vector<std::uint8_t> makeConkerMp3Blob(int resource,
                                                          std::span<const std::uint8_t> bytes);

}  // namespace akseq::codec::n64
