// Akao Sequencer — Sony PSY-Q `libsnd` SEQ + VAB input driver (FF5 PSX, FF Origins FF1).
//
// The format is documented by Sony's own PSY-Q 4.7 manuals (FileFormat47 ch. 4, LibOver47 ch. 15,
// LibRef47 ch. 14) and measured end to end on both corpora in docs/100 (FF5 PSX) and docs/101 (FF1
// Origins). This header is the driver contract; the decode and the conversion into the canonical
// FF7-shaped model live in the .cpp.
//
// WHAT THE TWO CORPORA LOOK LIKE IN A FLATTENED IMAGE (docs/100 §1, docs/101 §1):
//
//   FF5 PSX    a per-song PS-X EXE overlay whose text begins with the 12-byte pack descriptor
//              `{u32 2, u32 0x0C, u32 seq_off}`, a `pBAV` VAB v7 header+tables at +0x0C and the
//              `pQES` SEQ v1 at +seq_off; the sample bodies live in `ff5.psflib` at 0x80120000
//              (215,712 bytes of raw VAG bodies, no headers) and the VAB's size table indexes them.
//
//   FF1 PSX    a self-contained game image whose high RAM holds the song's own VAB+SEQ pair (the VAB
//              is complete — tables plus sample bodies), at 0x80194000 in 33 documents and
//              0x80150000 in three; the SEQ begins exactly at `vab + VAB.total_size`.
//
// Both are Sony SEQ v1: 480 ticks/quarter, big-endian header fields after the little-endian `pQES`
// tag, delta-VLQ + running-status events, note-off = note-on with velocity 0, pitch bend 14-bit
// LSB-first centred on 0x2000, and the CC99=20 / CC6=127 / CC99=30 loop protocol (docs/100 §2).
#pragma once

#include "akseq/codec/psx/psx_common.h"

#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::psx {

// Structural, cheap detection (docs/83 §2 rule 3): the image must carry a plausible Sony SEQ+VAB
// pack. It must never claim an FF8/FF9 image (those are AKAO) or an SNTp image; the registry asks the
// AKAO drivers first and this predicate is written to be false for them anyway (no pQES/pBAV pair).
[[nodiscard]] bool looksLikeSonySeqImage(std::span<const std::uint8_t> image,
                                         std::uint32_t imageVma) noexcept;

// "ff5psx" or "ff1psx", or "" when neither packaging matches. The adapter's detection uses this so a
// driver id says which game's set the bytes are, never the caller's file name.
[[nodiscard]] std::string sonySeqGameId(std::span<const std::uint8_t> image,
                                        std::uint32_t imageVma) noexcept;

// Decode one flattened image into the canonical model. `image` must be the flattened PSF program
// (a `.psf`/`.minipsf` chain: see `psf::loadChain` + `psf::flatten`), so for FF5 it carries the song
// overlay at its load address and the `ff5.psflib` image under it.
[[nodiscard]] Result<PsxImport> importSonySeq(std::span<const std::uint8_t> image,
                                              std::uint32_t imageVma,
                                              const PsxImportOptions& options = {});

}  // namespace akseq::codec::psx
