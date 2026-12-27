// SongListDialog — the modal song picker, with the file's own facts beside the list.
//
// WHY THIS EXISTS. The Songs tab used to carry the file list itself, beside Open/New buttons and a detail
// panel — the Win32 shell's one-screen arrangement, ported whole. The ribbon already owns Open/New, and the
// tab's job is to describe the loaded song, not to be a browser. So the list moved HERE, and it opens when a
// song source is loaded: a folder of MiniPSF songs chosen in the Open flow, or a ROM whose songs were just
// read. The list on the left is what to open; the column on the right is what that selection IS — title,
// driver, AKAO version, track count, the PSF tags' own length — so the choice can be made without loading
// each file first.
//
// THE DIALOG IS BUILT FRESH FOR EVERY OPENING, and says so where it matters: no `retranslate()` and no
// theme-change path, because a modal that outlives the menu that opened it does not exist in this shell.
// Every other modal here made the same choice (NewSongDialog, ReverbDialog).
//
// THE FOLDER MODE PARSES LAZILY. Selecting a row decodes that file's sequence — the same three core calls
// `openSong` makes, minus the audio — but debounced 250 ms behind the selection, because arrowing down a
// hundred-row folder must not read a multi-megabyte `_lib` chain per row. A parse failure is a state, not a
// dialog: the column shows what the path alone can answer, and the shell reports the error when the user
// actually opens the file.

#pragma once

#include "song_list_sort.h"
#include "theme.h"
#include "transport_button.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // SnesSongEntry / SnesRomInfo: the ROM mode's data, by value
#include "akseq/collection/song_catalog.h"

#include <QDialog>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QTabBar;
class QTimer;
class QVBoxLayout;

namespace akseq::ui {

class SongListDialog : public QDialog {
  Q_OBJECT

 public:
  // WHERE THE LIST COMES FROM. `Folder` is the song folder's .psf/.minipsf files; `Rom` is the songs
  // `listSnesSongs` read out of the open ROM; `Nes` is an FF1/FF2/FF3 ROM's own track table, whose
  // titles come from the ROM-order research table (docs/41) because the image stores no names; `Iso` is
  // a PlayStation disc image's catalogue; `N64` is an N64 set/ROM's own catalogue (the USF/miniUSF rips'
  // tracks or a located ROM's Sequence blobs) with its Sound Effects tab. Rom/Nes/Iso/N64 show the
  // Music / Sound Effects tabs; the folder list has no sound-effect source and keeps its single list
  // (docs/124 D1). `Gc` is a GameCube JAudio set's catalogue (its own sequence documents): music rows
  // only, so it keeps the single list too.
  enum class Mode { Folder, Rom, Nes, Iso, N64, Gc };

  // WHICH SOURCE THIS LIST'S ROWS COME FROM. The shell's preview dispatch asks THIS and not the loaded
  // session: a folder list raised over an N64/SNES-ROM/disc session carries that folder's own files, and
  // auditioning the session's catalogue instead is the 2026-11-13 report ("when I load the folder for
  // XGPSX, I'm hearing zelda music") — the same click previewed the right file after a restart, when no
  // N64 session was loaded. The mode is fixed at construction, so this accessor cannot go stale.
  [[nodiscard]] Mode mode() const noexcept { return mode_; }
  // Automatic preview on the highlighted row (the checkbox under the filter). The dialog is rebuilt for every
  // opening, so the setting lives for that browsing session; the sidebar pane carries its own copy.
  [[nodiscard]] bool autoPreviewEnabled() const noexcept { return autoPreview_; }
  void setAutoPreviewEnabled(bool enabled);

  SongListDialog(const Theme& theme, Mode mode, QWidget* parent = nullptr);

  // FOLDER MODE. `currentRow` selects the row matching the loaded song (-1 for none).
  // `sourceDisplay` and `albumTitle` are optional overrides for RSN/RAR/ZIP archive collections so the
  // dialog shows the archive path instead of the temporary staging folder and the album title as Game.
  void setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow,
                      const QString& sourceDisplay = QString(),
                      const QString& albumTitle = QString());
  // ROM MODE. The probe's own facts (game title) head the info column. `driverId` is the "ff4"/"ff5"/"ff6"
  // the OPENED ROM identified as, so the column reads its driver, its AKAO generation and its hardware out
  // of the same registry the import uses. It is a parameter rather than a lookup because the dialog cannot
  // know which game a `SnesSongEntry` list came from, and hardcoding "ff4" here is exactly how an FF5 ROM
  // came to display FF4's driver and "SNES AKAO V1".
  void setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                   const akseq::codec::snes::SnesRomInfo& rom, const std::string& driverId,
                   int currentRow);
  // NES MODE. One title per song in ROM order (empty means the table does not reach that row, and the
  // list says so rather than inventing one); `driverId` is the "ff1"/"ff2"/"ff3" the image identified
  // as, so the info column reads its facts out of the same registry the import uses.
  void setNesSongs(const std::vector<std::string>& titles, const std::string& driverId, int currentRow);

  // THE TABBED COLLECTION (docs/124 D1/D2): one source's music AND sound effects, as the catalogue the
  // codec built, with the Music / Sound Effects tab strip. `mode` is Rom / Nes / Iso / N64. `rom`/`driverId`
  // are the probe's facts for the info column's GAME and driver registry rows; an ISO carries its own
  // source name and driver id in the catalogue. `currentMusicRow`/`currentSfxRow` seed each tab's
  // selection, and per-tab selection is remembered across a tab switch.
  void setCatalogSongs(akseq::collection::SongCatalog catalog, Mode mode,
                       const akseq::codec::snes::SnesRomInfo& rom, const std::string& driverId,
                       int currentMusicRow, int currentSfxRow,
                       const std::vector<std::string>& musicSubtitles = {},
                       const std::filesystem::path& catalogSourcePath = {});

  // THE FILE THE CATALOGUE CAME FROM, for a catalogue that is read before a session exists (a Mega Drive
  // ROM opened through its picker). The preview resolves the source through THIS dialog, not through the
  // previous session's songFolder_: after an FF6 SPC session that folder is FF6's, so a Sonic row index
  // used to open FF6's row and the `.md` driver branch was never reached. The driver id lets the preview
  // distinguish this Rom-mode catalogue from the SNES one that shares Mode::Rom.
  [[nodiscard]] bool hasCatalog() const noexcept { return hasCatalog_; }
  [[nodiscard]] const std::string& catalogDriverId() const noexcept { return romDriverId_; }
  [[nodiscard]] const std::filesystem::path& catalogSourcePath() const noexcept {
    return catalogSourcePath_;
  }

  // The row the user accepted, or -1. In a tabbed collection this is the ACTIVE tab's row, which is
  // why a caller that needs to know which SONG it is asks `selectedSong()`: a row number means one tab
  // only (song_catalog.h keeps music and sound effects in two vectors). The shell owns the load itself:
  // the dialog never touches the filesystem beyond the read-only parse a selection performs.
  [[nodiscard]] int selectedRow() const;
  // WHAT THE GAME ROW SAYS, as the user reads it. The source's own name (a cartridge's internal title, a
  // disc's volume label) beats the driver registry's fallback; a check opens several sources in one session
  // and asserts each names ITSELF, which is how a stale "FINAL FANTASY 4" was found (2026-11-16).
  [[nodiscard]] QString gameLabelForCheck() const;
  // THE TARGET-DRIVER "i" BUTTON'S TOOLTIP, for a headless check. A tooltip cannot be photographed by
  // `--shot-dialog`, so the check builds the real dialog and reads the button's own text: the capability
  // block that used to sit under the dropdown now lives here. Empty when the dialog has no button.
  [[nodiscard]] QString driverInfoToolTipForCheck() const;

  // WHICH TAB IS ACTIVE, and the accepted row as the catalogue row it is - `kind` plus `sourceIndex`,
  // the family's own handle. Nullptr when no catalogue is set or the selection is out of range.
  [[nodiscard]] akseq::collection::SongKind activeKind() const noexcept { return activeKind_; }
  [[nodiscard]] akseq::collection::CatalogSong const* selectedSong() const;
  [[nodiscard]] int musicRow() const;
  [[nodiscard]] int soundEffectRow() const;
  [[nodiscard]] std::string selectedOutputDriverId() const;
  // DID THE USER ACTUALLY MOVE THE OUTPUT-DRIVER COMBO? A suggestion is not an instruction: the shell
  // treats only a move as an explicit target, so the per-song auto-target rule (docs/86) is not defeated
  // by the dialog's own default while a row's parse is still pending.
  [[nodiscard]] bool outputDriverChosenByUser() const { return outputDriverUserChosen_; }

  // THE PLAYSTATION SETS WHOSE DEFAULT OUTPUT TARGET IS FF9 (2026-10-20, the user's "make CTPSX,
  // FF1/2 PSX, FF5/6PSX all output to FF9's music system by default ... less clicky"). The non-AKAO PSX
  // sets (Sony SEQ+VAB: ff5psx/ff1psx; TOSE SNTp: ff6psx/ctpsx) have no writer of their own, and the
  // FF9-native documents (the FF9 set itself and FF2 Origins, AKAO V3_2 under the FF9 reader) already
  // speak it. For these files the app's default target is "ff9" rather than the lowest target.
  //
  // Returns false for every other file (FF7/FF8/failed read). The caller supplies the flattened image
  // when it already has one (the info column's parse does), so this cannot double a multi-megabyte read.
  [[nodiscard]] static bool psxPreferredOutputTargetForImage(
      std::span<const std::uint8_t> image, std::uint32_t loadVma, std::string& outputTargetId,
      std::string& sourceDriverId);
  [[nodiscard]] static bool psxPreferredOutputTarget(const std::filesystem::path& path,
                                                     std::string& outputTargetId,
                                                     std::string& sourceDriverId);

  void setPreviewStatus(bool playing);

  // THE "OPEN GROUP" VERB (2026-12-06, the user's "allow a new button called 'Open Group'"). Mega Man 9/10
  // store ONE song as FOUR documents (`SEQ_<song>_S1/_S2/_TR/_NO`, one per 2A03 channel), so this picker offers
  // a second accept verb beside Open: it opens the highlighted row's whole group, consolidated onto new tracks
  // of one song. The shell answers `query` for a row - does it belong to a group, and which documents - and the
  // button shows only for such a row. Pressing it accepts the dialog with `groupOpenRequested()` true, which the
  // shell reads after `exec()`; the dialog itself never loads anything.
  void setGroupQuery(std::function<bool(int row, QString* detail)> query);
  [[nodiscard]] bool groupOpenRequested() const noexcept { return groupOpenRequested_; }

 signals:
  void songSelected(int row);
  void previewPlayRequested(int row);
  void previewStopRequested();

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  // THE INFO COLUMN AS A FIXED SET OF ROWS, addressed by field. A row is a caption above its value;
  // each mode hides the rows its source has no answer for (a ROM song has no folder, a folder file has
  // no ROM offset), which is why the rows are table entries rather than twelve loose members.
  enum class Field { Title, File, Folder, Game, Driver, Akao, Tracks, Channels, Length, Tempo, Offset, Bytes, Reverb, Count };
  struct InfoRow {
    QLabel* caption = nullptr;
    QLabel* value = nullptr;
  };

  void buildInfoColumn(QVBoxLayout* column);
  void buildOutputDriverSection(QVBoxLayout* column);
  // WHAT THE HIGHLIGHTED SONG'S OWN GAME TARGETS (the user's rule, docs/86): FF8 -> ff8 output, FF9 ->
  // ff9 output, anything without a writer of its own -> the lowest target (ff7). The suggestion only moves
  // the combo while the user has not chosen a target by hand, so an explicit choice is never overwritten.
  void suggestOutputDriver(const std::string& driverId);
  void refreshDriverInfo();
  [[nodiscard]] InfoRow& infoRow(Field field) { return rows_[static_cast<std::size_t>(field)]; }
  void setRowVisible(Field field, bool visible);
  void onRowChanged(int row);
  void onSortActivated(int index);
  void parseSelectedFile();
  void clearInfo();
  // THE "OPEN GROUP" BUTTON'S VISIBILITY, from the shell's answer for `row` (see `setGroupQuery`).
  void updateGroupButton(int row);

  // ---- the two-tab catalogue (docs/124 D1/D2) ------------------------------------------------
  // A legacy single-list setter turns the tabbed shape off; the dialog keeps it exactly as it was while
  // the shell's call sites are migrated.
  void enterLegacyMode(Mode mode);
  void onTabChanged(int index);
  void syncCatalogChrome();
  void rebuildCatalogTab();
  void updateCatalogInfoRow(int row);
  void applyCatalogFieldVisibility(bool hasRow, bool hasAddress, bool hasLength, bool soundEffect);
  void hideCatalogFields();

  Theme theme_ = Theme::dark();
  Mode mode_ = Mode::Folder;

  QTabBar* tabBar_ = nullptr;
  QLabel* countLabel_ = nullptr;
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
  QComboBox* outputDriverCombo_ = nullptr;
  // TRUE once the user has picked a target in the combo. The per-song suggestion then stops moving it, so
  // an override chosen before opening (e.g. an FF8 song into the FF9 writer) survives the row change.
  bool outputDriverUserChosen_ = false;
  // The "i" to the right of the output-driver combo. Its tooltip is the capability block that used to be
  // the label under the combo; its click opens the same Driver Status modal the Open modal's "i" opens.
  class QPushButton* driverInfo_ = nullptr;
  QLabel* cacheBadge_ = nullptr;
  class QPushButton* clearCacheBtn_ = nullptr;
  void refreshCacheStatus();
  void onClearCacheClicked();
  std::array<InfoRow, static_cast<std::size_t>(Field::Count)> rows_{};

  std::vector<std::filesystem::path> folderPaths_;
  QString folderSourceDisplay_;
  QString folderAlbumTitle_;
  std::filesystem::path catalogSourcePath_;
  std::vector<akseq::codec::snes::SnesSongEntry> romSongs_;
  akseq::codec::snes::SnesRomInfo rom_{};
  // THE DRIVER THE OPENED ROM IS, so the info column cannot report a different game's driver than the one
  // the import will use. Empty means "not set yet", and the column then says so rather than guessing ff4.
  std::string romDriverId_;
  // NES MODE's own rows: one title per song in ROM order, and the driver id the image identified as.
  std::vector<std::string> nesTitles_;
  std::string nesDriverId_;

  // THE CATALOGUE PATH'S STATE. `hasCatalog_` decides which shape this dialog is in: the tabbed
  // catalogue (setCatalogSongs) or one legacy single list. The tab rows are per tab, indexed by
  // `songListTabIndex`, so a tab switch restores the tab's own selection.
  akseq::collection::SongCatalog catalog_{};
  bool hasCatalog_ = false;
  // THE MUSIC ROWS' SECONDARY TEXT (parallel to `catalog_.music`), empty strings where a row has none: the
  // dialog shows it in the info column's FILE row and the row tooltip, exactly like the Songs tab. Only the
  // N64 ROM route fills it (companion-USF song title over the set blob's own seq name, user report 2026-11-12).
  std::vector<std::string> musicSubtitles_;
  akseq::collection::SongKind activeKind_ = akseq::collection::SongKind::Music;
  std::array<int, 2> tabRow_{-1, -1};

  QTimer* parseTimer_ = nullptr;
  int lastParsedRow_ = -1;
  // THE "OPEN GROUP" BUTTON and its state (2026-12-06). `groupQuery_` is the shell's answer for a row;
  // `groupOpenRequested_` is what the button's accept carries back to the shell.
  class QPushButton* groupOpenButton_ = nullptr;
  bool groupOpenRequested_ = false;
  std::function<bool(int, QString*)> groupQuery_;
};

}  // namespace akseq::ui
