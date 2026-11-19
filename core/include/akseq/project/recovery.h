// Akao Sequencer — atomic crash-recovery session snapshots.
//
// Periodically and on edits, 8Cetra writes an embedded-sample `.8ct` snapshot + lightweight metadata
// under `%APPDATA%\8Cetra\recovery\session-<pid>\`. Clean exit removes the directory; on startup, any
// orphaned session whose PID is no longer alive is offered in RecoveryDialog.

#ifndef AKSEQ_PROJECT_RECOVERY_H
#define AKSEQ_PROJECT_RECOVERY_H

#include "akseq/project/project_file.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace akseq::project {

struct RecoveryMetadata {
  std::uint64_t pid = 0;
  std::int64_t savedUnixSeconds = 0;
  std::string songTitle;
  std::string sourceDriver;
  std::string targetDriver;
  std::string projectPath;
  std::string songPath;
};

struct RecoveryEntry {
  std::filesystem::path sessionDir;
  std::filesystem::path projectFile;
  std::filesystem::path metaFile;
  RecoveryMetadata meta;
};

// Resolves `%APPDATA%\8Cetra\recovery` (or `AKSEQ_RECOVERY_DIR` when set for isolated testing).
[[nodiscard]] std::filesystem::path resolveRecoveryRootDir();

// Returns the current OS process identifier.
[[nodiscard]] std::uint64_t currentProcessId() noexcept;

// Returns true if `pid` corresponds to a live process (or is inaccessible due to privilege).
[[nodiscard]] bool isProcessAlive(std::uint64_t pid) noexcept;

// Returns `<rootDir>/session-<pid>`.
[[nodiscard]] std::filesystem::path sessionDirForPid(const std::filesystem::path& rootDir,
                                                   std::uint64_t pid);

// Atomically writes `recovery.8ct` (always with `embedSamples = true`) and `session.txt`.
[[nodiscard]] bool writeRecoverySession(const std::filesystem::path& rootDir,
                                        const Project& project,
                                        const RecoveryMetadata& meta,
                                        std::string* error = nullptr);

// Scans `<rootDir>/session-*` for dead-PID sessions with a non-empty `recovery.8ct`.
// Sorted newest `savedUnixSeconds` first.
[[nodiscard]] std::vector<RecoveryEntry> scanRecoverableSessions(
    const std::filesystem::path& rootDir,
    std::function<bool(std::uint64_t)> aliveCheck = nullptr);

// Deletes `<sessionDir>` cleanly (best-effort).
bool removeRecoverySession(const std::filesystem::path& sessionDir);

// Deletes `sessionDirForPid(rootDir, pid ? pid : currentProcessId())`.
bool markCleanExitAndRemove(const std::filesystem::path& rootDir, std::uint64_t pid = 0);

}  // namespace akseq::project

#endif  // AKSEQ_PROJECT_RECOVERY_H
