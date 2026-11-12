#include "library_cache_prompt.h"

#include "akseq/config/driver.h"
#include "akseq/driver/driver_repository.h"
#include "akseq/loc/loc.h"

#include <QMessageBox>
#include <QWidget>

namespace akseq::ui {

namespace {

// ASK, STORE ON YES. The one body both entry points share: the guards live with their own store call
// (a set cache answers `hasGameCache`, an engine answers `hasDriverEngine` — the same predicates the
// silent stores used), so this function is only the question and the two stores.
enum class WhatToStore {
  SetBank,
  Engine,
};

LibraryCacheAnswer askAndStore(QWidget* parent, const std::string& cacheId,
                               std::span<const std::uint8_t> bytes, const std::string& fileName,
                               bool fullLibrary, bool suppressModals, WhatToStore what) {
  if (cacheId.empty() || bytes.empty()) return LibraryCacheAnswer::Skipped;
  const bool cached = what == WhatToStore::SetBank ? akseq::driver::hasGameCache(cacheId)
                                                   : akseq::driver::hasDriverEngine(cacheId);
  if (cached) return LibraryCacheAnswer::Skipped;

  // A CHECK RUN KEEPS THE OLD BEHAVIOUR: store silently. Every selftest and `--export-psf` run would
  // otherwise hang on a modal nobody can click (and `--ui-strings` would have to answer for a dialog
  // it cannot photograph).
  if (suppressModals) {
    const bool stored = what == WhatToStore::SetBank
                            ? akseq::driver::storeSoundBank(cacheId, bytes, fileName)
                            : akseq::driver::storeDriverEngine(cacheId, bytes);
    return stored ? LibraryCacheAnswer::Saved : LibraryCacheAnswer::Skipped;
  }

  // THE NAME THE DIALOG SHOWS IS THE GAME'S OWN CATALOGUE TITLE ("Final Fantasy V"), not the raw id
  // ("ff5") — the same name the load's status bar line already used.
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(cacheId);
  const std::string gameName = driver != nullptr ? akseq::loc::tr(driver->title) : cacheId;
  const auto reply = QMessageBox::question(
      parent, QString::fromStdString(akseq::loc::tr("library.cache.title")),
      QString::fromStdString(libraryCacheQuestion(gameName, fileName, fullLibrary)),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
  if (reply != QMessageBox::Yes) return LibraryCacheAnswer::Declined;

  const bool stored = what == WhatToStore::SetBank
                          ? akseq::driver::storeSoundBank(cacheId, bytes, fileName)
                          : akseq::driver::storeDriverEngine(cacheId, bytes);
  return stored ? LibraryCacheAnswer::Saved : LibraryCacheAnswer::Skipped;
}

}  // namespace

std::string libraryCacheQuestion(const std::string& gameName, const std::string& fileName,
                                 bool fullLibrary) {
  const std::string body =
      fullLibrary ? akseq::loc::tr("library.cache.ask.full",
                                  {{"game", gameName}, {"file", fileName}})
                  : akseq::loc::tr("library.cache.ask.single",
                                   {{"game", gameName}, {"file", fileName}});
  return body;
}

LibraryCacheAnswer maybeStoreLibraryCache(QWidget* parent, const std::string& gameId,
                                          std::span<const std::uint8_t> bytes,
                                          const std::string& fileName, bool fullLibrary,
                                          bool suppressModals) {
  return askAndStore(parent, gameId, bytes, fileName, fullLibrary, suppressModals,
                     WhatToStore::SetBank);
}

LibraryCacheAnswer maybeStoreDriverEngine(QWidget* parent, const std::string& driverId,
                                          std::span<const std::uint8_t> bytes,
                                          bool suppressModals) {
  return askAndStore(parent, driverId, bytes, std::string(), /*fullLibrary=*/true, suppressModals,
                     WhatToStore::Engine);
}

}  // namespace akseq::ui
