// SongListPane — the "Song List" sidebar tab: browse songs in a collection,
// view details, and preview-play in sandbox without modifying the active song.

#include "song_list_pane.h"

#include "io_dialogs.h"  // pathText: the lossless path->text conversion every folder label uses
#include "it_preview.h"  // describeItModuleFile: a `.it` row's own name, tracks and tempo (docs/148)

#include "akseq/archive/archive_reader.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"
#include "akseq/psf/psf_file.h"
#include "akseq/codec/nds/nds_import.h"  // looksLikeNdsImage / importNds: the Nintendo DS 2SF family
#include "akseq/codec/akao/akao_pe_import.h"  // Parasite Eve (AKAO VERSION_2), docs/235
#include "akseq/codec/ps2/square_ps2_import.h"  // importSquarePs2: the Square PS2 (FFX) PSF2 family

#include "song_list_filter.h"
#include "song_list_tabs.h"

#include <QComboBox>
#include <QApplication>
#include <QCheckBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace akseq::ui {

namespace {

QString formatTime(double seconds) {
  const int total = static_cast<int>(std::max(0.0, seconds));
  const int m = total / 60;
  const int s = total % 60;
  return QStringLiteral("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
}

// THE LOADED ROW'S MARKER, appended to the row's own name. Only the WORD is the catalog's: the two spaces
// and the brackets are layout, so a translation owns the word without having to preserve punctuation (the
// same split `sample_view_pane`'s repeat suffix documents). ONE function, because the four places that
// compose a row label - the three legacy lists and the catalogue - must mark the loaded row identically.
QString activeSongMarker() {
  return QStringLiteral("  [%1]").arg(QString::fromStdString(akseq::loc::tr("songlist.active")));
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
  // The count line comes from the ONE helper the three legacy setters and the catalogue already use, so the
  // empty state is the same sentence with 0 in it rather than a second English literal that never translated.
  countLabel_->setText(songListCountText(akseq::collection::SongKind::Music, 0));
  metaRow->addWidget(countLabel_, 1);

  left->addLayout(metaRow);

  // THE TWO-TAB STRIP (song_list_tabs.h, docs/124 D1). Hidden until a catalogued ROM/ISO collection
  // arrives; the folder list has no sound-effect source and keeps this pane's single-list shape.
  tabBar_ = makeSongListTabBar(left->parentWidget());
  tabBar_->setFixedWidth(340);
  connect(tabBar_, &QTabBar::currentChanged, this, &SongListPane::onTabChanged);
  left->addWidget(tabBar_);

  list_ = new QListWidget(left->parentWidget());
  list_->setObjectName(QStringLiteral("songListDialogList"));
  list_->setUniformItemSizes(true);
  list_->setFixedWidth(340);
  // THE SONG FILTER and sort dropdown above the list (song_list_filter.h / song_list_sort.h), shared with
  // the modal. The pane is persistent, so retranslate() re-words both controls.
  filterBar_ = new QWidget(left->parentWidget());
  filterBar_->setObjectName(QStringLiteral("songListFilterBar"));
  filterBar_->setFixedWidth(340);
  auto* filterRow = new QHBoxLayout(filterBar_);
  filterRow->setContentsMargins(0, 0, 0, 0);
  filterRow->setSpacing(6);
  filter_ = makeSongListFilterBox(filterBar_, list_);
  filter_->setMinimumWidth(0);
  filterRow->addWidget(filter_, 1);
  sortCombo_ = makeSongListSortCombo(filterBar_);
  filterRow->addWidget(sortCombo_, 0);
  left->addWidget(filterBar_);
  connect(sortCombo_, QOverload<int>::of(&QComboBox::activated), this,
          &SongListPane::onSortActivated);
  left->addWidget(list_, 1);

  // THE EMPTY SOUND-EFFECT TAB'S SENTENCE (docs/124 §124.1). It REPLACES the list when the active tab
  // has no rows: a bare empty list beside blank detail fields reads as a broken list, which is the
  // defect the FF5/FF6 Song List recorded.
  emptyLabel_ = new QLabel(songListEmptyTabMessage(), left->parentWidget());
  emptyLabel_->setObjectName(QStringLiteral("songListEmpty"));
  emptyLabel_->setWordWrap(true);
  emptyLabel_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
  emptyLabel_->setVisible(false);
  left->addWidget(emptyLabel_, 1);

  connect(list_, &QListWidget::currentRowChanged, this, [this](int visualRow) {
    onRowChanged(songListLogicalRow(list_, visualRow));
  });
  // THE HIGHLIGHT IS THE PREVIEW (the user, 2026-11-21: "if someone clicks on a song in the song list and
  // they push up / down, the new song is highlighted but doesn't preview ... maybe the preview should play
  // when highlighted instead?"). The mouse path is `itemClicked` (release); the keyboard path only ever
  // fires `currentRowChanged`, and it fires DURING the key press, with no mouse button down. So:
  //   * a mouse press changes the row too - `mouseButtons()` says so, and `itemClicked` owns that case,
  //     which keeps one preview per click;
  //   * the filter box's reselect and a rebuild run with focus elsewhere, so `hasFocus()` keeps a list
  //     refresh from sounding a song by itself;
  //   * and the Preview checkbox in the action strip is the user's switch for both paths.
  connect(list_, &QListWidget::currentRowChanged, this, [this](int visualRow) {
    const int row = songListLogicalRow(list_, visualRow);
    if (row < 0 || !autoPreview_ || !list_->hasFocus()) return;
    if (QApplication::mouseButtons() != Qt::NoButton) return;
    emit songSelected(row);
  });
  connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem*) {
    const int row = songListCurrentLogicalRow(list_);
    if (autoPreview_ && row >= 0) emit songSelected(row);
  });
  connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
    const int row = songListCurrentLogicalRow(list_);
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
    const int row = songListCurrentLogicalRow(list_);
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
    const int row = songListCurrentLogicalRow(list_);
    if (row >= 0) emit songOpenRequested(row);
  });
  // SMALLER, NOT FULL WIDTH (the user, 2026-11-21: "make the 'open in editor' button smaller and put the
  // checkbox there"). The button takes its natural width and the checkbox shares the strip with it.
  openBtn_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
  actionRow->addWidget(openBtn_);
  actionRow->addSpacing(4);

  // AUTOMATIC PREVIEW, on by default: unchecked, a highlighted row is described but not played, and the
  // Preview button is still the explicit way to hear it. It lives in the action strip because that is where
  // the list's verbs are, and its own background is transparent so it sits on the pane rather than on a
  // black plate.
  autoPreviewBox_ = new QCheckBox(QString::fromStdString(akseq::loc::tr("songlist.autoPreview")),
                                  left->parentWidget());
  autoPreviewBox_->setObjectName(QStringLiteral("songListAutoPreview"));
  autoPreviewBox_->setChecked(autoPreview_);
  autoPreviewBox_->setToolTip(QString::fromStdString(akseq::loc::tr("songlist.autoPreview.hint")));
  autoPreviewBox_->setCursor(Qt::PointingHandCursor);
  connect(autoPreviewBox_, &QCheckBox::toggled, this, [this](bool on) { autoPreview_ = on; });
  actionRow->addWidget(autoPreviewBox_);
  actionRow->addStretch(1);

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
          "QFrame#songListLeftContainer { background: %3; border: 1px solid %4; border-radius: 6px; }"
          "QFrame#songListInfo { background: %3; border: 1px solid %4; border-radius: 6px; }"
          "QFrame#songListOutputDriverPane { background: %3; border: 1px solid %4; border-radius: 6px; }"
          "QLabel#songListBadge { background: %5; color: %2; font-size: " AKSEQ_QSS_PX_10 "; font-weight: bold; border-radius: 4px; padding: 2px 6px; }"
          "QLabel#songListCaption { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; text-transform: uppercase; background: transparent; }"
          "QLabel#songListValue { color: %2; font-size: " AKSEQ_QSS_PX_12 "; font-family: monospace; font-weight: 600; background: transparent; }"
          "QLabel#songListHeroTitle { color: %2; font-size: " AKSEQ_QSS_PX_16 "; font-weight: bold; background: transparent; }"
          "QLabel#songListHeroSub { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-family: monospace; background: transparent; }"
          "QLabel#songListTileCaption { color: %1; font-size: " AKSEQ_QSS_PX_10 "; font-weight: bold; text-transform: uppercase; background: transparent; }"
          "QLabel#songListTileValue { color: %2; font-size: " AKSEQ_QSS_PX_15 "; font-weight: bold; font-family: monospace; background: transparent; }"
          "QFrame#songListHero { background: transparent; border: none; padding: 2px 0px; }"
          "QFrame#songListTileContainer { background: transparent; border: none; }"
          "QFrame[objectName^=\"songListTile_\"] { background: transparent; border: 1px solid %4; border-radius: 5px; }"
          "QFrame#songListDetails { background: transparent; border: none; padding: 2px 0px; }"
          "QWidget#songListDetailRow { background: transparent; }"
          "QListWidget#songListDialogList { background: %6; border: 1px solid %4; border-radius: 5px; color: %2; }"
          "QListWidget#songListDialogList::item { padding: 4px 6px; border-radius: 4px; }"
          "QListWidget#songListDialogList::item:hover { background: %7; }"
          "QListWidget#songListDialogList::item:selected { background: %5; color: %8; font-weight: bold; }"
          "QPushButton#primaryButton { background: %5; color: %8; border: none; border-radius: 5px; padding: 5px 12px; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; }"
          "QPushButton#primaryButton:hover { background: %9; }"
          "QPushButton#secondaryButton { background: %7; color: %2; border: 1px solid %4; border-radius: 5px; padding: 4px 10px; font-size: " AKSEQ_QSS_PX_11 "; }"
          "QPushButton#secondaryButton:hover { background: %3; }"
          "QCheckBox#songListAutoPreview { background: transparent; color: %2; font-size: " AKSEQ_QSS_PX_12 "; spacing: 8px; }"
          "QCheckBox#songListAutoPreview::indicator { width: 15px; height: 15px; border: 1px solid %4; border-radius: 4px; background: %10; }"
          "QCheckBox#songListAutoPreview::indicator:hover { border-color: %5; }"
          "QCheckBox#songListAutoPreview::indicator:checked { background: %5; border-color: %5; }"
          "QCheckBox#songListAutoPreview::indicator:checked:hover { background: %9; border-color: %9; }")
          .arg(theme_.textDim.name(),          // %1
               theme_.textPrimary.name(),      // %2
               theme_.panelAltBg.name(),       // %3
               theme_.border.name(),           // %4
               theme_.accent.name(),           // %5
               theme_.panelBg.name(),          // %6
               theme_.panelAltBg.lighter(115).name(), // %7
               // %8 IS TEXT ON THE ACCENT FILL. It was `windowBg` (#0e1015, near-black) — the selected row's
               // text was drawn near-black on the accent plate, which read as a black smear in the round's
               // "black backgrounds behind text" audit. The Theme has carried `textOnAccent` for exactly this
               // since the UI-10 audit; the row is one more place that needed it.
               theme_.textOnAccent.name(),     // %8
               theme_.accentHover.name(),      // %9
               theme_.controlBg.name())        // %10
      // THE EMPTY-TAB SENTENCE, a quiet line where the list would be.
      + QStringLiteral(
            "QLabel#songListEmpty { color: %1; font-size: " AKSEQ_QSS_PX_12
            "; background: transparent; padding: 8px 2px; }")
            .arg(theme_.textDim.name()));
  // The tab strip is themed by its own stylesheet (song_list_tabs.h), not by a selector here: the
  // same strip is used by the modal, whose root stylesheet is a different one.
  applySongListTabsTheme(tabBar_, theme_);
  applySongListSortTheme(sortCombo_, theme_);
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
  syncSongListSortCombo(sortCombo_, sortState_);
  if (autoPreviewBox_ != nullptr) {
    autoPreviewBox_->setText(QString::fromStdString(akseq::loc::tr("songlist.autoPreview")));
    autoPreviewBox_->setToolTip(QString::fromStdString(akseq::loc::tr("songlist.autoPreview.hint")));
  }

  for (auto& row : rows_) {
    if (row.caption != nullptr) {
      const QString locKey = row.caption->property("locKey").toString();
      if (!locKey.isEmpty()) {
        row.caption->setText(QString::fromStdString(akseq::loc::tr(locKey.toStdString())));
      }
    }
  }

  // THE PERSISTENT PANE'S TABS ARE RE-WORDED HERE: the modal is built fresh for every opening, but
  // this pane outlives a locale switch, so `retranslate()` is the only place its tab captions can be
  // brought into the new language (song_list_tabs.h).
  retranslateSongListTabBar(tabBar_);
  if (emptyLabel_ != nullptr) emptyLabel_->setText(songListEmptyTabMessage());

  switch (mode_) {
    case Mode::Empty:
      break;
    case Mode::Folder:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr(
          folderSourceDisplay_.isEmpty() ? "songlist.badge.folder" : "songlist.badge.archive")));
      countLabel_->setText(
          songListCountText(akseq::collection::SongKind::Music, folderPaths_.size()));
      break;
    case Mode::Rom:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.snes")));
      countLabel_->setText(
          songListCountText(akseq::collection::SongKind::Music, romSongs_.size()));
      break;
    case Mode::Nes:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.nes")));
      countLabel_->setText(
          songListCountText(akseq::collection::SongKind::Music, nesTitles_.size()));
      break;
    case Mode::Iso:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.iso")));
      break;
    case Mode::N64:
      // THE NINTENDO 64 SET (docs/165-170): its songs are the set image's Sequence blobs, so the badge
      // names the family exactly as the SNES/NES modes name theirs.
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.n64")));
      break;
    case Mode::Gc:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.gc")));
      break;
  }
  // THE CATALOGUE OWNS THE COUNT LINE when one is set: it belongs to the tab on show, not to a single
  // legacy list. The badge above is the source's family and does not change with the tab.
  if (hasCatalog_) {
    countLabel_->setText(songListCountText(activeKind_, catalog_.rows(activeKind_).size()));
  }

  // THE ROWS AND THE INFO VALUES ARE RE-FILLED HERE TOO, and that is not a cosy extra: a row's label carries
  // the loaded-row marker and the info column carries catalog sentences (the driver's title, the channel
  // count), so re-wording only the captions above would leave the marker and every value in the previous
  // locale after a runtime switch - the same defect docs/21 section 10.2 records for the panes that built
  // their words once. The setters are idempotent by design: they take the row already selected and the row
  // that is loaded, and recompose from the collection they are holding, so this is the one code path that
  // knows how a row label is built rather than a second copy of it.
  if (hasCatalog_) {
    rebuildCatalogTab();
  } else {
    // Copies, not the stored members: each setter assigns its argument back into that same member, and an
    // aliased argument would make the refill depend on self-assignment behaviour rather than on the copy.
    const int row = selectedRow();
    switch (mode_) {
      case Mode::Folder:
        setFolderSongs(std::vector<std::filesystem::path>(folderPaths_), row, activeSongRow_,
                       QString(folderSourceDisplay_), QString(folderAlbumTitle_));
        break;
      case Mode::Rom:
        setRomSongs(std::vector<akseq::codec::snes::SnesSongEntry>(romSongs_), rom_, romDriverId_, row,
                    activeSongRow_);
        break;
      case Mode::Nes:
        setNesSongs(std::vector<std::string>(nesTitles_), nesDriverId_, row, activeSongRow_);
        break;
      case Mode::Iso:
      case Mode::N64:
      case Mode::Gc:
      case Mode::Empty:
        break;
    }
  }
}

void SongListPane::clearCollection() {
  mode_ = Mode::Empty;
  hasCatalog_ = false;
  catalog_ = {};
  musicSubtitles_.clear();
  folderSourceDisplay_.clear();
  folderAlbumTitle_.clear();
  activeKind_ = akseq::collection::SongKind::Music;
  tabRow_.fill(-1);
  tabActiveRow_.fill(-1);
  if (tabBar_ != nullptr) tabBar_->setVisible(false);
  if (emptyLabel_ != nullptr) emptyLabel_->setVisible(false);
  if (filterBar_ != nullptr) filterBar_->setVisible(true);
  if (filter_ != nullptr) filter_->setVisible(true);
  list_->setVisible(true);
  folderPaths_.clear();
  folderSourceDisplay_.clear();
  folderAlbumTitle_.clear();
  romSongs_.clear();
  rom_ = {};
  romDriverId_.clear();
  nesTitles_.clear();
  nesDriverId_.clear();
  lastParsedRow_ = -1;
  activeSongRow_ = -1;
  sortState_ = {};
  syncSongListSortCombo(sortCombo_, sortState_);
  list_->clear();
  // THE FILTER GOES WITH THE COLLECTION: a cleared pane has nothing to narrow, so the box empties
  // too (its textChanged reapplies an empty filter, which is all rows visible).
  if (filter_ != nullptr) filter_->clear();
  countLabel_->setText(songListCountText(akseq::collection::SongKind::Music, 0));
  clearInfo();
}

void SongListPane::enterLegacyMode(Mode mode) {
  mode_ = mode;
  // THE PRE-CATALOGUE SHAPE, kept exactly (docs/124 D1): one list, no tab strip. The shell's call
  // sites are migrated to setCatalogSongs() separately, so these setters must not start showing tabs
  // or a second list in the meantime.
  hasCatalog_ = false;
  catalog_ = {};
  musicSubtitles_.clear();
  folderSourceDisplay_.clear();
  folderAlbumTitle_.clear();
  activeKind_ = akseq::collection::SongKind::Music;
  tabRow_.fill(-1);
  tabActiveRow_.fill(-1);
  if (tabBar_ != nullptr) tabBar_->setVisible(false);
  if (emptyLabel_ != nullptr) emptyLabel_->setVisible(false);
  if (filterBar_ != nullptr) filterBar_->setVisible(true);
  if (filter_ != nullptr) filter_->setVisible(true);
  list_->setVisible(true);
}

void SongListPane::setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow,
                                  int activeRow, const QString& sourceDisplay,
                                  const QString& albumTitle) {
  enterLegacyMode(Mode::Folder);
  folderPaths_ = paths;
  folderSourceDisplay_ = sourceDisplay;
  folderAlbumTitle_ = albumTitle;
  activeSongRow_ = activeRow;
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr(
      folderSourceDisplay_.isEmpty() ? "songlist.badge.folder" : "songlist.badge.archive")));
  countLabel_->setText(songListCountText(akseq::collection::SongKind::Music, paths.size()));

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < paths.size(); ++i) {
    const auto& p = paths[i];
    const QString stem = akseq::ui::pathText(p.stem());
    const QString filename = akseq::ui::pathText(p.filename());
    QString nameLabel = stem;
    QString nameSortKey = stem;
    std::string ext = akseq::ui::pathUtf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".spc") {
      const akseq::archive::SpcTagInfo tag = akseq::archive::readSpcTagInfo(p);
      if (!tag.songTitle.empty()) {
        const QString title = QString::fromStdString(tag.songTitle);
        nameSortKey = title;
        if (!stem.contains(title, Qt::CaseInsensitive)) {
          nameLabel = QStringLiteral("%1 — %2").arg(stem, title);
        }
      }
    }
    const bool isActive = (static_cast<int>(i) == activeRow);
    auto* item = new QListWidgetItem(nameLabel, list_);
    item->setToolTip(filename);
    item->setData(Qt::UserRole, static_cast<int>(i));
    setSongListItemSortData(item, static_cast<int>(i), nameLabel, nameSortKey, filename, filename,
                            isActive);
  }
  applySongListSort(list_, sortState_, activeSongMarker());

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
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) list_->setCurrentRow(visualRow);
  list_->blockSignals(false);
  clearInfo();
  if (row >= 0) updateInfoRow(row);
  // A REFILL KEEPS THE FILTER HONEST (song_list_filter.h): the box still holds its text and new rows
  // are visible by default, so the filter is reapplied after the fill - outside blockSignals, so the
  // reselect fires onRowChanged and the info column follows.
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

void SongListPane::setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                               const akseq::codec::snes::SnesRomInfo& rom,
                               const std::string& driverId, int currentRow, int activeRow) {
  enterLegacyMode(Mode::Rom);
  romSongs_ = songs;
  rom_ = rom;
  romDriverId_ = driverId;
  activeSongRow_ = activeRow;
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.snes")));
  countLabel_->setText(songListCountText(akseq::collection::SongKind::Music, songs.size()));

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < songs.size(); ++i) {
    const auto& song = songs[i];
    const QString title = QString::fromStdString(song.title);
    const QString label = QStringLiteral("%1: %2").arg(song.index, 2, 10, QChar('0')).arg(title);
    const bool isActive = (static_cast<int>(i) == activeRow);
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, song.index);
    setSongListItemSortData(item, static_cast<int>(i), label, title, title, title, isActive);
  }
  applySongListSort(list_, sortState_, activeSongMarker());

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
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) list_->setCurrentRow(visualRow);
  list_->blockSignals(false);
  clearInfo();
  if (row >= 0) updateInfoRow(row);
  // A REFILL KEEPS THE FILTER HONEST (song_list_filter.h): the box still holds its text and new rows
  // are visible by default, so the filter is reapplied after the fill - outside blockSignals, so the
  // reselect fires onRowChanged and the info column follows.
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

void SongListPane::setNesSongs(const std::vector<std::string>& titles, const std::string& driverId,
                               int currentRow, int activeRow) {
  enterLegacyMode(Mode::Nes);
  nesTitles_ = titles;
  nesDriverId_ = driverId;
  activeSongRow_ = activeRow;
  badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.nes")));
  countLabel_->setText(songListCountText(akseq::collection::SongKind::Music, titles.size()));

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < titles.size(); ++i) {
    const QString title = titles[i].empty()
                              ? QString::fromStdString(akseq::loc::tr("songlist.unnamed"))
                              : QString::fromStdString(titles[i]);
    const QString label = QStringLiteral("%1: %2").arg(static_cast<int>(i), 2, 10, QChar('0')).arg(title);
    const bool isActive = (static_cast<int>(i) == activeRow);
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, static_cast<int>(i));
    setSongListItemSortData(item, static_cast<int>(i), label, title, title, title, isActive);
  }
  applySongListSort(list_, sortState_, activeSongMarker());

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
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) list_->setCurrentRow(visualRow);
  list_->blockSignals(false);
  clearInfo();
  if (row >= 0) updateInfoRow(row);
  // A REFILL KEEPS THE FILTER HONEST (song_list_filter.h): the box still holds its text and new rows
  // are visible by default, so the filter is reapplied after the fill - outside blockSignals, so the
  // reselect fires onRowChanged and the info column follows.
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

int SongListPane::selectedRow() const {
  return songListCurrentLogicalRow(list_);
}

int SongListPane::currentRow() const {
  return selectedRow();
}

// ===============================================================================================
// THE TWO-TAB CATALOGUE (docs/124 D1/D2)
// ===============================================================================================

void SongListPane::setCatalogSongs(akseq::collection::SongCatalog catalog, Mode mode,
                                   const akseq::codec::snes::SnesRomInfo& rom,
                                   const std::string& driverId, int currentMusicRow,
                                   int activeMusicRow, int currentSfxRow, int activeSfxRow,
                                   const std::vector<std::string>& musicSubtitles) {
  const bool hadCatalog = hasCatalog_;
  mode_ = mode;
  hasCatalog_ = true;
  catalog_ = std::move(catalog);
  // THE ROWS' SECONDARY TEXT travels with the rows it describes; a caller with none passes nothing and the
  // FILE row stays empty, which is every mode but the N64 ROM route.
  musicSubtitles_ = musicSubtitles;
  rom_ = rom;
  romDriverId_ = driverId;
  folderPaths_.clear();
  folderSourceDisplay_.clear();
  folderAlbumTitle_.clear();
  romSongs_.clear();
  nesTitles_.clear();
  nesDriverId_.clear();
  lastParsedRow_ = -1;
  activeSongRow_ = -1;

  tabRow_[kSongListTabMusic] = currentMusicRow;
  tabRow_[kSongListTabSoundEffect] = currentSfxRow;
  tabActiveRow_[kSongListTabMusic] = activeMusicRow;
  tabActiveRow_[kSongListTabSoundEffect] = activeSfxRow;
  // THE LOADED SONG OWNS THE FIRST SELECTION. On the first refresh after a source is opened there is no
  // remembered row yet (the shell passes `musicRow()/soundEffectRow()`, both -1 at that moment), so the
  // active row is the honest starting point - the rule the legacy folder path states in so many words.
  // A remembered row means the user has browsed since, and that is never overridden.
  if (tabRow_[kSongListTabMusic] < 0) tabRow_[kSongListTabMusic] = activeMusicRow;
  if (tabRow_[kSongListTabSoundEffect] < 0) tabRow_[kSongListTabSoundEffect] = activeSfxRow;

  // THE TAB THE USER WAS ON SURVIVES A REFRESH: reloading after opening a song must not throw the
  // sidebar from the sound-effect list back to the music list. A pane with no catalogue yet starts on
  // Music - unless the source has no music at all, in which case the tab with rows is the honest
  // landing place.
  if (!hadCatalog) {
    activeKind_ = (catalog_.music.empty() && !catalog_.soundEffects.empty())
                      ? akseq::collection::SongKind::SoundEffect
                      : akseq::collection::SongKind::Music;
  }
  // A CHECK-ONLY SEAM (song_list_tabs.h): a screenshot run can name the tab it wants to photograph.
  if (akseq::collection::SongKind forced; songListTabOverrideForCheck(forced)) activeKind_ = forced;
  syncCatalogChrome();
  rebuildCatalogTab();
}

void SongListPane::onTabChanged(int index) {
  if (!hasCatalog_) return;
  const akseq::collection::SongKind kind = songListTabKind(index);
  if (kind == activeKind_) return;
  activeKind_ = kind;
  // The previous tab's row is already remembered (`storeActiveRow` on every selection), so the new
  // tab's own row can be restored by the rebuild.
  syncCatalogChrome();
  rebuildCatalogTab();
}

void SongListPane::onSortActivated(int index) {
  sortState_.activateOption(index);
  syncSongListSortCombo(sortCombo_, sortState_);
  applySongListSort(list_, sortState_, activeSongMarker());
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

void SongListPane::syncCatalogChrome() {
  const std::size_t tab = static_cast<std::size_t>(songListTabIndex(activeKind_));
  const auto& rows = catalog_.rows(activeKind_);
  const bool tabbed =
      hasCatalog_ &&
      (mode_ == Mode::Rom || mode_ == Mode::Nes || mode_ == Mode::Iso || mode_ == Mode::N64);
  if (tabBar_ != nullptr) {
    // The tab bar is set from the state, not the other way round: `onTabChanged` reacts to a click,
    // and this path must not feed the click back in.
    const QSignalBlocker blocker(tabBar_);
    tabBar_->setCurrentIndex(static_cast<int>(tab));
    tabBar_->setVisible(tabbed);
  }
  switch (mode_) {
    case Mode::Rom:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.snes")));
      break;
    case Mode::Nes:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.nes")));
      break;
    case Mode::Iso:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.iso")));
      break;
    case Mode::N64:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.n64")));
      break;
    case Mode::Gc:
      badgeLabel_->setText(QString::fromStdString(akseq::loc::tr("songlist.badge.gc")));
      break;
    case Mode::Empty:
    case Mode::Folder:
      break;  // A catalogue is never either of these; their badge is retranslate()'s business.
  }
  countLabel_->setText(songListCountText(activeKind_, rows.size()));

  // THE EMPTY-TAB STATE. A sound-effect tab with no rows says so in words and takes the list's space,
  // rather than leaving an empty list beside blank detail fields. The filter box goes with an empty
  // tab: there is nothing to narrow.
  const bool empty = rows.empty();
  const bool emptySoundEffect =
      empty && activeKind_ == akseq::collection::SongKind::SoundEffect;
  if (emptyLabel_ != nullptr) emptyLabel_->setVisible(emptySoundEffect);
  if (list_ != nullptr) list_->setVisible(!emptySoundEffect);
  if (filterBar_ != nullptr) filterBar_->setVisible(!empty);
  if (filter_ != nullptr) filter_->setVisible(!empty);
  if (empty) hideCatalogFields();
}

void SongListPane::rebuildCatalogTab() {
  const std::size_t tab = static_cast<std::size_t>(songListTabIndex(activeKind_));
  const auto& rows = catalog_.rows(activeKind_);
  const int activeRow = tabActiveRow_[tab];

  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const akseq::collection::CatalogSong& song = rows[i];
    const QString nameLabel = QString::fromStdString(song.title);
    const bool hasSubtitle = activeKind_ == akseq::collection::SongKind::Music &&
                             i < musicSubtitles_.size() && !musicSubtitles_[i].empty();
    const QString filenameLabel =
        hasSubtitle ? QString::fromStdString(musicSubtitles_[i]) : nameLabel;
    // THE LOADED ROW IS MARKED IN WHICHEVER TAB IT LIVES: `applySongListSort` appends the localized
    // marker to the flagged item so switching between Name and Filename preserves it cleanly.
    const bool isActive = (static_cast<int>(i) == activeRow);
    auto* item = new QListWidgetItem(nameLabel, list_);
    setSongListItemSortData(item, static_cast<int>(i), nameLabel, nameLabel, filenameLabel,
                            filenameLabel, isActive);
    // The address in the tooltip, not in the label: the info column already shows the selected row's
    // numbers, and the list stays a list of names. Each answer is shown only if the catalogue has it -
    // a family that does not measure its data's length gets no "0 bytes" tooltip. The unit is a catalog
    // sentence with the number as a placeholder, so Japanese can put the count where it belongs.
    QString tip = song.address != 0 ? QStringLiteral("0x%1").arg(song.address, 0, 16) : QString();
    // THE ROW'S SECONDARY TEXT (the sequence's own name/id under a companion-rip song title) goes into the
    // tooltip; the list stays a list of NAMES, and the info column repeats it beside them.
    if (hasSubtitle) {
      if (!tip.isEmpty()) tip += QStringLiteral("  ");
      tip += QString::fromStdString(musicSubtitles_[i]);
    }
    if (song.length != 0) {
      if (!tip.isEmpty()) tip += QStringLiteral("  ");
      tip += QString::fromStdString(akseq::loc::tr(
          "songlist.tip.bytes", {{"bytes", std::to_string(song.length)}}));
    }
    if (!tip.isEmpty()) item->setToolTip(tip);
  }
  applySongListSort(list_, sortState_, activeSongMarker());
  int row = tabRow_[tab];
  if (row < 0 || row >= static_cast<int>(rows.size())) row = rows.empty() ? -1 : 0;
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) list_->setCurrentRow(visualRow);
  list_->blockSignals(false);
  storeActiveRow(row);

  clearInfo();
  if (row >= 0) updateInfoRow(row);
  // A TAB SWITCH KEEPS THE FILTER HONEST (song_list_filter.h): the box keeps its text, the same needle
  // is applied to the new tab's rows, and rows are hidden, never renumbered.
  if (filter_ != nullptr && !rows.empty()) applySongListFilter(list_, filter_->text());
}

void SongListPane::storeActiveRow(int row) {
  tabRow_[static_cast<std::size_t>(songListTabIndex(activeKind_))] = row;
}

void SongListPane::hideCatalogFields() {
  for (std::size_t i = 0; i < rows_.size(); ++i) {
    setRowVisible(static_cast<Field>(i), false);
  }
}

void SongListPane::applyCatalogFieldVisibility(bool hasRow, bool hasAddress, bool hasLength,
                                              bool soundEffect) {
  // WHAT A CATALOGUE ROW CAN ANSWER. Music and sound effects both show the driver registry's facts;
  // the sound-effect tab hides the FILE row (a catalogue has no file) and the folder-mode rows it has
  // no answer for (Length/Tempo/Folder - a tag length and a BPM belong to a file on disk).
  setRowVisible(Field::Title, hasRow);
  setRowVisible(Field::File, hasRow && !soundEffect);
  setRowVisible(Field::Game, hasRow);
  setRowVisible(Field::Driver, hasRow);
  setRowVisible(Field::Akao, hasRow);
  setRowVisible(Field::Tracks, hasRow);
  setRowVisible(Field::Channels, hasRow);
  setRowVisible(Field::Folder, false);
  setRowVisible(Field::Length, false);
  setRowVisible(Field::Tempo, false);
  // ADDRESS AND LENGTH ARE SEPARATE ANSWERS (song_catalog.h's 0/0 contract): the offset row exists only
  // when the family reports an address, the byte row only when it reports a length. Showing "BYTES 0"
  // for a family that simply does not measure the size is the invented-fact defect docs/124 records.
  setRowVisible(Field::Offset, hasRow && hasAddress);
  setRowVisible(Field::Bytes, hasRow && hasLength);
}

void SongListPane::updateCatalogInfoRow(int row) {
  const auto& rows = catalog_.rows(activeKind_);
  if (row < 0 || row >= static_cast<int>(rows.size())) {
    applyCatalogFieldVisibility(false, false, false, false);
    clearInfo();
    return;
  }
  const akseq::collection::CatalogSong& song = rows[static_cast<std::size_t>(row)];
  const bool soundEffect = activeKind_ == akseq::collection::SongKind::SoundEffect;
  // Each answer is judged on its own: a known address with an unmeasured length is a real state (FF1's
  // effects are walked code whose end this build does not claim to know).
  const bool hasAddress = song.address != 0;
  const bool hasLength = song.length != 0;
  applyCatalogFieldVisibility(true, hasAddress, hasLength, soundEffect);
  lastParsedRow_ = row;

  infoRow(Field::Title).value->setText(QString::fromStdString(song.title));
  // THE FILE ROW IS THE SECONDARY TEXT (there is no file behind a catalogue row). The N64 ROM route fills it
  // with the sequence blob's own name/id so the rip's song title and the engine's seq id sit together; every
  // other catalogue leaves it empty exactly as before (user report 2026-11-12, item 5).
  const bool musicRow = activeKind_ == akseq::collection::SongKind::Music;
  infoRow(Field::File).value->setText(
      musicRow && row < static_cast<int>(musicSubtitles_.size())
          ? QString::fromStdString(musicSubtitles_[static_cast<std::size_t>(row)])
          : QString());

  // GAME: the catalogue's own name for its source (an ISO's "Final Fantasy VII disc 1") wins; the ROM
  // probe's title is the fallback. An unidentified source leaves the row empty rather than guessing.
  infoRow(Field::Game).value->setText(
      !catalog_.sourceName.empty() ? QString::fromStdString(catalog_.sourceName)
                                   : QString::fromStdString(rom_.title));

  // THE DRIVER AND THE HARDWARE, from the registry the import itself uses, so the column cannot promise
  // a driver the load will not pick. The row's own source driver wins when a mixed catalogue states one (the
  // CT PSX paired list's SFC/SNES rows are cartridge songs, not PlayStation ones); otherwise the catalogue's
  // id wins because an ISO never had a ROM probe.
  const std::string driverId = !song.sourceDriverId.empty()
                                   ? song.sourceDriverId
                                   : (!catalog_.driverId.empty() ? catalog_.driverId : romDriverId_);
  const auto* driver = driverId.empty() ? nullptr : akseq::config::driverById(driverId);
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
    // A SOURCE THAT COULD ONLY NAME ITS DRIVER ID (a probe that read no title) would otherwise print
    // "ff5" as the GAME. The registry's localized title is the same game, so it is the honest label.
    if (catalog_.sourceName == driverId) {
      infoRow(Field::Game).value->setText(QString::fromStdString(akseq::loc::tr(driver->title)));
    }
  } else {
    infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr("driver.unknown")));
    infoRow(Field::Akao).value->setText(QString());
    infoRow(Field::Tracks).value->setText(QString());
    infoRow(Field::Channels).value->setText(QString());
  }

  // THE ADDRESS ROWS ARE LABELLED BY WHAT THE NUMBER IS, exactly as the ROM modes do: a cartridge
  // offset says ROM OFFSET, an ARAM-relative address says ARAM BASE.
  infoRow(Field::Offset).caption->setText(QString::fromStdString(
      akseq::loc::tr(song.addressIsAram ? "songlist.aramBase" : "songlist.offset")));
  infoRow(Field::Offset)
      .value->setText(hasAddress ? QStringLiteral("0x%1").arg(song.address, 0, 16) : QString());
  infoRow(Field::Bytes).value->setText(hasLength ? QString::number(song.length) : QString());
}

akseq::collection::CatalogSong const* SongListPane::selectedSong() const {
  if (!hasCatalog_) return nullptr;
  const auto& rows = catalog_.rows(activeKind_);
  const int row = songListCurrentLogicalRow(list_);
  if (row < 0 || row >= static_cast<int>(rows.size())) return nullptr;
  return &rows[static_cast<std::size_t>(row)];
}

int SongListPane::musicRow() const {
  if (hasCatalog_) return tabRow_[kSongListTabMusic];
  // The legacy ROM/NES setters are single MUSIC lists; the folder list has no catalogue row at all,
  // so it is not reported as one.
  return (mode_ == Mode::Rom || mode_ == Mode::Nes) ? selectedRow() : -1;
}

int SongListPane::soundEffectRow() const {
  return hasCatalog_ ? tabRow_[kSongListTabSoundEffect] : -1;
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
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow < 0) return false;
  {
    // The check drives the BUTTON, not the highlight: a programmatic selection must not also fire the
    // automatic-preview path, or the check would count two starts where a user's click makes one.
    const QSignalBlocker blocker(list_);
    list_->setCurrentRow(visualRow);
  }
  if (playPreviewBtn_ == nullptr) return false;
  // `click()`, not `emit previewPlayRequested(row)`: the button's own connection is the shipped path,
  // and it is the half a direct call would skip.
  playPreviewBtn_->click();
  return true;
}

void SongListPane::setAutoPreviewEnabled(bool enabled) {
  autoPreview_ = enabled;
  if (autoPreviewBox_ != nullptr) {
    const QSignalBlocker blocker(autoPreviewBox_);
    autoPreviewBox_->setChecked(enabled);
  }
}

void SongListPane::updateInfoRow(int row) {
  if (row < 0) {
    clearInfo();
    return;
  }

  // THE TABBED CATALOGUE FIRST: its rows are not the legacy vectors below, and its visibility rules
  // depend on the active tab as well as on the row, so it owns its own column update.
  if (hasCatalog_) {
    updateCatalogInfoRow(row);
    return;
  }

  if (mode_ == Mode::Nes) {
    lastParsedRow_ = row;
    if (row >= static_cast<int>(nesTitles_.size())) return;
    infoRow(Field::Title)
        .value->setText(nesTitles_[static_cast<std::size_t>(row)].empty()
                            ? QString::fromStdString(akseq::loc::tr("songlist.unnamed"))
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
  infoRow(Field::File).value->setText(akseq::ui::pathText(path.filename()));
  infoRow(Field::Folder).value->setText(
      folderSourceDisplay_.isEmpty() ? akseq::ui::pathText(path.parent_path()) : folderSourceDisplay_);
  infoRow(Field::Title).value->setText(akseq::ui::pathText(path.stem()));
  setRowVisible(Field::Game, false);
  for (Field f : {Field::Driver, Field::Akao, Field::Tracks, Field::Length, Field::Tempo}) {
    infoRow(f).value->setText(QString());
  }
  {
    std::string ext = akseq::ui::pathUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".spc") {
      const akseq::archive::SpcTagInfo tag = akseq::archive::readSpcTagInfo(path);
      if (!tag.songTitle.empty()) {
        infoRow(Field::Title).value->setText(QString::fromStdString(tag.songTitle));
      }
      const QString gameText = !tag.gameTitle.empty()
                                   ? QString::fromStdString(tag.gameTitle)
                                   : folderAlbumTitle_;
      if (!gameText.isEmpty()) {
        setRowVisible(Field::Game, true);
        infoRow(Field::Game).value->setText(gameText);
      }
      if (tag.lengthSeconds > 0) {
        infoRow(Field::Length).value->setText(formatTime(static_cast<double>(tag.lengthSeconds)));
      }
    }
  }
  parseTimer_->start();
}

void SongListPane::onRowChanged(int row) {
  // THE ACTIVE TAB REMEMBERS ITS ROW AS THE USER MOVES (docs/124 D1): a tab switch restores it, and a
  // refresh hands it back through musicRow()/soundEffectRow(). A cleared list (row < 0) is a rebuild,
  // not a choice, so it must not overwrite the remembered row.
  if (hasCatalog_ && row >= 0) storeActiveRow(row);
  updateInfoRow(row);
}

void SongListPane::parseSelectedFile() {
  const int row = songListCurrentLogicalRow(list_);
  if (row < 0 || row >= static_cast<int>(folderPaths_.size()) || row == lastParsedRow_) return;
  lastParsedRow_ = row;
  const std::filesystem::path& path = folderPaths_[static_cast<std::size_t>(row)];

  // ONLY THE PSF FAMILY GOES THROUGH THE PSF READER. A folder collection can hold `.spc` snapshots and NES
  // cartridges too; `loadChain` cannot read either, and its FAILURE path builds a sentence from
  // `path.string()` -- which THROWS for a name outside the ANSI code page, aborting the process (the reported
  // "opening an SPC folder crashes", measured 2026-10-25: a Japanese filename in the folder crashed 250 ms
  // after any load, when this debounce fired). A `.spc` row's own facts come from `updateInfoRow`'s probes;
  // the PSF chain has nothing to add.
  std::string extension = akseq::ui::pathUtf8(path.extension());
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  // A STANDALONE MODULE ROW (docs/148). No chain, no tags, no flattened image: the module itself answers
  // through the same registry read the open path and the Open modal's row use, so the name/driver/track
  // count/tempo shown here cannot disagree with what opening the row loads. The describe is the cheap one
  // (no PSX-ADPCM bank), because this runs on every selection change.
  if (extension == ".it") {
    const auto info = akseq::ui::describeItModuleFile(path);
    if (!info.ok()) return;
    if (!info.value.title.empty()) {
      infoRow(Field::Title).value->setText(QString::fromStdString(info.value.title));
    }
    if (const auto* driverRow = akseq::config::driverById("it"); driverRow != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driverRow->title)));
      infoRow(Field::Akao).value->setText(QString::fromStdString(
          std::string(akseq::config::akaoVersionName(driverRow->akaoVersion))));
    }
    if (info.value.tracks > 0) {
      infoRow(Field::Tracks).value->setText(QString::number(info.value.tracks));
    }
    if (info.value.tempoFound) {
      infoRow(Field::Tempo)
          .value->setText(QString::fromStdString(
              akseq::loc::tr("transport.bpm",
                             {{"value", QString::number(info.value.bpm, 'f', 2).toStdString()}})));
    }
    return;
  }
  if (extension != ".psf" && extension != ".minipsf" && extension != ".mini2sf" && extension != ".2sf" &&
      extension != ".psf2" && extension != ".minipsf2") {
    return;
  }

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

  // PARASITE EVE (AKAO VERSION_2, docs/235): the FF7 `decode` below cannot read a VERSION_2 image (its
  // track-pointer table is at 0x20 and its control opcodes live behind 0xFC), so every Parasite Eve row
  // would show dashes without this branch. The rows are read off the same import the open path runs.
  if (akseq::codec::akao::looksLikePeImage(program.value.image)) {
    const auto imported = akseq::codec::akao::importPe(program.value.image, program.value.loadVma);
    if (!imported.ok()) return;
    infoRow(Field::Tracks).value->setText(QString::number(imported.value.sequence.tracks.size()));
    double peBpm = 0.0;
    std::uint16_t pePeriod = 0;
    if (akseq::edit::findTempo(imported.value.sequence, &pePeriod, &peBpm)) {
      infoRow(Field::Tempo).value->setText(QString::fromStdString(
          akseq::loc::tr("transport.bpm", {{"value", QString::number(peBpm, 'f', 2).toStdString()}})));
    }
    // No `pe` row exists in the driver catalogue yet, so the labels are stated here rather than read from
    // a row that is not there; the AKAO version name is the catalogue's own.
    infoRow(Field::Driver).value->setText(QStringLiteral("Parasite Eve"));
    infoRow(Field::Akao).value->setText(QString::fromStdString(
        std::string(akseq::config::akaoVersionName(akseq::config::AkaoVersion::V2))));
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
