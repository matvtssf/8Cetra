// Akao Sequencer -- the FF6 sample library's NAMES, read from the manifest the user's namer writes.
//
// =============================================================================================
// WHY THIS IS A FUNCTION AND NOT A FIELD IN THE GENERATED TABLE
// =============================================================================================
//
// `ff6_sample_library_generated.h` deliberately carries FACTS ONLY: ROM address, length, loop offset,
// pitch, and a content hash. Its own header says so -- *"NO NAMES. This table carries facts only"* --
// because names are the user's to write, and a generated header is regenerated. So the names live in
// `FF6SNES/sample_library.json`, which is the file `tools/name_ff6_samples.py` saves as the user types,
// and this reads them at RUN TIME. A name the user types therefore appears on the next import, with no
// rebuild and no regeneration.
//
// =============================================================================================
// THE JOIN, AND THE OFF-BY-ONE THAT WAS IN IT
// =============================================================================================
//
// The manifest is ordered by the same library position as the generated table, so this returns one name
// per library index and the two line up -- PROVIDED the caller converts the row it holds into an index.
// `kFf6SlotMap` stores the manifest's own 1-BASED `index` field, not an array position, while
// `Ff6LibrarySample` here is 0-based. Getting that wrong is a silent one-place shift where every
// instrument takes its neighbour's name, which is exactly the fault `buildFf6BankForImport` records
// having shipped once; the conversion belongs at the call site that crosses between the two, and
// `ff6LibraryRowFor` in the slot map is where that crossing happens.
//
// AN ABSENT, SHORT OR UNPARSEABLE MANIFEST IS NOT AN ERROR. The result is empty and every caller falls
// back to its own placeholder, which is the behaviour before the user named anything -- rather than an
// invented name. A manifest that yields the WRONG NUMBER of names is refused outright for the same
// reason: fewer names than rows would shift every later instrument onto its neighbour's.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// One name per library position, in `kFf6LibrarySamples` order. EMPTY when the manifest is missing,
// unreadable, or does not yield exactly `kFf6LibrarySampleCount` entries -- see the note above on why a
// short read is refused rather than padded. The file is read at most once per process and cached.
[[nodiscard]] const std::vector<std::string>& ff6LibraryNames();

// The name for a library INDEX (0-based). An out-of-range index, or an unnamed row, gives an empty
// string rather than a placeholder: the caller decides what an unnamed row looks like.
[[nodiscard]] const std::string& ff6LibraryNameAt(std::size_t index);

}  // namespace akseq::codec::snes
