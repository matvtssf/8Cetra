// Square PS2 / SPU2 OUTPUT — the ffx PSF2 writer (docs/122 §122.2.8; the user's 2026-10-21
// decision: "FF10 music importing should target its own FF10 output driver and we should be
// able to export to psf2").
//
// encodePsf2Container turns the FF7-shaped model back into a playable .minipsf2: a BGM
// sequence (the docs/123 §123.2/§123.3 layout, written by the exact inverse of the importer's
// mappings), a WD bank (one full-range region per articulation — the inverse of the import's
// key-split flattening), and the PSF2 container (reserved-area filesystem, `[TAG]` with
// `_lib=ffx.psf2lib`, and a psf2.ini that names the music number). The DRIVER BINARY is
// never emitted: the exported file names `ffx.psf2lib` and the user keeps their own copy
// beside it, exactly like the FF8 overlay contract (docs/65).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::ps2 {

using base::Error;
template <class T>
using Result = base::Result<T>;

struct Psf2EncodeOptions {
  // The tag title (never used for logic). Empty -> "exported song".
  std::string title;
  // The music number N: music%03d.bgm, wave%04d.wd, psf2.ini's `ffx.irx N`, and the BGM/WD
  // header ids (the association law docs/123 §123.2 measured). -1 -> sequence.id % 1000.
  int musicNumber = -1;
};

struct Psf2EncodeResult {
  std::vector<std::uint8_t> file;  // the complete .minipsf2
  int tracksWritten = 0;
  int notesWritten = 0;
  int bendEvents = 0;        // 0x5C events written
  int tempoEvents = 0;       // 0x08 events written
  int reverbSendEvents = 0;  // 0x60/0x61 wet-send events written (from model 0xC2/0xC3)
  std::vector<std::string> diagnostics;
};

// Encode a model song into a self-contained PSF2 filesystem container. Refuses (by name) a
// model the Square PS2 driver's measured shape cannot hold: more than 37 tracks (the
// corpus's measured maximum — the driver's track storage beyond that is [U], docs/123
// §123.6), an empty bank, or a bank whose articulation addresses do not sit inside the
// bank's own sample bytes.
[[nodiscard]] Result<Psf2EncodeResult> encodePsf2Container(
    const akao::Sequence& sequence, const play::AkaoBank& bank, const Psf2EncodeOptions& options = {});

}  // namespace akseq::codec::ps2
