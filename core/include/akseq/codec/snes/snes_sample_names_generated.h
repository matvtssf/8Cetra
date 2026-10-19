// Akao Sequencer -- the FF5/FF6 sample-library names, embedded for the auto bank builder.
//
// GENERATED FILE - do not edit by hand. Regenerate with: python tools/make_snes_sample_names.py
//
// SOURCE: FF5SNES/sample_library.json (40 rows) and FF6SNES/sample_library.json (71 rows), the
// reference libraries the tree tracks. The names are the game's own words for its samples ("kick", "rsnare",
// "toms", ...); the builder uses them so a bank extracted from a supplied snapshot can say which row is a
// drum, which is what the drum bake classifies by (`config::inferInstrumentKindFromName`). An empty entry
// means the manifest has no name for that row, and the builder keeps its "Sample NN" placeholder.

#pragma once

#include <cstddef>
#include <string_view>

namespace akseq::codec::snes {

// FF5: 0-based position in `kFf5LibrarySamples` (which is the manifest's `index` minus one).
inline constexpr std::size_t kFf5SampleNamesCount = 40;
inline constexpr const char* kFf5SampleNames[40] = {
    "sfx1", "sfx2", "sfx3", "sfx4",
    "sfx5", "kick", "rsnare", "hsnare",
    "crash", "toms", "chh", "ohh",
    "timpani", "glock", "fm1", "strings",
    "choir", "harp", "trumpet", "oboe",
    "flute", "b3", "dulcimer", "fm2",
    "ebass", "lpiano", "musicbox", "perezpadro",
    "dunestack", "orchchord", "dguit", "clav",
    "horn", "bouzouki", "conga", "maracas",
    "clave", "clap", "guiro", "steeldrum",
};

// FF6: 0-based library position (the slot map stores the manifest's 1-based `index`, so callers subtract one).
inline constexpr std::size_t kFf6SampleNamesCount = 71;
inline constexpr const char* kFf6SampleNames[71] = {
    "sfx1", "sfx2", "sfx3", "sfx4",
    "sfx5", "sfx6", "sfx7", "epianotone",
    "nguit1", "dbass2", "panflute", "banjo",
    "cello", "choir", "flute", "horn",
    "7thpulse", "oboe", "b3", "piano",
    "strings", "trumpet", "chh", "mouthharp",
    "ohh", "crash", "breath", "rsnare",
    "drip", "timpani", "toms", "Abass",
    "pizz", "trombone", "harp", "sbass",
    "bouzouki", "dguit", "whistle", "celeste",
    "hsnare", "kick", "agogo", "tbell",
    "organl", "guica", "cho", "co",
    "bo", "snap", "rim", "bassstr",
    "guiro", "conga", "maracas", "clave",
    "dulcimer", "nguit2", "bagpipes", "shaku",
    "recorder", "flutophone", "jingles", "ralse",
    "draco", "celes", "organh", "metalhit10",
    "metalhitlow", "marimba", "crowd",
};

// The name for a library position, or an empty view when the position is out of range or unnamed.
[[nodiscard]] inline std::string_view ff5LibraryName(int position) noexcept {
  if (position < 0 || static_cast<std::size_t>(position) >= kFf5SampleNamesCount) return {};
  return kFf5SampleNames[position];
}

[[nodiscard]] inline std::string_view ff6LibraryName(int position) noexcept {
  if (position < 0 || static_cast<std::size_t>(position) >= kFf6SampleNamesCount) return {};
  return kFf6SampleNames[position];
}

}  // namespace akseq::codec::snes
