// SongListPane — the "Song List" sidebar tab: browse songs in a collection,
// view details, and preview-play in sandbox without modifying the active song.

#pragma once

#include "song_list_sort.h"
#include "theme.h"
#include "transport_button.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/collection/song_catalog.h"

#include <QWidget>

#include <array>
#include <filesystem>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabBar;
class QTimer;
class QVBoxLayout;

namespace akseq::ui {

class SongListPane : public QWidget {
  Q_OBJECT

 public:
  // WHERE THE LIST COMES FROM (docs/124 D1): `Folder` is the song folder's PSF files; `Rom`/`Nes` are a
  // cartridge's own song table; `Iso` is a PlayStation disc image's catalogue; `N64` is a located/built
  // Nintendo 64 set image (a ROM's audio, or an extracted set), whose songs are the set's Sequence blobs
  // (docs/167 §167.2.8). Only the catalogue modes show the Music / Sound Effects tabs - the folder list has
  // no sound-effect source and keeps its single list.
  enum class Mode { Empty, Folder, Rom, Nes, Iso, N64, Gc };

  explicit SongListPane(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void retranslate();

  void clearCollection();
  void setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow, int activeRow = -1,
                      const QString& sourceDisplay = QString(),
                      const QString& albumTitle = QString());
  void setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                   const akseq::codec::snes::SnesRomInfo& rom, const std::string& driverId,
                   int currentRow, int activeRow = -1);
  void setNesSongs(const std::vector<std::string>& titles, const std::string& driverId,
                   int currentRow, int activeRow = -1);

  // THE TABBED COLLECTION (docs/124 D1/D2): one source's music AND sound effects, as the catalogue the
  // codec built. `mode` must be Rom / Nes / Iso (those show the tab strip); `rom` and `driverId` are the
  // probe's facts, which the info column reads its GAME row and its driver registry row from. The four
  // row arguments are per tab: `currentMusicRow`/`currentSfxRow` are each tab's selected row (the caller
  // passes `musicRow()`/`soundEffectRow()` back on a refresh, which is how per-tab selection survives),
  // and `activeMusicRow`/`activeSfxRow` are the rows the LOADED song is, for the "[Active]" marker.
  //
  // `musicSubtitles` is optional and parallel to `catalog.music`: the row's SECONDARY text, shown in the info
  // column's FILE row and appended to the row's tooltip while the list itself stays a list of names (the N64
  // ROM route titles a row from a companion USF rip and keeps the set blob's own "seq_103.aseq" as secondary
  // text, user report 2026-11-12). A shorter/empty vector is the ordinary case: no second line anywhere.
  void setCatalogSongs(akseq::collection::SongCatalog catalog, Mode mode,
                       const akseq::codec::snes::SnesRomInfo& rom, const std::string& driverId,
                       int currentMusicRow, int activeMusicRow, int currentSfxRow, int activeSfxRow,
                       const std::vector<std::string>& musicSubtitles = {});

  [[nodiscard]] int selectedRow() const;
  [[nodiscard]] int currentRow() const;
  [[nodiscard]] Mode mode() const noexcept { return mode_; }

  // WHICH TAB IS ACTIVE, and the selection as the catalogue row it is. A row number means one tab only
  // (song_catalog.h keeps music and sound effects in two vectors), so a caller that needs the song
  // itself - to decode it, or to know its family handle - asks for `selectedSong()`, whose
  // `sourceIndex` is the only value the decode call takes back. Nullptr when no catalogue is set, no
  // row is selected, or the selection is out of range.
  [[nodiscard]] akseq::collection::SongKind activeKind() const noexcept { return activeKind_; }
  [[nodiscard]] akseq::collection::CatalogSong const* selectedSong() const;
  // THE REMEMBERED ROW OF EACH TAB, whether or not that tab is the one on show. A refresh passes these
  // back to `setCatalogSongs` so a reload does not lose which effect the user was on. In the legacy
  // single-list modes (setFolderSongs/setRomSongs/setNesSongs) the music row is the list's row and the
  // sound-effect row is -1: there is no second list to remember.
  [[nodiscard]] int musicRow() const;
  [[nodiscard]] int soundEffectRow() const;

  void setPreviewStatus(bool playing, const QString& statusText);

  // WHETHER A HIGHLIGHTED ROW PREVIEWS BY ITSELF (the user, 2026-11-21: "a check box in the song list to
  // show that song previewing is automatic (ie: when it's off, it doesn't preview the music)"). Both the
  // mouse click and the keyboard highlight consult this; the Preview button never does, so the explicit
  // verb still works with automatic preview off.
  [[nodiscard]] bool autoPreviewEnabled() const noexcept { return autoPreview_; }
  void setAutoPreviewEnabled(bool enabled);

  // A CHECK HOOK: select `row` and press the Preview button, so a headless check drives the SAME
  // button -> signal -> shell connection a user's click drives instead of calling the shell's slot
  // behind the wiring. That distinction is AGENTS.md section 5's third trap - a mechanism that works
  // when driven directly but is not connected in the shipped path - and the preview defect this hook
  // was added for is driver-specific, so the wiring had to be exercised for FF8/FF9 too. Returns false
  // when the row does not exist; inert otherwise.
  bool clickPreviewForCheck(int row);

 signals:
  void songSelected(int row);
  void previewPlayRequested(int row);
  void previewStopRequested();
  void songOpenRequested(int row);

 private:
  enum class Field {
    Title,
    File,
    Folder,
    Game,
    Driver,
    Akao,
    Tracks,
    Channels,
    Length,
    Tempo,
    Offset,
    Bytes,
    Count
  };

  struct InfoRow {
    QLabel* caption = nullptr;
    QLabel* value = nullptr;
  };

  void buildLeftColumn(QVBoxLayout* left);
  void buildInfoColumn(QVBoxLayout* column);
  [[nodiscard]] InfoRow& infoRow(Field field) { return rows_[static_cast<std::size_t>(field)]; }
  void setRowVisible(Field field, bool visible);
  void updateInfoRow(int row);
  void onRowChanged(int row);
  void onSortActivated(int index);
  void parseSelectedFile();
  void clearInfo();
  void applyStyles();

  // ---- the two-tab catalogue (docs/124 D1/D2) ------------------------------------------------
  [[nodiscard]] bool catalogMode() const noexcept { return hasCatalog_; }
  // Turns the two-tab shape OFF for a legacy single-list setter (setFolderSongs/setRomSongs/
  // setNesSongs), which must keep the pre-catalogue behaviour while the shell is migrated.
  void enterLegacyMode(Mode mode);
  void onTabChanged(int index);
  // The active tab's badge/count/tab-index/empty state, and the rows that follow from it.
  void syncCatalogChrome();
  void rebuildCatalogTab();
  // The info column for the active tab's row. `hasRow` false is the empty-tab state: every field is
  // hidden rather than left as a blank value under a caption. The address and the byte count are
  // separate answers: a family may know where the data starts without knowing how long it is.
  void updateCatalogInfoRow(int row);
  void applyCatalogFieldVisibility(bool hasRow, bool hasAddress, bool hasLength, bool soundEffect);
  void hideCatalogFields();
  void storeActiveRow(int row);

  Theme theme_ = Theme::dark();
  Mode mode_ = Mode::Empty;

  QLabel* badgeLabel_ = nullptr;
  QLabel* countLabel_ = nullptr;
  QTabBar* tabBar_ = nullptr;
  QLabel* emptyLabel_ = nullptr;
  QListWidget* list_ = nullptr;
  QWidget* filterBar_ = nullptr;
  QLineEdit* filter_ = nullptr;
  QComboBox* sortCombo_ = nullptr;
  SongListSortState sortState_{};
  QCheckBox* autoPreviewBox_ = nullptr;
  bool autoPreview_ = true;
  TransportButton* playPreviewBtn_ = nullptr;
  TransportButton* stopPreviewBtn_ = nullptr;
  QPushButton* openBtn_ = nullptr;

  std::array<InfoRow, static_cast<std::size_t>(Field::Count)> rows_{};

  std::vector<std::filesystem::path> folderPaths_;
  QString folderSourceDisplay_;
  QString folderAlbumTitle_;
  std::vector<akseq::codec::snes::SnesSongEntry> romSongs_;
  akseq::codec::snes::SnesRomInfo rom_{};
  std::string romDriverId_;
  std::vector<std::string> nesTitles_;
  std::string nesDriverId_;

  // THE CATALOGUE PATH'S OWN STATE. `hasCatalog_` says which of the two shapes this pane is in: the
  // tabbed catalogue (setCatalogSongs) or one legacy single list (setFolderSongs/setRomSongs/
  // setNesSongs), which must keep behaving exactly as before while the shell is migrated.
  akseq::collection::SongCatalog catalog_{};
  bool hasCatalog_ = false;
  // THE MUSIC ROWS' SECONDARY TEXT (parallel to `catalog_.music`), empty strings where a row has none. Set only
  // by the caller that has it (the N64 ROM route's companion-USF titles); every other route passes nothing and
  // the info column's FILE row stays empty exactly as before.
  std::vector<std::string> musicSubtitles_;
  akseq::collection::SongKind activeKind_ = akseq::collection::SongKind::Music;
  // Per tab, indexed by `songListTabIndex`: the remembered selection and the loaded row ([Active]).
  std::array<int, 2> tabRow_{-1, -1};
  std::array<int, 2> tabActiveRow_{-1, -1};

  int lastParsedRow_ = -1;
  int activeSongRow_ = -1;
  QTimer* parseTimer_ = nullptr;
};

}  // namespace akseq::ui
