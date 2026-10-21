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

#include "theme.h"
#include "transport_button.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // SnesSongEntry / SnesRomInfo: the ROM mode's data, by value

#include <QDialog>

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QTimer;
class QVBoxLayout;

namespace akseq::ui {

class SongListDialog : public QDialog {
  Q_OBJECT

 public:
  // WHERE THE LIST COMES FROM. `Folder` is the song folder's .psf/.minipsf files; `Rom` is the songs
  // `listSnesSongs` read out of the open ROM; `Nes` is an FF1/FF2/FF3 ROM's own track table, whose
  // titles come from the ROM-order research table (docs/41) because the image stores no names.
  enum class Mode { Folder, Rom, Nes };

  SongListDialog(const Theme& theme, Mode mode, QWidget* parent = nullptr);

  // FOLDER MODE. `currentRow` selects the row matching the loaded song (-1 for none).
  void setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow);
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

  // The row the user accepted, or -1. The shell owns the load itself: the dialog never touches the
  // filesystem beyond the read-only parse a selection performs.
  [[nodiscard]] int selectedRow() const;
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
  void refreshDriverNote();
  [[nodiscard]] InfoRow& infoRow(Field field) { return rows_[static_cast<std::size_t>(field)]; }
  void setRowVisible(Field field, bool visible);
  void onRowChanged(int row);
  void parseSelectedFile();
  void clearInfo();

  Theme theme_ = Theme::dark();
  Mode mode_ = Mode::Folder;

  QListWidget* list_ = nullptr;
  QLineEdit* filter_ = nullptr;
  TransportButton* playPreviewBtn_ = nullptr;
  TransportButton* stopPreviewBtn_ = nullptr;
  QComboBox* outputDriverCombo_ = nullptr;
  // TRUE once the user has picked a target in the combo. The per-song suggestion then stops moving it, so
  // an override chosen before opening (e.g. an FF8 song into the FF9 writer) survives the row change.
  bool outputDriverUserChosen_ = false;
  QLabel* driverNote_ = nullptr;
  std::array<InfoRow, static_cast<std::size_t>(Field::Count)> rows_{};

  std::vector<std::filesystem::path> folderPaths_;
  std::vector<akseq::codec::snes::SnesSongEntry> romSongs_;
  akseq::codec::snes::SnesRomInfo rom_{};
  // THE DRIVER THE OPENED ROM IS, so the info column cannot report a different game's driver than the one
  // the import will use. Empty means "not set yet", and the column then says so rather than guessing ff4.
  std::string romDriverId_;
  // NES MODE's own rows: one title per song in ROM order, and the driver id the image identified as.
  std::vector<std::string> nesTitles_;
  std::string nesDriverId_;
  QTimer* parseTimer_ = nullptr;
  int lastParsedRow_ = -1;
};

}  // namespace akseq::ui
