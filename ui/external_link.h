#pragma once

#include <QString>
#include <QStringList>
#include <QUrl>

namespace akseq::ui {

// HOW AN EXTERNAL URL WILL BE OPENED, as data, so the choice can be checked without launching anything.
struct ExternalOpenPlan {
  // True: hand the URL to QDesktopServices, which is ShellExecute on Windows and therefore the user's
  // DEFAULT handler - the default browser for http/https. Nothing in this project names a browser.
  bool useDesktopServices = true;
  // Set when the plan launches a helper instead. Currently that is Explorer on Windows, used only when
  // this process is elevated (see below).
  QString program;
  QStringList arguments;
};

// THE ELEVATED CASE. Windows will not start the default browser from a high-integrity process: Edge and
// Chrome detect the elevation and answer with their own "running with elevated privileges" dialog, and
// that dialog's "restart without elevated privileges" path goes back through the same elevated shell -
// so it closes and never reopens, or does nothing at all. 8Cetra's manifest is `asInvoker`, but a copy
// launched from an elevated terminal (or with "Run as administrator") inherits the elevated token.
//
// For that case the URL goes to Explorer instead. The running shell is medium-integrity, and it starts
// the browser at its own level, so the user gets an ordinary browser window with no dialog.
[[nodiscard]] ExternalOpenPlan planExternalOpen(const QUrl& url, bool elevated);

// True when this process carries an administrator token. Always false off Windows.
[[nodiscard]] bool processIsElevated();

// Opens `url` with the user's default handler, through the route above. A true result means the request
// was handed off; it does not promise that a window has appeared yet. False means neither route could be
// started.
[[nodiscard]] bool openExternalUrl(const QUrl& url);

}  // namespace akseq::ui
