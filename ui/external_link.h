#pragma once

#include <QUrl>

namespace akseq::ui {

// True when this process carries an administrator token. Always false off Windows.
[[nodiscard]] bool processIsElevated();

// Opens `url` with the user's DEFAULT handler - the default browser for http/https. Nothing here names a
// browser: QDesktopServices is ShellExecute on Windows, which resolves the user's URL association.
//
// WINDOWS WILL NOT START THE DEFAULT BROWSER FROM AN ELEVATED PROCESS. Edge and Chrome detect the
// elevation and answer with their own "running with elevated privileges" dialog; that dialog's "restart
// without elevated privileges" path goes back through the same elevated shell, so it closes and never
// reopens, or does nothing at all. 8Cetra's manifest is `asInvoker`, but a copy launched from an elevated
// terminal (or with "Run as administrator") inherits the token. The app cannot shed that token reliably,
// so `openIssueForm` checks `processIsElevated()` first and tells the user to restart normally instead of
// launching a browser that Edge will refuse.
//
// A true result means the request was handed off; it does not promise that a window has appeared yet.
[[nodiscard]] bool openExternalUrl(const QUrl& url);

}  // namespace akseq::ui
