// Akao Sequencer — the FF7 PC port's own articulation names.
//
// The bank holds 93 articulations, addressed by index, and the app has only ever been able to show the
// NUMBER. The names come from the user, transcribed from the 1998 PC port, and are produced by ear
// against the audition renders that `tools/sample_namer.py` plays and `psfinfo --audition` writes.
//
// Three decisions, each a way this file goes wrong:
//
//   * IT IS USER-AUTHORED DATA. A stray comma, a comment, or a half-written line must not stop the
//     application from opening a song, so a malformed entry is SKIPPED and counted rather than fatal.
//     This is the same rule docs/11 §11.x applies to the settings file, for the same reason.
//   * IT DESCRIBES A BANK, NOT THE PROGRAM. The names belong beside the bank they were made against,
//     so the default location is `names.json` in the bank's own directory, never in the repository.
//   * A MISSING NAME IS NOT AN ERROR. 31 of 93 are named at the time of writing. Callers fall back to
//     the number, so an unnamed articulation reads exactly as it did before this existed.

#ifndef AKSEQ_CONFIG_INSTRUMENT_NAMES_H
#define AKSEQ_CONFIG_INSTRUMENT_NAMES_H

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>

namespace akseq::config {

class InstrumentNames {
 public:
  // A flat JSON object of {"<index>": "<name>"}. Returns false only when the file cannot be read at
  // all; a file that exists but parses to nothing usable still returns true, with `skipped()` set.
  bool loadFile(const std::string& path);
  // The same read from a NATIVE path: the string overload opens through the narrow C library path, which
  // cannot reach a name outside the process ANSI code page on Windows. A caller with a real path (the
  // song folder beside the bank) uses this one.
  bool loadFile(const std::filesystem::path& path);
  bool loadText(const std::string& text);

  void set(int index, std::string name);

  // Empty when the index has no name, which is the common case today.
  const std::string& find(int index) const;

  bool empty() const { return names_.empty(); }
  std::size_t size() const { return names_.size(); }
  // Entries that looked like pairs but could not be read. Reported rather than swallowed.
  std::size_t skipped() const { return skipped_; }

  // Where the app looks when no path is given: the bank's own directory, because the names describe
  // that bank and a different bank would use different names.
  static std::string defaultPathFor(const std::string& bankDir);
  static std::filesystem::path defaultPathFor(const std::filesystem::path& bankDir);

 private:
  std::map<int, std::string> names_;
  std::size_t skipped_ = 0;
};

}  // namespace akseq::config

#endif  // AKSEQ_CONFIG_INSTRUMENT_NAMES_H
