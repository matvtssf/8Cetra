// Akao Sequencer — FFX / Square PS2 (BGM + WD) input driver.
//
// THE FORMAT is documented by docs/123 (the P0 research report): §123.2 the BGM header and
// sequential track layout, §123.3 the 128-opcode table with measured operand widths, §123.5 the
// WD bank/region/sample layout. This header is the driver contract; the decode lives in the .cpp.
//
// WHAT THIS DRIVER RECEIVES. Not a container: the already-extracted `music/data/musicNNN.bgm` and
// `wave/waveNNNN.wd` members of a `.minipsf2` (docs/123 §123.1). The PSF2 filesystem walk is
// `psf::parse`; this function is a pure function of the two member spans, exactly like the Sony
// and SNTp importers are pure functions of a flattened image.
//
// WHAT THE OUTPUT IS, in the FF7-shaped model the Player already speaks:
//   * one model track per BGM track (FFX tracks are already monophonic event lanes; max 37);
//   * note-on ops 0x10..0x13 paired with note-off 0x18/0x1A into model Note events (docs/123
//     counts 147,159 note-ONS across the corpus; after pairing the model carries fewer notes);
//   * one bank ARTICULATION PER WD REGION (region index = art index = program index after
//     flattening); program changes 0x20 resolve through the WD's key-split regions the way the
//     source driver does (region covering the key, else nearest) and a 0xA1 lands before the
//     next note only when the resolved articulation changes;
//   * volume/expression/pan pass through as raw model 0xA3/0xA8/0xAA operands (the FFX f() law
//     is measured in docs/123 §123.4);
//   * tempo 0x08 becomes a model 0xE8 period through the FF7 divisor (sony's tempoPeriodForUs
//     law duplicated here because that helper is file-local to sony_seq_import.cpp);
//   * loop markers 0x02/0x03 become 0xC8/0xCA on the track that carries them;
//   * P3 EFFECTS, all measured through the PSF-SPU-Player oracle (docs/123 §123.4/§123.8 item 5;
//     probe scratch/ps2/effects_probe.py): the sustain pedal 0x3C is BAKED INTO NOTE DURATIONS
//     (a note-off while the pedal is down releases at the pedal-up or track-end tick), LFO #1
//     0x40/0x41/0x47 becomes the Player's 0xB4/0xB5/0xB6 vibrato vocabulary, the pan LFO 0x50
//     becomes 0xBC/0xBD, the ADSR field overrides 0x31/0x34/0x35 become 0xAD/0xB1/0xB2, and the
//     per-track wet sends 0x60/0x61 become 0xC2/0xC3 at the event tick (a track with no 0x60 is
//     DRY). Anything approximated is counted and named in the diagnostics;
//   * the remaining corpus opcodes are REPORT-ONLY with their measurement (0x0A tick-inert,
//     0x0D audibly inert on single-WD containers, 0x3E the source allocator's note-slot pool,
//     0x28/0x29 unread scratch store, 0x7F a documented no-op). No corpus opcode is "dropped";
//     ops whose width is only known as "1 + varlen-helper" FAIL the import by name.
#pragma once

#include "akseq/codec/psx/psx_common.h"

#include <cstdint>
#include <span>

namespace akseq::codec::ps2 {

// Structural, cheap detection on RAW minipsf2 file bytes (docs/83 §2 rule 3): "PSF" + version
// 0x02, then a byte scan for the substring `ffx.psf2lib` (every FFX mini's `_lib` tag value,
// docs/123 §123.1). No filesystem walk, no parse — just enough to reject a PSF1/2SF and claim
// an FFX container before the real parse runs.
[[nodiscard]] bool looksLikePsf2Ffx(std::span<const std::uint8_t> container) noexcept;

// Decode one song's BGM + WD pair into the canonical model. `bgm` is the `music/data/musicNNN.bgm`
// member, `wd` the matching `wave/waveNNNN.wd` (the two are associated by id, BGM+4 == BGM+6 ==
// WD+2, 92/92 per docs/123 §123.2 — the caller pairs them).
//
// `options.maxModelTracks` clamps track creation (FFX max is 37; pass `kMaxModelTracks` to keep
// every part). A song that needs more than the ceiling is truncated with a diagnostic, never a
// silent drop. An opcode whose width is unknown or only known as "1 + varlen-helper" fails the
// whole import with `Code::UnsupportedValue` naming the opcode — the FFX corpus never emits those
// (docs/123 §123.3), so a real song never hits the failure path.
[[nodiscard]] codec::psx::Result<codec::psx::PsxImport> importSquarePs2(
    std::span<const std::uint8_t> bgm, std::span<const std::uint8_t> wd,
    const codec::psx::PsxImportOptions& options = {});

}  // namespace akseq::codec::ps2
