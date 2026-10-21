// SongListPane — the "Song List" sidebar tab: browse songs in a collection,
// view details, and preview-play in sandbox without modifying the active song.

#pragma once

#include "theme.h"
#include "transport_button.h"
#include "akseq/codec/snes/akao_snes_v1.h"

#include <QWidget>

#include <array>
#include <filesystem>
#include <string>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTimer;
class QVBoxLayout;

namespace akseq::ui {

class SongListPane : public QWidget {
  Q_OBJECT

 public:
  enum class Mode { Empty, Folder, Rom, Nes };

  explicit SongListPane(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void retranslate();

  void clearCollection();
  void setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow, int activeRow = -1);
  void setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                   const akseq::codec::snes::SnesRomInfo& rom, const std::string& driverId,
                   int currentRow, int activeRow = -1);
  void setNesSongs(const std::vector<std::string>& titles, const std::string& driverId,
                   int currentRow, int activeRow = -1);

  [[nodiscard]] int selectedRow() const;
  [[nodiscard]] int currentRow() const;
  [[nodiscard]] Mode mode() const noexcept { return mode_; }

  void setPreviewStatus(bool playing, const QString& statusText);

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
  void parseSelectedFile();
  void clearInfo();
  void applyStyles();

  Theme theme_ = Theme::dark();
  Mode mode_ = Mode::Empty;

  QLabel* badgeLabel_ = nullptr;
  QLabel* countLabel_ = nullptr;
  QListWidget* list_ = nullptr;
  QLineEdit* filter_ = nullptr;
  TransportButton* playPreviewBtn_ = nullptr;
  TransportButton* stopPreviewBtn_ = nullptr;
  QPushButton* openBtn_ = nullptr;

  std::array<InfoRow, static_cast<std::size_t>(Field::Count)> rows_{};

  std::vector<std::filesystem::path> folderPaths_;
  std::vector<akseq::codec::snes::SnesSongEntry> romSongs_;
  akseq::codec::snes::SnesRomInfo rom_{};
  std::string romDriverId_;
  std::vector<std::string> nesTitles_;
  std::string nesDriverId_;

  int lastParsedRow_ = -1;
  int activeSongRow_ = -1;
  QTimer* parseTimer_ = nullptr;
};

}  // namespace akseq::ui
