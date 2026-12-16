#pragma once

// A per-session cache of the decoded and PS1-ADPCM-encoded Conker sample rows.
//
// WHY. Every Conker song is a sequence over ONE B1 bank; building a song's playable bank decoded and
// re-encoded the samples it uses, which measured 0.6-2.7 seconds per song and made switching music in
// Conker slow. The cache is keyed by the actual sample/wave bytes and the options that choose the
// encoding, so a row reused by a later song is the same PCM and the same encoded blocks. It is an
// optional handle: callers that pass no cache (the default) keep the pure bytes-in builder unchanged.
//
// It is deliberately NOT a global: the shell owns one per session, and the key includes the source
// sample hash, so a later ROM cannot reuse another ROM's row.

#include <cstddef>
#include <cstdint>
#include <memory>

namespace akseq::codec::n64 {

class ConkerSampleCache {
 public:
  ConkerSampleCache();
  ~ConkerSampleCache();
  ConkerSampleCache(const ConkerSampleCache&) = delete;
  ConkerSampleCache& operator=(const ConkerSampleCache&) = delete;
  ConkerSampleCache(ConkerSampleCache&&) = delete;
  ConkerSampleCache& operator=(ConkerSampleCache&&) = delete;

  [[nodiscard]] std::size_t entryCount() const;
  [[nodiscard]] std::uint64_t hitCount() const;
  [[nodiscard]] std::uint64_t missCount() const;
  [[nodiscard]] std::size_t cachedBytes() const;

 private:
  struct Impl;
  friend struct ConkerSampleCacheAccess;
  std::unique_ptr<Impl> impl_;
};

}  // namespace akseq::codec::n64
