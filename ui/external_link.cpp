// Opening a URL in whatever the user has set as the default handler.
//
// This is a file of its own because of the elevated case, which is not obvious and is documented in the
// header: an administrator-token 8Cetra cannot start Edge or Chrome at all.

#include "external_link.h"

#include <QDesktopServices>
#include <QtGlobal>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace akseq::ui {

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

bool openExternalUrl(const QUrl& url) {
  if (!url.isValid()) return false;
  const QString scheme = url.scheme().toLower();
  if (scheme != QStringLiteral("https") && scheme != QStringLiteral("http")) return false;
  return QDesktopServices::openUrl(url);
}

}  // namespace akseq::ui
