// Opening a URL in whatever the user has set as the default handler.
//
// This is a file of its own because of the elevated case, which is not obvious and is documented in the
// header: an administrator-token 8Cetra cannot start Edge or Chrome directly.

#include "external_link.h"

#include <QDesktopServices>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QtGlobal>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace akseq::ui {
namespace {

#ifdef Q_OS_WIN
// THE WINDOWS DIRECTORY'S EXPLORER FIRST, not a PATH lookup: `explorer.exe` in PATH is normally the same
// binary, but an elevated session can carry a different PATH and this is one launch that must not pick up
// something else by accident.
QString explorerExecutable() {
  const QString windir = qEnvironmentVariable("WINDIR");
  if (!windir.isEmpty()) {
    const QString candidate = windir + QStringLiteral("\\explorer.exe");
    if (QFileInfo::exists(candidate)) return candidate;
  }
  return QStandardPaths::findExecutable(QStringLiteral("explorer.exe"));
}
#endif

}  // namespace

bool processIsElevated() {
#ifdef Q_OS_WIN
  HANDLE token = nullptr;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == 0) return false;
  TOKEN_ELEVATION elevation{};
  DWORD returned = 0;
  const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &returned);
  CloseHandle(token);
  return ok != 0 && elevation.TokenIsElevated != 0;
#else
  return false;
#endif
}

ExternalOpenPlan planExternalOpen(const QUrl& url, bool elevated) {
  ExternalOpenPlan plan;
  const bool web = url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https");
#ifdef Q_OS_WIN
  // A FILE URL IS NOT SENT THROUGH EXPLORER: opening a local file is not the browser problem this
  // exists for, and the direct handler is the one that knows the user's association for it.
  if (elevated && web) {
    const QString explorer = explorerExecutable();
    if (!explorer.isEmpty()) {
      plan.useDesktopServices = false;
      plan.program = explorer;
      plan.arguments = QStringList{url.toString()};
    }
  }
#else
  Q_UNUSED(elevated);
  Q_UNUSED(web);
#endif
  return plan;
}

bool openExternalUrl(const QUrl& url) {
  const ExternalOpenPlan plan = planExternalOpen(url, processIsElevated());
  if (!plan.useDesktopServices) {
    if (QProcess::startDetached(plan.program, plan.arguments)) return true;
    // Explorer could not be started. Fall through to the direct route: it is what every build before this
    // one did, and it still works for a handler that is not a browser.
  }
  return QDesktopServices::openUrl(url);
}

}  // namespace akseq::ui
