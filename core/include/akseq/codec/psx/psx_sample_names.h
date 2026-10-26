// Akao Sequencer -- the names the user gave the PlayStation sample bodies, read from the per-game manifests.
//
// WHY THIS EXISTS. The 2026-10-20 PSX naming round (docs/111) left two user-editable manifests,
// `instruments/ff6psx.sample_names.json` and `instruments/ctpsx.sample_names.json`, written by
// `tools/name_psx_samples.py`. docs/111 section 7 proposed the wiring these files were made for: the
// importer hashes the COPIED PSX-ADPCM body of each sample, looks that SHA-256 up in the manifest, and
// sets the articulation's display name (which the Instruments tab lists) and the sample/bank label.
// Until this module existed the manifests were data nothing read, so every PSX song still showed the
// `SNTp record N (sample X)` placeholder even after the user had named all 76 + 69 bodies.
//
// THE JOIN IS CONTENT, NOT A SLOT. A body's identity is the exact byte span the importer copies: from
// the per-song/global sample table entry * 8 through and including the ADPCM block whose flags byte has
// the END bit (docs/102 section 3.3, docs/111 section 1). The manifest recorded that same span, so the
// hash survives a different song, a disc image instead of a .psf, and a disc revision -- the name typed
// once is the name of every record that uses the body (the tool window reports how many).
//
// AN ABSENT, UNPARSEABLE OR UNNAMED MANIFEST IS NOT AN ERROR: the result is an empty name and every
// caller keeps its own placeholder. An empty name is the neutral "not named yet" state, never a name --
// the namer's own rule ("an empty name must never beat a placeholder", docs/111 section 6).
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>

namespace akseq::codec::psx {

// Parse one manifest body into sha256(hex, lowercase) -> name. Only rows with a NON-EMPTY (trimmed) name
// are returned. Exposed so a test can pin the parser against a synthetic manifest, and so a caller with
// an explicit body (a check, a fixture copy) can parse without touching the process cache.
[[nodiscard]] std::map<std::string, std::string> parsePsxSampleNames(std::string_view json);

// The manifest for a game id ("ff6psx" / "ctpsx"), resolved through config::readInstrumentCatalog(game,
// "sample_names") and cached for the process. An unknown game id, or a missing/unreadable manifest, is
// an empty map. The namer is a separate process, so a name typed while the app runs appears on the next
// import -- the same contract as the CT/FF6 sample-library names.
[[nodiscard]] const std::map<std::string, std::string>& psxSampleNames(std::string_view gameId);

// The name for one copied PSX-ADPCM body (SHA-256 over the exact copied bytes), or "" when the body is
// not in the named manifest. Never a placeholder: the caller decides what to show instead.
[[nodiscard]] std::string psxSampleNameForBody(std::string_view gameId,
                                               std::span<const std::uint8_t> body);

}  // namespace akseq::codec::psx
