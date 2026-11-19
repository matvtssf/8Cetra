// Crash recovery session snapshots, scanning, forced sample embedding, and clean-exit cleanup.

#include "akseq/project/recovery.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Track;
using akseq::project::Project;
using akseq::project::RecoveryMetadata;

Project makeSampleProject() {
  Project p;
  p.sourceDriver = "ff7";
  p.targetDriver = "ff9";
  p.sourceName = "Recovery Song";
  p.sequence.ppqn = 48;
  Track t;
  t.endTick = 48;
  t.reachedEnd = true;
  Event ev;
  ev.category = Category::Note;
  ev.key = 60;
  ev.duration = 24;
  t.events.push_back(ev);
  p.sequence.tracks.push_back(t);

  p.bank.id = 3;
  p.bank.samples.assign(64, 0x4B);
  p.bank.sampleSize = 64;
  p.sessionState["mutedMask"] = "6";
  p.sessionState["reverbBypassed"] = "1";
  return p;
}

}  // namespace

int main() {
  std::printf("== recovery: write, forced embed, scan, load, clean-exit ==\n");

  const std::filesystem::path root =
      std::filesystem::current_path() / "akseq-recovery-test-dir";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);

  // [1] AKSEQ_RECOVERY_DIR override works cleanly.
  {
#ifdef _WIN32
    _putenv_s("AKSEQ_RECOVERY_DIR", root.string().c_str());
#else
    setenv("AKSEQ_RECOVERY_DIR", root.c_str(), 1);
#endif
    const std::filesystem::path resolved = akseq::project::resolveRecoveryRootDir();
    check(resolved == root, "AKSEQ_RECOVERY_DIR resolves to custom test directory");
#ifdef _WIN32
    _putenv_s("AKSEQ_RECOVERY_DIR", "");
#else
    unsetenv("AKSEQ_RECOVERY_DIR");
#endif
  }

  // [2] Write two sessions: one live (current PID) and one dead synthetic older/newer pair.
  Project projA = makeSampleProject();
  projA.embedSamples = false;  // Recovery MUST force embedSamples = true regardless.
  RecoveryMetadata metaDeadOld;
  metaDeadOld.pid = 99999101;
  metaDeadOld.savedUnixSeconds = 1700000100;
  metaDeadOld.songTitle = "Older Crash";
  metaDeadOld.sourceDriver = "ff4";
  metaDeadOld.targetDriver = "ff7";
  metaDeadOld.projectPath = "C:\\Work\\older.8ct";
  metaDeadOld.songPath = "C:\\Work\\ff4.sfc";

  Project projB = makeSampleProject();
  RecoveryMetadata metaDeadNew;
  metaDeadNew.pid = 99999102;
  metaDeadNew.savedUnixSeconds = 1700000900;
  metaDeadNew.songTitle = "Newer Crash";
  metaDeadNew.sourceDriver = "wii";
  metaDeadNew.targetDriver = "ff9";
  metaDeadNew.projectPath = "";
  metaDeadNew.songPath = "C:\\Work\\wii_shop";

  RecoveryMetadata metaLive;
  metaLive.pid = akseq::project::currentProcessId();
  metaLive.savedUnixSeconds = 1700001500;
  metaLive.songTitle = "Active Process";

  std::string err;
  check(akseq::project::writeRecoverySession(root, projA, metaDeadOld, &err),
        "write old dead session succeeds: " + err);
  check(akseq::project::writeRecoverySession(root, projB, metaDeadNew, &err),
        "write new dead session succeeds: " + err);
  check(akseq::project::writeRecoverySession(root, projB, metaLive, &err),
        "write live session succeeds: " + err);

  // Live currentProcessId must report alive; our synthetic PIDs are checked via callback so any OS state
  // cannot cause flakiness.
  check(akseq::project::isProcessAlive(akseq::project::currentProcessId()),
        "current process reports alive");

  const std::uint64_t livePid = akseq::project::currentProcessId();
  const auto entries = akseq::project::scanRecoverableSessions(
      root, [livePid](std::uint64_t pid) { return pid == livePid; });
  check(entries.size() == 2, "scan skips live PID and returns 2 dead sessions");
  if (entries.size() == 2) {
    check(entries[0].meta.pid == 99999102 && entries[0].meta.songTitle == "Newer Crash",
          "scan sorts newest session first");
    check(entries[1].meta.pid == 99999101 &&
              entries[1].meta.projectPath == "C:\\Work\\older.8ct" &&
              entries[1].meta.sourceDriver == "ff4" && entries[1].meta.targetDriver == "ff7",
          "scan parses Windows paths and drivers cleanly");

    // Verify recovery.8ct from projA (which had embedSamples = false) forced embedded samples.
    const auto reloaded = akseq::project::loadProject(entries[1].projectFile.string(), &err);
    check(reloaded.has_value(), "dead session recovery.8ct loads: " + err);
    if (reloaded.has_value()) {
      check(reloaded->embedSamples && !reloaded->samplesStrippedOnSave,
            "recovery forced embedSamples = true");
      check(reloaded->bank.samples == projA.bank.samples,
            "recovery preserved full bank samples even when projectEmbedSamples was false");
      check(reloaded->sessionState.at("mutedMask") == "6" &&
                reloaded->sessionState.at("reverbBypassed") == "1",
            "recovery preserved sessionState");
    }
  }

  // [3] Clean exit removes only the owning PID directory.
  check(akseq::project::markCleanExitAndRemove(root, metaDeadOld.pid),
        "markCleanExitAndRemove removes target PID dir");
  check(!std::filesystem::exists(akseq::project::sessionDirForPid(root, metaDeadOld.pid)),
        "target PID session directory deleted");
  check(std::filesystem::exists(akseq::project::sessionDirForPid(root, livePid)),
        "other session directories untouched");

  check(akseq::project::markCleanExitAndRemove(root), "default clean exit clears current PID dir");
  const auto afterClean = akseq::project::scanRecoverableSessions(
      root, [](std::uint64_t) { return false; });
  check(afterClean.size() == 1 && afterClean[0].meta.pid == 99999102,
        "remaining session count matches after clean exits");

  std::filesystem::remove_all(root, ec);
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
