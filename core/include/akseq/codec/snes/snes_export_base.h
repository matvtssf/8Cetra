// THE DRIVER BASE 8CETRA SUPPLIES FOR THE SPC OUTPUT DRIVERS.
//
// The user, 2026-10-18: "the user shouldn't have to 'supply their own base SPC' to grab its driver, why
// aren't we supplying it for them?" The FF4/FF5/FF6 writers are data-only: they follow an UNEDITED `.spc`
// snapshot's driver, tables, sample bank and DSP state, and replace only the song's own bytes. The
// application therefore has to provide such a snapshot, and this is where it comes from: one complete,
// unedited reference image per game, extracted at build-authoring time from the user's own reference
// snapshots (see `tools/make_snes_export_base.py` and the `*_export_base_generated.h` headers beside this
// file). The fixtures are gitignored; the generated headers are reference data for this application's
// own writer, not a ROM and not a redistributable game image.
//
// PRECEDENCE IS THE CALLER'S. This function is the LAST resort: `MainWindow::exportSpcWithOutputDriver`
// prefers (1) the loaded document's own snapshot when its game is the target, (2) a base the user chose
// or remembered (`--driver-base`), and only then (3) this supplied base. That is what makes the user's
// own file or loaded song always win while Export never needs to ask for one.
//
// A `--driver-base` override therefore stays possible, and the generated images stay replaceable: to move
// to a different reference snapshot, regenerate the headers; no other code changes.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace akseq::codec::snes {

// The full 65,920-byte `.spc` image (0x100 header + 0x10000 ARAM + 0x80 DSP) supplied for `driverId`, or an
// empty span for any driver that does not write an SPC snapshot (including "ff7"/"ff8"/"ff9" and every
// non-SNES driver). The five SNES ids that answer are "ff4", "ff5", "ff6", "ct" and "rd" — the last two
// being Chrono Trigger's rearranged V4-CT driver (docs/94) and Radical Dreamers' V4-BSGAME driver (docs/137),
// each with a supplied image that is that game's own snapshot.
//
// The returned bytes are exactly the shape `SpcSnapshot::fromBytes` validates, so a caller can pass them
// straight to `exportSnesSpc` as `baseSpc`.
[[nodiscard]] std::span<const std::uint8_t> suppliedSnesExportBase(std::string_view driverId);

}  // namespace akseq::codec::snes
