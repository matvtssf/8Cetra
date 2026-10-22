// SongListPane — the "Song List" sidebar tab: browse songs in a collection,
// view details, and preview-play in sandbox without modifying the active song.

#include "song_list_pane.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"
#include "akseq/psf/psf_file.h"
#include "akseq/codec/nds/nds_import.h"  // looksLikeNdsImage / importNds: the Nintendo DS 2SF family
#include "akseq/codec/ps2/square_ps2_import.h"  // importSquarePs2: the Square PS2 (FFX) PSF2 family

#include "song_list_filter.h"
#include "song_list_tabs.h"

#include <QComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace akseq::ui {

namespace {

QString formatTime(double seconds) {
  const int total = static_cast<int>(std::max(0.0, seconds));
  const int m = total / 60;
  const int s = total % 60;
  return QStringLiteral("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
}

std::pair<QLabel*, QLabel*> addTile(QBoxLayout* parent, const char* locKey,
                                   const QString& tileObjectName) {
  auto* tile = new QFrame(parent->parentWidget());
  tile->setObjectName(tileObjectName);
  auto* tileLayout = new QVBoxLayout(tile);
  tileLayout->setContentsMargins(10, 8, 10, 8);
  tileLayout->setSpacing(3);

  auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(locKey)), tile);
  caption->setObjectName(QStringLiteral("songListTileCaption"));
  caption->setProperty("locKey", QString::fromLatin1(locKey));
  tileLayout->addWidget(caption);

  auto* value = new QLabel(tile);
  value->setObjectName(QStringLiteral("songListTileValue"));
  value->setTextInteractionFlags(Qt::TextSelectableByMouse);
  tileLayout->addWidget(value);

  parent->addWidget(tile, 1);
  return {caption, value};
}

std::pair<QLabel*, QLabel*> addDetailRow(QVBoxLayout* parent, const char* locKey) {
  auto* row = new QWidget(parent->parentWidget());
  row->setObjectName(QStringLiteral("songListDetailRow"));
  auto* rowLayout = new QHBoxLayout(row);
  rowLayout->setContentsMargins(0, 0, 0, 0);
  rowLayout->setSpacing(8);

  auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(locKey)), row);
  caption->setObjectName(QStringLiteral("songListCaption"));
  caption->setProperty("locKey", QString::fromLatin1(locKey));
  caption->setFixedWidth(130);
  rowLayout->addWidget(caption);

  auto* value = new QLabel(row);
  value->setObjectName(QStringLiteral("songListValue"));
  value->setTextInteractionFlags(Qt::TextSelectableByMouse);
  rowLayout->addWidget(value, 1);

  parent->addWidget(row);
  return {caption, value};
}

}  // namespace

SongListPane::SongListPane(const Theme& theme, QWidget* parent)
    : QWidget(parent), theme_(theme) {
  setObjectName(QStringLiteral("songListPaneRoot"));

  auto* mainLayout = new QVBoxLayout(this);
  mainLayout->setContentsMargins(16, 14, 16, 14);
  mainLayout->setSpacing(12);

  // Body content: Left (List + actions) & Right (Facts)
  auto* bodyRow = new QHBoxLayout();
  bodyRow->setSpacing(14);

  auto* leftContainer = new QFrame(this);
  leftContainer->setObjectName(QStringLiteral("songListLeftContainer"));
  auto* leftCol = new QVBoxLayout(leftContainer);
  leftCol->setContentsMargins(8, 8, 8, 8);
  leftCol->setSpacing(8);
  buildLeftColumn(leftCol);
  bodyRow->addWidget(leftContainer);

  auto* rightContainer = new QFrame(this);
  rightContainer->setObjectName(QStringLiteral("songListInfo"));
  auto* rightCol = new QVBoxLayout(rightContainer);
  rightCol->setContentsMargins(16, 14, 16, 14);
  rightCol->setSpacing(10);
  buildInfoColumn(rightCol);
  rightCol->addStretch(1);
  bodyRow->addWidget(rightContainer, 1);

  mainLayout->addLayout(bodyRow, 1);

  parseTimer_ = new QTimer(this);
  parseTimer_->setSingleShot(true);
  parseTimer_->setInterval(250);
  connect(parseTimer_, &QTimer::timeout, this, &SongListPane::parseSelectedFile);

  applyStyles();
}

void SongListPane::buildLeftColumn(QVBoxLayout* left) {
  auto* metaRow = new QHBoxLayout();
  metaRow->setContentsMargins(2, 2, 2, 2);

  badgeLabel_ = new QLabel(left->parentWidget());
  badgeLabel_->setObjectName(QStringLiteral("songListBadge"));
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.folder")));
  metaRow->addWidget(badgeLabel_);

  metaRow->addSpacing(8);

  countLabel_ = new QLabel(left->parentWidget());
  countLabel_->setObjectName(QStringLiteral("songListHeroSub"));
  countLabel_->setText(QStringLiteral("0 songs"));
  metaRow->addWidget(countLabel_, 1);

  left->addLayout(metaRow);

  list_ = new QListWidget(left->parentWidget());
  list_->setObjectName(QStringLiteral("songListDialogList"));
  list_->setUniformItemSizes(true);
  list_->setFixedWidth(340);
  // THE SONG FILTER above it (song_list_filter.h), shared with the modal. The pane is persistent, so
  // retranslate() re-words the placeholder.
  filter_ = makeSongListFilterBox(left->parentWidget(), list_);
  filter_->setFixedWidth(340);
  left->addWidget(filter_);
  left->addWidget(list_, 1);

  connect(list_, &QListWidget::currentRowChanged, this, &SongListPane::onRowChanged);
  connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem*) {
    const int row = list_->currentRow();
    if (row >= 0) emit songSelected(row);
  });
  connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
    const int row = list_->currentRow();
    if (row >= 0) emit songOpenRequested(row);
  });

  // Action button strip below list
  auto* actionRow = new QHBoxLayout();
  actionRow->setContentsMargins(0, 4, 0, 2);
  actionRow->setSpacing(6);

  playPreviewBtn_ = new TransportButton(TransportIcon::Play, theme_, left->parentWidget());
  playPreviewBtn_->setFixedSize(30, 30);
  playPreviewBtn_->setBaseColor(theme_.transportPlay, theme_.transportPlayHover);
  playPreviewBtn_->setActiveColor(theme_.transportPlay, theme_.transportPlayHover);
  playPreviewBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("transport.play.hint")));
  playPreviewBtn_->setCursor(Qt::PointingHandCursor);
  connect(playPreviewBtn_, &QToolButton::clicked, this, [this]() {
    const int row = list_->currentRow();
    if (row >= 0) emit previewPlayRequested(row);
  });
  actionRow->addWidget(playPreviewBtn_);

  stopPreviewBtn_ = new TransportButton(TransportIcon::Stop, theme_, left->parentWidget());
  stopPreviewBtn_->setFixedSize(30, 30);
  stopPreviewBtn_->setBaseColor(theme_.transportStop, theme_.transportStopHover);
  stopPreviewBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("transport.stop.hint")));
  stopPreviewBtn_->setCursor(Qt::PointingHandCursor);
  stopPreviewBtn_->setEnabled(false);
  connect(stopPreviewBtn_, &QToolButton::clicked, this, &SongListPane::previewStopRequested);
  actionRow->addWidget(stopPreviewBtn_);

  openBtn_ = new QPushButton(QString::fromStdString(akseq::loc::tr("songlist.action.open")), left->parentWidget());
  openBtn_->setObjectName(QStringLiteral("primaryButton"));
  openBtn_->setFixedHeight(30);
  openBtn_->setCursor(Qt::PointingHandCursor);
  connect(openBtn_, &QPushButton::clicked, this, [this]() {
    const int row = list_->currentRow();
    if (row >= 0) emit songOpenRequested(row);
  });
  actionRow->addWidget(openBtn_, 1);

  left->addLayout(actionRow);
}

void SongListPane::buildInfoColumn(QVBoxLayout* column) {
  // 1. Hero Card: Title & File / Game
  auto* heroCard = new QFrame(this);
  heroCard->setObjectName(QStringLiteral("songListHero"));
  auto* heroLayout = new QVBoxLayout(heroCard);
  heroLayout->setContentsMargins(4, 2, 4, 4);
  heroLayout->setSpacing(4);

  auto* titleVal = new QLabel(heroCard);
  titleVal->setObjectName(QStringLiteral("songListHeroTitle"));
  titleVal->setTextInteractionFlags(Qt::TextSelectableByMouse);
  auto* titleCap = new QLabel(heroCard);
  titleCap->setVisible(false);
  heroLayout->addWidget(titleVal);
  infoRow(Field::Title) = {titleCap, titleVal};

  auto* fileVal = new QLabel(heroCard);
  fileVal->setObjectName(QStringLiteral("songListHeroSub"));
  fileVal->setTextInteractionFlags(Qt::TextSelectableByMouse);
  auto* fileCap = new QLabel(heroCard);
  fileCap->setVisible(false);
  heroLayout->addWidget(fileVal);
  infoRow(Field::File) = {fileCap, fileVal};

  auto* gameVal = new QLabel(heroCard);
  gameVal->setObjectName(QStringLiteral("songListHeroSub"));
  gameVal->setTextInteractionFlags(Qt::TextSelectableByMouse);
  auto* gameCap = new QLabel(heroCard);
  gameCap->setVisible(false);
  heroLayout->addWidget(gameVal);
  infoRow(Field::Game) = {gameCap, gameVal};

  column->addWidget(heroCard);

  // 2. Mini KPI Stat Tiles (Length, Tempo, Tracks, Channels)
  auto* tileContainer = new QFrame(this);
  tileContainer->setObjectName(QStringLiteral("songListTileContainer"));
  auto* tileRow = new QHBoxLayout(tileContainer);
  tileRow->setContentsMargins(0, 0, 0, 0);
  tileRow->setSpacing(8);

  const auto length = addTile(tileRow, "songlist.length", QStringLiteral("songListTile_length"));
  infoRow(Field::Length) = {length.first, length.second};
  const auto tempo = addTile(tileRow, "songlist.tempo", QStringLiteral("songListTile_tempo"));
  infoRow(Field::Tempo) = {tempo.first, tempo.second};
  const auto tracks = addTile(tileRow, "driver.score.tracks", QStringLiteral("songListTile_tracks"));
  infoRow(Field::Tracks) = {tracks.first, tracks.second};
  const auto channels = addTile(tileRow, "driver.score.channels", QStringLiteral("songListTile_channels"));
  infoRow(Field::Channels) = {channels.first, channels.second};

  column->addWidget(tileContainer);

  // 3. Details Card (Driver, Akao, Folder, Offset, Bytes)
  auto* detailsCard = new QFrame(this);
  detailsCard->setObjectName(QStringLiteral("songListDetails"));
  auto* detailsLayout = new QVBoxLayout(detailsCard);
  detailsLayout->setContentsMargins(4, 2, 4, 4);
  detailsLayout->setSpacing(6);

  const auto driver = addDetailRow(detailsLayout, "driver.label");
  infoRow(Field::Driver) = {driver.first, driver.second};
  const auto akao = addDetailRow(detailsLayout, "songlist.akao");
  infoRow(Field::Akao) = {akao.first, akao.second};
  const auto folder = addDetailRow(detailsLayout, "songlist.folder");
  infoRow(Field::Folder) = {folder.first, folder.second};
  const auto offset = addDetailRow(detailsLayout, "songlist.offset");
  infoRow(Field::Offset) = {offset.first, offset.second};
  const auto bytes = addDetailRow(detailsLayout, "songlist.bytes");
  infoRow(Field::Bytes) = {bytes.first, bytes.second};

  column->addWidget(detailsCard);
}

void SongListPane::setRowVisible(Field field, bool visible) {
  auto& row = rows_[static_cast<std::size_t>(field)];
  if (row.caption != nullptr) {
    row.caption->setVisible(visible);
    if (QWidget* p = row.caption->parentWidget()) {
      if (p->objectName().startsWith(QStringLiteral("songListTile_")) ||
          p->objectName() == QStringLiteral("songListDetailRow")) {
        p->setVisible(visible);
      }
    }
  }
  if (row.value != nullptr) {
    row.value->setVisible(visible);
  }
}

void SongListPane::setTheme(const Theme& theme) {
  theme_ = theme;
  if (playPreviewBtn_ != nullptr) {
    playPreviewBtn_->setTheme(theme);
    playPreviewBtn_->setBaseColor(theme_.transportPlay, theme_.transportPlayHover);
    playPreviewBtn_->setActiveColor(theme_.transportPlay, theme_.transportPlayHover);
  }
  if (stopPreviewBtn_ != nullptr) {
    stopPreviewBtn_->setTheme(theme);
    stopPreviewBtn_->setBaseColor(theme_.transportStop, theme_.transportStopHover);
  }
  applyStyles();
}

void SongListPane::applyStyles() {
  setStyleSheet(
      QStringLiteral(
          "QFrame#songListLeftContainer { background: %3; border: 1px solid %4; border-radius: 4px; }"
          "QFrame#songListInfo { background: %3; border: 1px solid %4; border-radius: 4px; }"
          "QFrame#songListOutputDriverPane { background: %3; border: 1px solid %4; border-radius: 4px; }"
          "QLabel#songListBadge { background: %5; color: %2; font-size: " AKSEQ_QSS_PX_10 "; font-weight: bold; border-radius: 2px; padding: 2px 6px; }"
          "QLabel#songListCaption { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; text-transform: uppercase; background: transparent; }"
          "QLabel#songListValue { color: %2; font-size: " AKSEQ_QSS_PX_12 "; font-family: monospace; font-weight: 600; background: transparent; }"
          "QLabel#songListHeroTitle { color: %2; font-size: " AKSEQ_QSS_PX_16 "; font-weight: bold; background: transparent; }"
          "QLabel#songListHeroSub { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-family: monospace; background: transparent; }"
          "QLabel#songListTileCaption { color: %1; font-size: " AKSEQ_QSS_PX_10 "; font-weight: bold; text-transform: uppercase; background: transparent; }"
          "QLabel#songListTileValue { color: %2; font-size: " AKSEQ_QSS_PX_15 "; font-weight: bold; font-family: monospace; background: transparent; }"
          "QFrame#songListHero { background: transparent; border: none; padding: 2px 0px; }"
          "QFrame#songListTileContainer { background: transparent; border: none; }"
          "QFrame[objectName^=\"songListTile_\"] { background: transparent; border: 1px solid %4; border-radius: 3px; }"
          "QFrame#songListDetails { background: transparent; border: none; padding: 2px 0px; }"
          "QWidget#songListDetailRow { background: transparent; }"
          "QListWidget#songListDialogList { background: %6; border: 1px solid %4; border-radius: 3px; color: %2; }"
          "QListWidget#songListDialogList::item { padding: 4px 6px; border-radius: 2px; }"
          "QListWidget#songListDialogList::item:hover { background: %7; }"
          "QListWidget#songListDialogList::item:selected { background: %5; color: %8; font-weight: bold; }"
          "QPushButton#primaryButton { background: %5; color: %8; border: none; border-radius: 3px; padding: 5px 12px; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; }"
          "QPushButton#primaryButton:hover { background: %9; }"
          "QPushButton#secondaryButton { background: %7; color: %2; border: 1px solid %4; border-radius: 3px; padding: 4px 10px; font-size: " AKSEQ_QSS_PX_11 "; }"
          "QPushButton#secondaryButton:hover { background: %3; }")
          .arg(theme_.textDim.name(),          // %1
               theme_.textPrimary.name(),      // %2
               theme_.panelAltBg.name(),       // %3
               theme_.border.name(),           // %4
               theme_.accent.name(),           // %5
               theme_.panelBg.name(),          // %6
               theme_.panelAltBg.lighter(115).name(), // %7
               theme_.windowBg.name(),         // %8
               theme_.accentHover.name()));    // %9
}

void SongListPane::retranslate() {
  if (playPreviewBtn_ != nullptr) {
    playPreviewBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("transport.play.hint")));
  }
  if (stopPreviewBtn_ != nullptr) {
    stopPreviewBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("transport.stop.hint")));
  }
  if (openBtn_ != nullptr) {
    openBtn_->setText(QString::fromStdString(akseq::loc::tr("songlist.action.open")));
  }
  if (filter_ != nullptr) {
    filter_->setPlaceholderText(
        QString::fromStdString(akseq::loc::tr("songlist.filter.placeholder")));
  }

  for (auto& row : rows_) {
    if (row.caption != nullptr) {
      const QString locKey = row.caption->property("locKey").toString();
      if (!locKey.isEmpty()) {
        row.caption->setText(QString::fromStdString(akseq::loc::tr(locKey.toStdString())));
      }
    }
  }

  if (mode_ == Mode::Folder) {
    badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.folder")));
    countLabel_->setText(QString::fromStdString(akseq::loc::tr(
        "songlist.count", {{"count", std::to_string(folderPaths_.size())}})));
  } else if (mode_ == Mode::Rom) {
    badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.snes")));
    countLabel_->setText(QString::fromStdString(akseq::loc::tr(
        "songlist.count", {{"count", std::to_string(romSongs_.size())}})));
  } else if (mode_ == Mode::Nes) {
    badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.nes")));
    countLabel_->setText(QString::fromStdString(akseq::loc::tr(
        "songlist.count", {{"count", std::to_string(nesTitles_.size())}})));
  }
}

void SongListPane::clearCollection() {
  mode_ = Mode::Empty;
  folderPaths_.clear();
  romSongs_.clear();
  rom_ = {};
  romDriverId_.clear();
  nesTitles_.clear();
  nesDriverId_.clear();
  lastParsedRow_ = -1;
  activeSongRow_ = -1;
  list_->clear();
  // THE FILTER GOES WITH THE COLLECTION: a cleared pane has nothing to narrow, so the box empties
  // too (its textChanged reapplies an empty filter, which is all rows visible).
  if (filter_ != nullptr) filter_->clear();
  countLabel_->setText(QStringLiteral("0 songs"));
  clearInfo();
}

void SongListPane::setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow, int activeRow) {
  mode_ = Mode::Folder;
  folderPaths_ = paths;
  activeSongRow_ = activeRow;
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.folder")));
  countLabel_->setText(QString::fromStdString(akseq::loc::tr(
      "songlist.count", {{"count", std::to_string(paths.size())}})));

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < paths.size(); ++i) {
    const auto& p = paths[i];
    QString label = QString::fromStdString(p.stem().string());
    if (static_cast<int>(i) == activeRow) {
      label += QStringLiteral("  [Active]");
    }
    auto* item = new QListWidgetItem(label, list_);
    item->setToolTip(QString::fromStdString(p.filename().string()));
    item->setData(Qt::UserRole, static_cast<int>(i));
  }
  list_->blockSignals(false);

  setRowVisible(Field::Game, false);
  setRowVisible(Field::Channels, false);
  setRowVisible(Field::Offset, false);
  setRowVisible(Field::Bytes, false);
  setRowVisible(Field::Folder, true);
  setRowVisible(Field::Length, true);
  setRowVisible(Field::Tempo, true);

  const int row = (currentRow >= 0 && currentRow < list_->count())
                      ? currentRow
                      : (list_->count() > 0 ? 0 : -1);
  clearInfo();
  if (row >= 0) {
    list_->setCurrentRow(row);
    updateInfoRow(row);
  }
  list_->blockSignals(false);
  // A REFILL KEEPS THE FILTER HONEST (song_list_filter.h): the box still holds its text and new rows
  // are visible by default, so the filter is reapplied after the fill - outside blockSignals, so the
  // reselect fires onRowChanged and the info column follows.
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

void SongListPane::setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                               const akseq::codec::snes::SnesRomInfo& rom,
                               const std::string& driverId, int currentRow, int activeRow) {
  mode_ = Mode::Rom;
  romSongs_ = songs;
  rom_ = rom;
  romDriverId_ = driverId;
  activeSongRow_ = activeRow;
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.snes")));
  countLabel_->setText(QString::fromStdString(akseq::loc::tr(
      "songlist.count", {{"count", std::to_string(songs.size())}})));

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < songs.size(); ++i) {
    const auto& song = songs[i];
    QString label = QStringLiteral("%1: %2")
                        .arg(song.index, 2, 10, QChar('0'))
                        .arg(QString::fromStdString(song.title));
    if (static_cast<int>(i) == activeRow) {
      label += QStringLiteral("  [Active]");
    }
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, song.index);
  }

  setRowVisible(Field::Folder, false);
  setRowVisible(Field::Length, false);
  setRowVisible(Field::Tempo, false);
  setRowVisible(Field::Game, true);
  setRowVisible(Field::Channels, true);
  setRowVisible(Field::Offset, true);
  setRowVisible(Field::Bytes, true);

  const int row = (currentRow >= 0 && currentRow < list_->count())
                      ? currentRow
                      : (list_->count() > 0 ? 0 : -1);
  clearInfo();
  if (row >= 0) {
    list_->setCurrentRow(row);
    updateInfoRow(row);
  }
  list_->blockSignals(false);
  // A REFILL KEEPS THE FILTER HONEST (song_list_filter.h): the box still holds its text and new rows
  // are visible by default, so the filter is reapplied after the fill - outside blockSignals, so the
  // reselect fires onRowChanged and the info column follows.
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

void SongListPane::setNesSongs(const std::vector<std::string>& titles, const std::string& driverId,
                               int currentRow, int activeRow) {
  mode_ = Mode::Nes;
  nesTitles_ = titles;
  nesDriverId_ = driverId;
  activeSongRow_ = activeRow;
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.nes")));
  countLabel_->setText(QString::fromStdString(akseq::loc::tr(
      "songlist.count", {{"count", std::to_string(titles.size())}})));

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < titles.size(); ++i) {
    const QString title = titles[i].empty() ? QStringLiteral("(unnamed)")
                                            : QString::fromStdString(titles[i]);
    QString label = QStringLiteral("%1: %2").arg(static_cast<int>(i), 2, 10, QChar('0')).arg(title);
    if (static_cast<int>(i) == activeRow) {
      label += QStringLiteral("  [Active]");
    }
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, static_cast<int>(i));
  }

  setRowVisible(Field::Folder, false);
  setRowVisible(Field::Length, false);
  setRowVisible(Field::Tempo, false);
  setRowVisible(Field::Offset, false);
  setRowVisible(Field::Bytes, false);
  setRowVisible(Field::Game, true);
  setRowVisible(Field::Channels, true);

  const int row = (currentRow >= 0 && currentRow < list_->count())
                      ? currentRow
                      : (list_->count() > 0 ? 0 : -1);
  clearInfo();
  if (row >= 0) {
    list_->setCurrentRow(row);
    updateInfoRow(row);
  }
  list_->blockSignals(false);
  // A REFILL KEEPS THE FILTER HONEST (song_list_filter.h): the box still holds its text and new rows
  // are visible by default, so the filter is reapplied after the fill - outside blockSignals, so the
  // reselect fires onRowChanged and the info column follows.
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

int SongListPane::selectedRow() const {
  return list_ == nullptr ? -1 : list_->currentRow();
}

int SongListPane::currentRow() const {
  return selectedRow();
}

void SongListPane::setPreviewStatus(bool playing, const QString& statusText) {
  Q_UNUSED(statusText);
  if (playPreviewBtn_ != nullptr) {
    playPreviewBtn_->setVisualState(playing ? TransportButton::VisualState::Active
                                           : TransportButton::VisualState::Normal);
  }
  if (stopPreviewBtn_ != nullptr) {
    stopPreviewBtn_->setEnabled(playing);
  }
}

bool SongListPane::clickPreviewForCheck(int row) {
  if (list_ == nullptr || row < 0 || row >= list_->count()) return false;
  list_->setCurrentRow(row);
  if (playPreviewBtn_ == nullptr) return false;
  // `click()`, not `emit previewPlayRequested(row)`: the button's own connection is the shipped path,
  // and it is the half a direct call would skip.
  playPreviewBtn_->click();
  return true;
}

void SongListPane::updateInfoRow(int row) {
  if (row < 0) {
    clearInfo();
    return;
  }

  if (mode_ == Mode::Nes) {
    lastParsedRow_ = row;
    if (row >= static_cast<int>(nesTitles_.size())) return;
    infoRow(Field::Title)
        .value->setText(nesTitles_[static_cast<std::size_t>(row)].empty()
                            ? QStringLiteral("(unnamed)")
                            : QString::fromStdString(nesTitles_[static_cast<std::size_t>(row)]));
    infoRow(Field::File).value->setText(QString());
    const auto* driver = akseq::config::driverById(nesDriverId_);
    infoRow(Field::Game)
        .value->setText(driver != nullptr
                            ? QString::fromStdString(akseq::loc::tr(driver->title))
                            : QString::fromStdString(nesDriverId_));
    if (driver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(driver->akaoVersion))));
      infoRow(Field::Tracks).value->setText(QString::number(driver->budget.maxTracks));
      infoRow(Field::Channels).value->setText(QStringLiteral("%1").arg(driver->budget.channels));
    }
    return;
  }

  if (mode_ == Mode::Rom) {
    lastParsedRow_ = row;
    if (row >= static_cast<int>(romSongs_.size())) return;
    const auto& song = romSongs_[static_cast<std::size_t>(row)];
    infoRow(Field::Title).value->setText(QString::fromStdString(song.title));
    infoRow(Field::File).value->setText(QString());
    infoRow(Field::Game).value->setText(QString::fromStdString(rom_.title));

    infoRow(Field::Offset).caption->setText(
        QString::fromStdString(akseq::loc::tr(song.addressIsAram ? "songlist.aramBase" : "songlist.offset")));
    infoRow(Field::Offset).value->setText(QStringLiteral("0x%1").arg(song.romOffset, 0, 16));
    infoRow(Field::Bytes).value->setText(QString::number(song.length));

    const auto* driver = romDriverId_.empty() ? nullptr : akseq::config::driverById(romDriverId_);
    if (driver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(driver->akaoVersion))));
      infoRow(Field::Tracks).value->setText(QString::number(driver->budget.maxTracks));
      infoRow(Field::Channels).value->setText(
          QStringLiteral("%1 %2")
              .arg(driver->budget.channels)
              .arg(QString::fromStdString(akseq::loc::tr(
                  "song.channels.of", {{"count", std::to_string(driver->budget.channels)}}))));
    } else {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr("driver.unknown")));
      infoRow(Field::Akao).value->setText(QString());
      infoRow(Field::Tracks).value->setText(QString());
      infoRow(Field::Channels).value->setText(QString());
    }
    return;
  }

  // Folder mode
  if (row >= static_cast<int>(folderPaths_.size())) return;
  const std::filesystem::path& path = folderPaths_[static_cast<std::size_t>(row)];
  infoRow(Field::File).value->setText(QString::fromStdString(path.filename().string()));
  infoRow(Field::Folder).value->setText(QString::fromStdString(path.parent_path().string()));
  infoRow(Field::Title).value->setText(QString::fromStdString(path.stem().string()));
  for (Field f : {Field::Driver, Field::Akao, Field::Tracks, Field::Length, Field::Tempo}) {
    infoRow(f).value->setText(QString());
  }
  parseTimer_->start();
}

void SongListPane::onRowChanged(int row) {
  updateInfoRow(row);
}

void SongListPane::parseSelectedFile() {
  const int row = list_->currentRow();
  if (row < 0 || row >= static_cast<int>(folderPaths_.size()) || row == lastParsedRow_) return;
  lastParsedRow_ = row;
  const std::filesystem::path& path = folderPaths_[static_cast<std::size_t>(row)];

  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) return;
  // PSF2 HAS NO PROGRAM TO FLATTEN (docs/123 §123.1): the song member's filesystem is the
  // content, so the flatten below is skipped for a chain containing one and the ffx branch
  // reads `psf2Files` instead — otherwise every .minipsf2 row would show dashes like an error.
  const bool isPsf2Chain =
      std::any_of(chain.value.begin(), chain.value.end(),
                  [](const akseq::psf::Psf& member) { return member.isPsf2; });
  akseq::psf::Result<akseq::psf::Program> program;
  if (isPsf2Chain) {
    program.value = akseq::psf::Program{};
  } else {
    program = akseq::psf::flatten(chain.value);
  }
  if (!program.ok()) return;

  if (!chain.value.empty()) {
    if (auto v = chain.value.front().tags.find("title")) {
      infoRow(Field::Title).value->setText(QString::fromStdString(std::string(*v)));
    }
    if (auto v = chain.value.front().tags.find("length")) {
      if (auto s = akseq::psf::parseTagSeconds(*v)) {
        infoRow(Field::Length).value->setText(formatTime(*s));
      }
    }
  }

  // FFX / SQUARE PS2 (docs/122/123): the same decoder the open path and the preview run, so the
  // info row cannot disagree with what opening the song plays (the NDS branch below is this
  // pattern's precedent — a family the FF7 `decode` cannot read).
  if (isPsf2Chain) {
    const akseq::psf::Psf& songMember = chain.value.back();
    std::span<const std::uint8_t> bgm;
    std::span<const std::uint8_t> wd;
    for (const auto& [name, payload] : songMember.psf2Files) {
      if (bgm.empty() && name.starts_with("music/") && name.ends_with(".bgm")) bgm = payload;
      if (wd.empty() && name.starts_with("wave/") && name.ends_with(".wd")) wd = payload;
    }
    if (bgm.empty() || wd.empty()) return;
    akseq::codec::psx::PsxImportOptions ffxOptions;
    ffxOptions.maxModelTracks = akseq::codec::akao::kMaxModelTracks;
    const auto imported = akseq::codec::ps2::importSquarePs2(bgm, wd, ffxOptions);
    if (!imported.ok()) return;
    infoRow(Field::Tracks).value->setText(QString::number(imported.value.sequence.tracks.size()));
    double ffxBpm = 0.0;
    std::uint16_t ffxPeriod = 0;
    if (akseq::edit::findTempo(imported.value.sequence, &ffxPeriod, &ffxBpm)) {
      infoRow(Field::Tempo).value->setText(QString::fromStdString(
          akseq::loc::tr("transport.bpm", {{"value", QString::number(ffxBpm, 'f', 2).toStdString()}})));
    }
    const std::string ffxDriverId = imported.value.game.empty() ? "ffx" : imported.value.game;
    if (const auto* ffxDriver = akseq::config::driverById(ffxDriverId); ffxDriver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(ffxDriver->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(ffxDriver->akaoVersion))));
    }
    return;
  }

  // NINTENDO DS NITRO (docs/120, 2026-10-21): a `.mini2sf` is not an AKAO image at all - it flattens to a
  // DS ARM7 firmware image plus its SDAT archive, and the two-byte overlay the flatten carries out is the
  // song selection. The FF7 `decode` below cannot read it ("no AKAO sequence header"), so this row would
  // show dashes for every DS file without this branch; importing is the same call the open path makes,
  // and the track/tempo rows are read off the converted sequence so the preview cannot disagree with it.
  if (akseq::codec::nds::looksLikeNdsImage(program.value.image)) {
    akseq::codec::nds::NdsSongSelection selection;
    selection.overlayVma = program.value.overlayVma;
    selection.overlay = std::span<const std::uint8_t>(program.value.overlay);
    const auto imported =
        akseq::codec::nds::importNds(program.value.image, program.value.loadVma, selection);
    if (!imported.ok()) return;
    infoRow(Field::Tracks).value->setText(QString::number(imported.value.sequence.tracks.size()));
    double ndsBpm = 0.0;
    std::uint16_t ndsPeriod = 0;
    if (akseq::edit::findTempo(imported.value.sequence, &ndsPeriod, &ndsBpm)) {
      infoRow(Field::Tempo).value->setText(QString::fromStdString(
          akseq::loc::tr("transport.bpm", {{"value", QString::number(ndsBpm, 'f', 2).toStdString()}})));
    }
    // THE REGISTRY ROW THE OPEN WILL USE. The archive's own SYMB names decide the game ("ctds"/"ff3ds"/
    // "ff4ds"); a standard archive that matches none uses the general "nds" row.
    const std::string ndsDriverId = imported.value.game.empty() ? "nds" : imported.value.game;
    if (const auto* ndsDriver = akseq::config::driverById(ndsDriverId); ndsDriver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(ndsDriver->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(ndsDriver->akaoVersion))));
    }
    return;
  }

  auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) return;
  const auto& seq = decoded.value;

  infoRow(Field::Tracks).value->setText(QString::number(seq.tracks.size()));

  double bpm = 0.0;
  std::uint16_t period = 0;
  if (akseq::edit::findTempo(seq, &period, &bpm)) {
    infoRow(Field::Tempo).value->setText(QString::fromStdString(
        akseq::loc::tr("transport.bpm", {{"value", QString::number(bpm, 'f', 2).toStdString()}})));
  }

  const auto& driver = akseq::config::defaultDriver();
  infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver.title)));
  infoRow(Field::Akao).value->setText(
      QString::fromStdString(std::string(akseq::config::akaoVersionName(driver.akaoVersion))));
}

void SongListPane::clearInfo() {
  lastParsedRow_ = -1;
  for (InfoRow& r : rows_) {
    if (r.value != nullptr) r.value->setText(QString());
  }
}

}  // namespace akseq::ui
