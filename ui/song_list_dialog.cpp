#include "song_list_dialog.h"
#include "dialog_chrome.h"
#include "driver_picker.h"  // driverPickerLabel / outputWritersInCatalogueOrder: one label, one order
#include "io_dialogs.h"  // pathText/pathUtf8: the lossless path<->text conversion the folder list needs
#include "it_preview.h"  // describeItModuleFile: a `.it` row's own name, tracks and tempo (docs/148)

#include "akseq/archive/archive_reader.h"
#include "akseq/chip/spu_reverb.h"
#include "akseq/codec/akao/akao_ff8_import.h"  // looksLikeFf8Image: the file's own output target
#include "akseq/codec/akao/akao_pe_import.h"  // Parasite Eve (AKAO VERSION_2), docs/235
#include "akseq/codec/akao/akao_ff9_import.h"  // looksLikeFf9Image
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/psx/sntp_import.h"      // the TOSE SNTp PSX sets and their game ids
#include "akseq/codec/smd/smd_import.h"  // the Xenogears SMD/WDS input driver
#include "akseq/codec/nds/nds_import.h"  // looksLikeNdsImage / importNds: the Nintendo DS 2SF family
#include "akseq/codec/nes/nes_rom.h"  // probeNesRom / nesGameId: a folder row whose file is a cartridge
#include "akseq/codec/psx/sony_seq_import.h"  // the Sony SEQ+VAB PSX sets and their game ids
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"     // probeSd2Spc / probeFf5Spc: a folder .spc row's own game
#include "akseq/codec/snes/ff6_spc_encode.h"   // probeFf6SpcAram: FF6/CT snapshots
#include "akseq/codec/snes/ninspc_spc.h"       // probeNinSpcSpc: N-SPC folder rows
#include "akseq/codec/snes/reverb_to_echo.h"   // snesHouseEchoFor: the ECHO row's measured per-driver values
#include "akseq/codec/snes/suzuki_spc.h"       // probeSuzukiSpc: SD3/SMRPG folder rows
#include "akseq/codec/snes/lufia_spc.h"        // probeLufiaSpc: Lufia 1/2 folder rows
#include "akseq/codec/snes/konami_spc.h"       // probeKonamiSnesSpc: Konami V1-V6 folder rows (docs/252)
#include "akseq/codec/snes/mmx2_spc.h"         // probeMmx2Spc: Mega Man X2 folder rows (docs/237)
#include "akseq/codec/snes/snesmod_spc.h"     // probeSnesModSpc: SNESMOD Impulse Tracker SPC rows (docs/254)
#include "akseq/config/driver.h"
#include "akseq/driver/driver_repository.h"
#include "akseq/driver/registry.h"  // outputDrivers(): the writer list is the plugin registry's, not a literal
#include "akseq/edit/song_edit.h"  // findTempo: the tempo an unselected file would open at
#include "akseq/loc/loc.h"
#include "akseq/psf/psf_file.h"  // loadChain / flatten / parseTagSeconds: the same read openSong does

#include "song_list_filter.h"
#include "song_list_tabs.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>  // std::transform, std::tolower: the `.nes` extension compare is case-insensitive
#include <cctype>
#include <fstream>  // the iNES probe of a folder row whose file is a cartridge
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::ui {

namespace {

// A duration as m:ss — the transport's own shape (the same formatter `SongPanel` and the ribbon readout
// use), so the dialog cannot show a length that disagrees with the song it opens.
QString formatTime(double seconds) {
  const long long total = static_cast<long long>(seconds <= 0.0 ? 0.0 : seconds + 0.5);
  return QStringLiteral("%1:%2").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
}

// One INFO ROW: a caption and its value, the readout shape every pane here uses. Both labels are
// returned because a row can be hidden for the mode that has nothing to say (a ROM song has no folder,
// a folder file has no ROM offset).
std::pair<QLabel*, QLabel*> addInfoDetailRow(QVBoxLayout* column, std::string_view captionKey) {
  auto* row = new QWidget();
  row->setObjectName(QStringLiteral("songListDetailRow"));
  auto* rowLayout = new QHBoxLayout(row);
  rowLayout->setContentsMargins(0, 1, 0, 1);
  rowLayout->setSpacing(6);

  auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(captionKey)), row);
  caption->setObjectName(QStringLiteral("songListCaption"));
  caption->setFixedWidth(110);
  rowLayout->addWidget(caption);

  auto* value = new QLabel(row);
  value->setObjectName(QStringLiteral("songListValue"));
  value->setTextInteractionFlags(Qt::TextSelectableByMouse);
  rowLayout->addWidget(value, 1, Qt::AlignRight);

  column->addWidget(row);
  return {caption, value};
}

std::pair<QLabel*, QLabel*> addInfoTile(QHBoxLayout* rowLayout, std::string_view captionKey, const char* tileName) {
  auto* tile = new QFrame();
  tile->setObjectName(QString::fromLatin1(tileName));
  auto* tileLayout = new QVBoxLayout(tile);
  tileLayout->setContentsMargins(8, 4, 8, 4);
  tileLayout->setSpacing(1);

  auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(captionKey)), tile);
  caption->setObjectName(QStringLiteral("songListTileCaption"));
  tileLayout->addWidget(caption);

  auto* value = new QLabel(tile);
  value->setObjectName(QStringLiteral("songListTileValue"));
  value->setTextInteractionFlags(Qt::TextSelectableByMouse);
  tileLayout->addWidget(value);

  rowLayout->addWidget(tile, 1);
  return {caption, value};
}

}  // namespace

// ===============================================================================================

SongListDialog::SongListDialog(const Theme& theme, Mode mode, QWidget* parent)
    : QDialog(parent), theme_(theme), mode_(mode) {
  setWindowTitle(QString::fromStdString(akseq::loc::tr("songlist.title")));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  resize(920, 560);
  setMinimumSize(780, 480);

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  // Top Header Strip (matching InstrumentMappingDialog)
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("songlist.title")), headerFrame);
  prompt->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(prompt);
  titleRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  titleRow->addWidget(closeBtn);

  headerLayout->addLayout(titleRow);

  auto* subprompt =
      new QLabel(QString::fromStdString(akseq::loc::tr("songlist.hint")), headerFrame);
  subprompt->setObjectName(QStringLiteral("openCardDesc"));
  subprompt->setWordWrap(true);
  headerLayout->addWidget(subprompt);

  column->addWidget(headerFrame);

  auto* row = new QHBoxLayout();
  row->setSpacing(14);

  // ---- the list: one row per song, in the order the source gave -------------------------
  list_ = new QListWidget(this);
  list_->setObjectName(QStringLiteral("songListDialogList"));
  list_->setUniformItemSizes(true);
  list_->setFixedWidth(340);
  // THE SONG FILTER above it (song_list_filter.h): narrowing by the row's own text, with the original
  // row indexes intact - hiding, not removing - so selectedRow() and the preview buttons below keep
  // meaning what they meant.
  auto* listColumn = new QVBoxLayout();
  listColumn->setContentsMargins(0, 0, 0, 0);
  listColumn->setSpacing(6);
  // THE TAB STRIP ABOVE THE LIST (song_list_tabs.h, docs/124 D1): hidden until setCatalogSongs() gives
  // this dialog a ROM/ISO collection. The folder list has no sound-effect source and keeps one list, so
  // a folder dialog never shows it.
  tabBar_ = makeSongListTabBar(this);
  tabBar_->setFixedWidth(340);
  listColumn->addWidget(tabBar_);
  // THE ACTIVE TAB'S COUNT, in the same quiet monospace line the pane's count uses.
  countLabel_ = new QLabel(this);
  countLabel_->setObjectName(QStringLiteral("songListHeroSub"));
  countLabel_->setVisible(false);
  listColumn->addWidget(countLabel_);
  filterBar_ = new QWidget(this);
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
  listColumn->addWidget(filterBar_);
  connect(sortCombo_, QOverload<int>::of(&QComboBox::activated), this,
          &SongListDialog::onSortActivated);
  listColumn->addWidget(list_);
  // THE EMPTY SOUND-EFFECT TAB'S SENTENCE (docs/124 §124.1): it replaces the list when the active tab
  // has no rows, because a bare empty list beside blank detail fields reads as a broken list.
  emptyLabel_ = new QLabel(songListEmptyTabMessage(), this);
  emptyLabel_->setObjectName(QStringLiteral("songListEmpty"));
  emptyLabel_->setWordWrap(true);
  emptyLabel_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
  emptyLabel_->setVisible(false);
  listColumn->addWidget(emptyLabel_, 1);
  row->addLayout(listColumn);
  connect(tabBar_, &QTabBar::currentChanged, this, &SongListDialog::onTabChanged);

  // ---- the right column: split in half (top = info, bottom = output driver) -------------
  auto* rightCol = new QVBoxLayout();
  rightCol->setContentsMargins(0, 0, 0, 0);
  rightCol->setSpacing(8);

  // Top half: what's there now
  auto* infoPane = new QFrame(this);
  infoPane->setObjectName(QStringLiteral("songListInfo"));
  auto* infoColumn = new QVBoxLayout(infoPane);
  infoColumn->setContentsMargins(14, 10, 14, 8);
  infoColumn->setSpacing(4);
  buildInfoColumn(infoColumn);
  infoColumn->addStretch(1);
  rightCol->addWidget(infoPane, 1);

  // Bottom half: new section asking what the output driver should be
  auto* outputPane = new QFrame(this);
  outputPane->setObjectName(QStringLiteral("songListOutputDriverPane"));
  auto* outputColumn = new QVBoxLayout(outputPane);
  outputColumn->setContentsMargins(14, 10, 14, 8);
  outputColumn->setSpacing(4);
  buildOutputDriverSection(outputColumn);
  outputColumn->addStretch(1);
  rightCol->addWidget(outputPane, 1);

  row->addLayout(rightCol, 1);

  column->addLayout(row, 1);

  // ---- the buttons ----------------------------------------------------------------------
  auto* buttons = new QHBoxLayout();
  buttons->setContentsMargins(0, 0, 0, 0);

  playPreviewBtn_ = new TransportButton(TransportIcon::Play, theme_, this);
  playPreviewBtn_->setFixedSize(30, 30);
  playPreviewBtn_->setBaseColor(theme_.transportPlay, theme_.transportPlayHover);
  playPreviewBtn_->setActiveColor(theme_.transportPlay, theme_.transportPlayHover);
  playPreviewBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("transport.play.hint")));
  playPreviewBtn_->setCursor(Qt::PointingHandCursor);
  connect(playPreviewBtn_, &QToolButton::clicked, this, [this]() {
    const int row = songListCurrentLogicalRow(list_);
    if (row >= 0) emit previewPlayRequested(row);
  });
  buttons->addWidget(playPreviewBtn_);

  stopPreviewBtn_ = new TransportButton(TransportIcon::Stop, theme_, this);
  stopPreviewBtn_->setFixedSize(30, 30);
  stopPreviewBtn_->setBaseColor(theme_.transportStop, theme_.transportStopHover);
  stopPreviewBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("transport.stop.hint")));
  stopPreviewBtn_->setCursor(Qt::PointingHandCursor);
  stopPreviewBtn_->setEnabled(false);
  connect(stopPreviewBtn_, &QToolButton::clicked, this, &SongListDialog::previewStopRequested);
  buttons->addWidget(stopPreviewBtn_);

  buttons->addStretch(1);

  // THE PREVIEW TOGGLE SITS LEFT OF CANCEL, WITH THE DIALOG'S OWN ACTIONS (the user, 2026-11-21), not in the
  // list column: it is a setting for the list, and the footer is where this dialog's verbs live. On by
  // default; the Preview button still plays the row regardless, and the black plate is styled away.
  autoPreviewBox_ = new QCheckBox(QString::fromStdString(akseq::loc::tr("songlist.autoPreview")), this);
  autoPreviewBox_->setObjectName(QStringLiteral("songListAutoPreview"));
  autoPreviewBox_->setChecked(autoPreview_);
  autoPreviewBox_->setToolTip(QString::fromStdString(akseq::loc::tr("songlist.autoPreview.hint")));
  autoPreviewBox_->setCursor(Qt::PointingHandCursor);
  connect(autoPreviewBox_, &QCheckBox::toggled, this, [this](bool on) { autoPreview_ = on; });
  buttons->addWidget(autoPreviewBox_);
  buttons->addSpacing(8);

  auto* cancel = new QPushButton(QString::fromStdString(akseq::loc::tr("dialog.cancel")), this);
  connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
  buttons->addWidget(cancel);
  // THE "OPEN GROUP" VERB (2026-12-06, the user's "allow a new button called 'Open Group'"). It sits beside
  // Open because it is Open's sibling for a source whose composer split one song into channel documents
  // (Mega Man 9/10's `_S1/_S2/_TR/_NO`): the same highlighted row, opened as its whole group. Hidden until the
  // shell's query says the row belongs to one, so no other source ever sees it. Its accept carries the intent
  // (`groupOpenRequested()`) back to the shell, which owns the load.
  groupOpenButton_ = new QPushButton(QString::fromStdString(akseq::loc::tr("songlist.group.open")), this);
  groupOpenButton_->setObjectName(QStringLiteral("songListGroupOpen"));
  groupOpenButton_->setCursor(Qt::PointingHandCursor);
  groupOpenButton_->setVisible(false);
  connect(groupOpenButton_, &QPushButton::clicked, this, [this]() {
    groupOpenRequested_ = true;
    accept();
  });
  buttons->addWidget(groupOpenButton_);
  auto* acceptButton = new QPushButton(QString::fromStdString(akseq::loc::tr("action.open")), this);
  acceptButton->setObjectName(QStringLiteral("primaryButton"));
  acceptButton->setDefault(true);
  connect(acceptButton, &QPushButton::clicked, this, &QDialog::accept);
  buttons->addWidget(acceptButton);
  column->addLayout(buttons);

  connect(list_, &QListWidget::currentRowChanged, this, [this](int visualRow) {
    onRowChanged(songListLogicalRow(list_, visualRow));
  });
  // THE HIGHLIGHT IS THE PREVIEW, the sidebar pane's rule (the user, 2026-11-21: "the song play when
  // scrolling up and down the song list"). The keyboard only ever changes the row, with no mouse button down;
  // a mouse press also changes the row, and `itemClicked` owns that case so a click still previews once. The
  // focus test keeps a list rebuild or a filter reselect from sounding a song by itself.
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
  connect(list_, &QListWidget::itemActivated, this, [this](QListWidgetItem*) { accept(); });

  parseTimer_ = new QTimer(this);
  parseTimer_->setSingleShot(true);
  parseTimer_->setInterval(250);
  connect(parseTimer_, &QTimer::timeout, this, &SongListDialog::parseSelectedFile);

  setStyleSheet(
      theme_.dialogStyleSheet() +
      QStringLiteral(
          "QLabel#songListCaption { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; text-transform: uppercase; background: transparent; }"
          "QLabel#songListValue { color: %2; font-size: " AKSEQ_QSS_PX_12 "; font-family: monospace; font-weight: 600; background: transparent; }"
          "QLabel#songListHeroTitle { color: %2; font-size: " AKSEQ_QSS_PX_16 "; font-weight: bold; background: transparent; }"
          "QLabel#songListHeroSub { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-family: monospace; background: transparent; }"
          "QLabel#songListTileCaption { color: %1; font-size: " AKSEQ_QSS_PX_10 "; font-weight: bold; text-transform: uppercase; background: transparent; }"
          "QLabel#songListTileValue { color: %2; font-size: " AKSEQ_QSS_PX_15 "; font-weight: bold; font-family: monospace; background: transparent; }"
          "QFrame#songListInfo { background: %3; border: 1px solid %4; border-radius: 5px; }"
          "QFrame#songListOutputDriverPane { background: %3; border: 1px solid %4; border-radius: 5px; }"
          "QFrame#songListHero { background: transparent; border: none; padding: 2px 0px; }"
          "QFrame#songListTileContainer { background: transparent; border: none; }"
          "QFrame[objectName^=\"songListTile_\"] { background: transparent; border: 1px solid %4; border-radius: 5px; }"
          "QFrame#songListDetails { background: transparent; border: none; padding: 2px 0px; }"
          "QWidget#songListDetailRow { background: transparent; }")
          .arg(theme_.textDim.name(),      // %1
               theme_.textPrimary.name(),  // %2
               theme_.panelAltBg.name(),   // %3
               theme_.border.name())       // %4
      // THE EMPTY-TAB SENTENCE (docs/124 §124.1): a quiet line where the list would be.
      + QStringLiteral(
            "QLabel#songListEmpty { color: %1; font-size: " AKSEQ_QSS_PX_12
            "; padding: 8px 2px; background: transparent; }")
            .arg(theme_.textDim.name()));
  // The tab strip is themed by its OWN stylesheet (song_list_tabs.h): the pane's root stylesheet is a
  // different one, so a selector here would be the wrong fix.
  applySongListTabsTheme(tabBar_, theme_);
  applySongListSortTheme(sortCombo_, theme_);

  // THE SELF-PHOTOGRAPH HOOK, the AKSEQ_MAP_POPUP_SHOT idiom: with AKSEQ_SONGLIST_SHOT set, the
  // filter box is typed the variable's value once the event loop runs (the caller fills the list
  // before showing the dialog, so the rows exist); with AKSEQ_SONGLIST_SHOT_PATH also set, the
  // dialog is then grabbed and saved there. Both inert unless the variables are set.
  if (qEnvironmentVariableIsSet("AKSEQ_SONGLIST_SHOT")) {
    const QString needle = qEnvironmentVariable("AKSEQ_SONGLIST_SHOT");
    const QString shotPath = qEnvironmentVariable("AKSEQ_SONGLIST_SHOT_PATH");
    QTimer::singleShot(400, this, [this, needle]() { filter_->setText(needle); });
    if (!shotPath.isEmpty()) {
      QTimer::singleShot(700, this, [this, shotPath]() {
        grab().save(shotPath);
        std::fprintf(stderr, "song list self-shot -> %s\n", shotPath.toUtf8().constData());
        std::fflush(stderr);
      });
    }
  }
}

void SongListDialog::buildInfoColumn(QVBoxLayout* column) {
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
  titleCap->setVisible(false);  // Title is prominent header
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

  // Local Sound Library / Cache badge and clear action
  auto* cacheRow = new QHBoxLayout();
  cacheRow->setContentsMargins(0, 4, 0, 0);
  cacheRow->setSpacing(6);

  cacheBadge_ = new QLabel(heroCard);
  cacheBadge_->setObjectName(QStringLiteral("songListCacheBadge"));
  cacheBadge_->setStyleSheet(
      QStringLiteral("font-size: 11px; font-weight: bold; padding: 2px 6px; border-radius: 5px;"));
  cacheBadge_->setVisible(false);
  cacheRow->addWidget(cacheBadge_);

  clearCacheBtn_ = new QPushButton(QStringLiteral("Clear Cache"), heroCard);
  clearCacheBtn_->setObjectName(QStringLiteral("songListClearCacheBtn"));
  clearCacheBtn_->setStyleSheet(
      QStringLiteral("font-size: 11px; padding: 2px 8px; border-radius: 5px;"));
  clearCacheBtn_->setVisible(false);
  connect(clearCacheBtn_, &QPushButton::clicked, this, &SongListDialog::onClearCacheClicked);
  cacheRow->addWidget(clearCacheBtn_);
  cacheRow->addStretch(1);

  heroLayout->addLayout(cacheRow);

  column->addWidget(heroCard);

  // 2. Mini KPI Stat Tiles (Length, Tempo, Tracks, Channels)
  auto* tileContainer = new QFrame(this);
  tileContainer->setObjectName(QStringLiteral("songListTileContainer"));
  auto* tileRow = new QHBoxLayout(tileContainer);
  tileRow->setContentsMargins(0, 0, 0, 0);
  tileRow->setSpacing(8);

  const auto length = addInfoTile(tileRow, "songlist.length", "songListTile_length");
  infoRow(Field::Length) = {length.first, length.second};
  const auto tempo = addInfoTile(tileRow, "songlist.tempo", "songListTile_tempo");
  infoRow(Field::Tempo) = {tempo.first, tempo.second};
  const auto tracks = addInfoTile(tileRow, "driver.score.tracks", "songListTile_tracks");
  infoRow(Field::Tracks) = {tracks.first, tracks.second};
  const auto channels = addInfoTile(tileRow, "driver.score.channels", "songListTile_channels");
  infoRow(Field::Channels) = {channels.first, channels.second};

  column->addWidget(tileContainer);

  // 3. Details Card (Driver, Akao, Folder, Offset, Bytes)
  auto* detailsCard = new QFrame(this);
  detailsCard->setObjectName(QStringLiteral("songListDetails"));
  auto* detailsLayout = new QVBoxLayout(detailsCard);
  detailsLayout->setContentsMargins(4, 2, 4, 2);
  detailsLayout->setSpacing(3);

  const auto driver = addInfoDetailRow(detailsLayout, "driver.label");
  infoRow(Field::Driver) = {driver.first, driver.second};
  const auto akao = addInfoDetailRow(detailsLayout, "songlist.akao");
  infoRow(Field::Akao) = {akao.first, akao.second};
  const auto folder = addInfoDetailRow(detailsLayout, "songlist.folder");
  infoRow(Field::Folder) = {folder.first, folder.second};
  const auto offset = addInfoDetailRow(detailsLayout, "songlist.offset");
  infoRow(Field::Offset) = {offset.first, offset.second};
  const auto bytes = addInfoDetailRow(detailsLayout, "songlist.bytes");
  infoRow(Field::Bytes) = {bytes.first, bytes.second};
  const auto reverb = addInfoDetailRow(detailsLayout, "map.reverb");
  infoRow(Field::Reverb) = {reverb.first, reverb.second};

  column->addWidget(detailsCard);
}

void SongListDialog::setRowVisible(Field field, bool visible) {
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

void SongListDialog::enterLegacyMode(Mode mode) {
  mode_ = mode;
  // THE PRE-CATALOGUE SHAPE, kept exactly (docs/124 D1): one list, no tab strip, no count line. The
  // shell's call sites are migrated to setCatalogSongs() separately, so these setters must not start
  // showing tabs or a second list in the meantime.
  hasCatalog_ = false;
  catalog_ = {};
  musicSubtitles_.clear();
  folderSourceDisplay_.clear();
  folderAlbumTitle_.clear();
  activeKind_ = akseq::collection::SongKind::Music;
  tabRow_.fill(-1);
  if (tabBar_ != nullptr) tabBar_->setVisible(false);
  if (countLabel_ != nullptr) countLabel_->setVisible(false);
  if (emptyLabel_ != nullptr) emptyLabel_->setVisible(false);
  if (filterBar_ != nullptr) filterBar_->setVisible(true);
  if (filter_ != nullptr) filter_->setVisible(true);
  list_->setVisible(true);
}

void SongListDialog::setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow,
                                    const QString& sourceDisplay, const QString& albumTitle) {
  enterLegacyMode(Mode::Folder);
  folderPaths_ = paths;
  folderSourceDisplay_ = sourceDisplay;
  folderAlbumTitle_ = albumTitle;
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
    auto* item = new QListWidgetItem(nameLabel, list_);
    item->setToolTip(filename);
    setSongListItemSortData(item, static_cast<int>(i), nameLabel, nameSortKey, filename, filename,
                            false);
  }
  applySongListSort(list_, sortState_);
  // FOLDER MODE hides what a file on disk has no answer for, and shows what a ROM song has none for.
  setRowVisible(Field::Game, false);
  setRowVisible(Field::Channels, false);
  setRowVisible(Field::Offset, false);
  setRowVisible(Field::Bytes, false);
  setRowVisible(Field::Folder, true);
  setRowVisible(Field::Length, true);
  setRowVisible(Field::Tempo, true);
  setRowVisible(Field::Reverb, true);
  const int row =
      (currentRow >= 0 && currentRow < list_->count()) ? currentRow : (list_->count() > 0 ? 0 : -1);
  // CLEAR BEFORE the selection, not after: `setCurrentRow` fires `onRowChanged`, which fills the path's
  // own facts and starts the parse debounce. Clearing afterwards would wipe them and re-show the hint —
  // the dialog would open with a selected row and an empty column.
  clearInfo();
  list_->blockSignals(false);
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) {
    list_->setCurrentRow(visualRow);
  } else {
    onRowChanged(-1);
  }
  // A REFILL KEEPS THE FILTER HONEST: the box still holds its text, and new rows are visible by
  // default, so the filter is reapplied rather than silently dropped.
  applySongListFilter(list_, filter_ != nullptr ? filter_->text() : QString());
}

void SongListDialog::setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                                 const akseq::codec::snes::SnesRomInfo& rom,
                                 const std::string& driverId, int currentRow) {
  enterLegacyMode(Mode::Rom);
  romSongs_ = songs;
  rom_ = rom;
  romDriverId_ = driverId;
  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < songs.size(); ++i) {
    const auto& song = songs[i];
    const QString title = QString::fromStdString(song.title);
    const QString label = QStringLiteral("%1: %2").arg(song.index, 2, 10, QChar('0')).arg(title);
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, song.index);
    setSongListItemSortData(item, static_cast<int>(i), label, title, title, title, false);
  }
  applySongListSort(list_, sortState_);
  // ROM MODE hides what a song inside a ROM has no answer for: a folder path, a tag length and a tempo
  // are facts of a file on disk.
  setRowVisible(Field::Folder, false);
  setRowVisible(Field::Length, false);
  setRowVisible(Field::Tempo, false);
  setRowVisible(Field::Game, true);
  setRowVisible(Field::Channels, true);
  setRowVisible(Field::Offset, true);
  setRowVisible(Field::Bytes, true);
  setRowVisible(Field::Reverb, true);
  const int row =
      (currentRow >= 0 && currentRow < list_->count()) ? currentRow : (list_->count() > 0 ? 0 : -1);
  // CLEAR BEFORE the selection — the same order the folder setter uses (see the comment there).
  clearInfo();
  list_->blockSignals(false);
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) {
    list_->setCurrentRow(visualRow);
  } else {
    onRowChanged(-1);
  }
  applySongListFilter(list_, filter_ != nullptr ? filter_->text() : QString());
}

int SongListDialog::selectedRow() const { return songListCurrentLogicalRow(list_); }

QString SongListDialog::gameLabelForCheck() const {
  const InfoRow& row = rows_[static_cast<std::size_t>(Field::Game)];
  return row.value == nullptr ? QString() : row.value->text();
}

QString SongListDialog::driverInfoToolTipForCheck() const {
  return driverInfo_ == nullptr ? QString() : driverInfo_->toolTip();
}

void SongListDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

void SongListDialog::setNesSongs(const std::vector<std::string>& titles, const std::string& driverId,
                                 int currentRow) {
  enterLegacyMode(Mode::Nes);
  nesTitles_ = titles;
  nesDriverId_ = driverId;
  list_->blockSignals(true);
  list_->clear();
  for (std::size_t i = 0; i < titles.size(); ++i) {
    // A row the research table does not reach says so: an unnamed row is honest, an invented title is
    // not (docs/41 — the ROM stores no names, so every title here is an assignment). The word is the
    // catalog's, like the same state in the sidebar pane.
    const QString title = titles[i].empty()
                              ? QString::fromStdString(akseq::loc::tr("songlist.unnamed"))
                              : QString::fromStdString(titles[i]);
    const QString label = QStringLiteral("%1: %2").arg(static_cast<int>(i), 2, 10, QChar('0')).arg(title);
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, static_cast<int>(i));
    setSongListItemSortData(item, static_cast<int>(i), label, title, title, title, false);
  }
  applySongListSort(list_, sortState_);
  // A song inside a card has no folder, no tag length, no tempo in BPM and no file offset: the rows
  // that answer those are hidden rather than left blank.
  setRowVisible(Field::Folder, false);
  setRowVisible(Field::Length, false);
  setRowVisible(Field::Tempo, false);
  setRowVisible(Field::Offset, false);
  setRowVisible(Field::Bytes, false);
  setRowVisible(Field::Game, true);
  setRowVisible(Field::Channels, true);
  setRowVisible(Field::Reverb, true);
  const int row =
      (currentRow >= 0 && currentRow < list_->count()) ? currentRow : (list_->count() > 0 ? 0 : -1);
  // CLEAR BEFORE the selection — the same order the other two setters use.
  clearInfo();
  list_->blockSignals(false);
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) {
    list_->setCurrentRow(visualRow);
  } else {
    onRowChanged(-1);
  }
  applySongListFilter(list_, filter_ != nullptr ? filter_->text() : QString());
}

// ===============================================================================================
// THE TWO-TAB CATALOGUE (docs/124 D1/D2)
// ===============================================================================================

void SongListDialog::setCatalogSongs(akseq::collection::SongCatalog catalog, Mode mode,
                                     const akseq::codec::snes::SnesRomInfo& rom,
                                     const std::string& driverId, int currentMusicRow,
                                     int currentSfxRow, const std::vector<std::string>& musicSubtitles,
                                     const std::filesystem::path& catalogSourcePath) {
  mode_ = mode;
  hasCatalog_ = true;
  catalog_ = std::move(catalog);
  catalogSourcePath_ = catalogSourcePath;
  // THE ROWS' SECONDARY TEXT travels with the rows it describes; every caller but the N64 ROM route passes
  // nothing and the FILE row stays empty exactly as before.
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

  tabRow_[kSongListTabMusic] = currentMusicRow;
  tabRow_[kSongListTabSoundEffect] = currentSfxRow;

  // WHICH TAB A FRESHLY BUILT DIALOG OPENS ON: Music, unless the source has no music at all - then the
  // tab that has rows is the honest landing place rather than an empty list the user must tab past.
  activeKind_ = (catalog_.music.empty() && !catalog_.soundEffects.empty())
                    ? akseq::collection::SongKind::SoundEffect
                    : akseq::collection::SongKind::Music;
  // A CHECK-ONLY SEAM (song_list_tabs.h): a screenshot run can name the tab it wants to photograph.
  if (akseq::collection::SongKind forced; songListTabOverrideForCheck(forced)) activeKind_ = forced;
  syncCatalogChrome();
  rebuildCatalogTab();
}

void SongListDialog::onTabChanged(int index) {
  if (!hasCatalog_) return;
  const akseq::collection::SongKind kind = songListTabKind(index);
  if (kind == activeKind_) return;
  activeKind_ = kind;
  // Each tab's selection is already remembered (onRowChanged stores it), so the rebuild restores it.
  syncCatalogChrome();
  rebuildCatalogTab();
}

void SongListDialog::onSortActivated(int index) {
  sortState_.activateOption(index);
  syncSongListSortCombo(sortCombo_, sortState_);
  applySongListSort(list_, sortState_);
  if (filter_ != nullptr) applySongListFilter(list_, filter_->text());
}

void SongListDialog::syncCatalogChrome() {
  const std::size_t tab = static_cast<std::size_t>(songListTabIndex(activeKind_));
  const auto& rows = catalog_.rows(activeKind_);
  const bool tabbed =
      hasCatalog_ &&
      (mode_ == Mode::Rom || mode_ == Mode::Nes || mode_ == Mode::Iso || mode_ == Mode::N64);
  if (tabBar_ != nullptr) {
    const QSignalBlocker blocker(tabBar_);
    tabBar_->setCurrentIndex(static_cast<int>(tab));
    tabBar_->setVisible(tabbed);
  }
  if (countLabel_ != nullptr) {
    countLabel_->setText(songListCountText(activeKind_, rows.size()));
    countLabel_->setVisible(tabbed);
  }
  // THE EMPTY-TAB STATE: a sound-effect tab with no rows says so in words, replacing the list, instead
  // of leaving an empty list beside blank detail fields. The filter goes with an empty tab.
  const bool empty = rows.empty();
  const bool emptySoundEffect =
      empty && activeKind_ == akseq::collection::SongKind::SoundEffect;
  if (emptyLabel_ != nullptr) emptyLabel_->setVisible(emptySoundEffect);
  if (list_ != nullptr) list_->setVisible(!emptySoundEffect);
  if (filterBar_ != nullptr) filterBar_->setVisible(!empty);
  if (filter_ != nullptr) filter_->setVisible(!empty);
  if (empty) hideCatalogFields();
}

void SongListDialog::rebuildCatalogTab() {
  const std::size_t tab = static_cast<std::size_t>(songListTabIndex(activeKind_));
  const auto& rows = catalog_.rows(activeKind_);
  list_->blockSignals(true);
  list_->clear();
  for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
    const akseq::collection::CatalogSong& song = rows[rowIndex];
    // The LIST SHOWS THE TITLE the catalogue supplies; `sourceIndex` is the family's handle and is
    // never displayed (song_catalog.h). The address goes in the tooltip - the info column already shows
    // the selected row's numbers - and each answer appears only when the catalogue has it. The byte count
    // is a catalog sentence with the number as a placeholder, so Japanese can order the unit its own way.
    const QString nameLabel = QString::fromStdString(song.title);
    const bool hasSubtitle = activeKind_ == akseq::collection::SongKind::Music &&
                             rowIndex < musicSubtitles_.size() &&
                             !musicSubtitles_[rowIndex].empty();
    const QString filenameLabel =
        hasSubtitle ? QString::fromStdString(musicSubtitles_[rowIndex]) : nameLabel;
    auto* item = new QListWidgetItem(nameLabel, list_);
    setSongListItemSortData(item, static_cast<int>(rowIndex), nameLabel, nameLabel, filenameLabel,
                            filenameLabel, false);
    QString tip = song.address != 0 ? QStringLiteral("0x%1").arg(song.address, 0, 16) : QString();
    // THE ROW'S SECONDARY TEXT (the sequence's own name/id under a companion-rip song title): tooltip here,
    // info column beside it, list stays a list of names.
    if (hasSubtitle) {
      if (!tip.isEmpty()) tip += QStringLiteral("  ");
      tip += QString::fromStdString(musicSubtitles_[rowIndex]);
    }
    if (song.length != 0) {
      if (!tip.isEmpty()) tip += QStringLiteral("  ");
      tip += QString::fromStdString(akseq::loc::tr(
          "songlist.tip.bytes", {{"bytes", std::to_string(song.length)}}));
    }
    if (!tip.isEmpty()) item->setToolTip(tip);
  }
  applySongListSort(list_, sortState_);
  int row = tabRow_[tab];
  if (row < 0 || row >= static_cast<int>(rows.size())) row = rows.empty() ? -1 : 0;
  const int visualRow = songListVisualRowForLogical(list_, row);
  if (visualRow >= 0) list_->setCurrentRow(visualRow);
  list_->blockSignals(false);
  tabRow_[tab] = row;

  // CLEAR BEFORE the selection (the order the legacy setters document): the row update follows through
  // the same slot a click runs, so an empty tab ends with no stale values and the preview button state
  // matches a selection a user could make. -1 goes through the slot too, so an empty tab disables Preview.
  clearInfo();
  onRowChanged(row);
  // A TAB SWITCH KEEPS THE FILTER HONEST: the same needle applies to the new tab's rows, which are
  // hidden, never renumbered (song_list_filter.h).
  if (filter_ != nullptr && !rows.empty()) applySongListFilter(list_, filter_->text());
}

void SongListDialog::updateCatalogInfoRow(int row) {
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
  // THE FILE ROW IS THE SECONDARY TEXT (a catalogue row has no file behind it): the N64 ROM route fills it with
  // the sequence blob's own name/id under the rip's song title; every other catalogue leaves it empty.
  const bool musicRow = activeKind_ == akseq::collection::SongKind::Music;
  infoRow(Field::File).value->setText(
      musicRow && row < static_cast<int>(musicSubtitles_.size())
          ? QString::fromStdString(musicSubtitles_[static_cast<std::size_t>(row)])
          : QString());
  // GAME: the catalogue's own source name (an ISO's "Final Fantasy VII disc 1") wins; the ROM probe's
  // title is the fallback, and an unidentified source stays empty rather than guessing.
  infoRow(Field::Game).value->setText(
      !catalog_.sourceName.empty() ? QString::fromStdString(catalog_.sourceName)
                                   : QString::fromStdString(rom_.title));

  // THE DRIVER AND THE HARDWARE from the registry the import itself uses (the reason `setRomSongs`
  // takes a driver id): the column cannot promise a driver the load will not pick. A row with its own source
  // driver (a mixed catalogue's SFC/SNES rows) states that source, not the catalogue's family.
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
    // THE TILE'S WORD FOLLOWS THE DRIVER'S CHANNEL MODEL (config/driver.h): the N64 and Impulse Tracker rows
    // mix in software and feed one stereo pair, so "HARDWARE CHANNELS 16" would repeat the user's 2026-11-12
    // complaint in a second surface. The console rows keep the hardware-voice caption.
    infoRow(Field::Channels).caption->setText(QString::fromStdString(akseq::loc::tr(
        akseq::config::driverChannelsAreSoftware(*driver) ? "driver.score.channels.software"
                                                          : "driver.score.channels")));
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
    infoRow(Field::Channels).caption->setText(
        QString::fromStdString(akseq::loc::tr("driver.score.channels")));
  }

  // THE ADDRESS ROWS ARE LABELLED BY WHAT THE NUMBER IS (the ROM modes' own rule): a cartridge offset
  // says ROM OFFSET, an ARAM-relative address says ARAM BASE - and a family with no address hides the
  // rows rather than filling them with `0x0` (docs/124 §124.1).
  infoRow(Field::Offset).caption->setText(QString::fromStdString(
      akseq::loc::tr(song.addressIsAram ? "songlist.aramBase" : "songlist.offset")));
  infoRow(Field::Offset)
      .value->setText(hasAddress ? QStringLiteral("0x%1").arg(song.address, 0, 16) : QString());
  infoRow(Field::Bytes).value->setText(hasLength ? QString::number(song.length) : QString());
}

void SongListDialog::applyCatalogFieldVisibility(bool hasRow, bool hasAddress, bool hasLength,
                                                 bool soundEffect) {
  // WHAT A CATALOGUE ROW CAN ANSWER. Music and sound effects both show the driver registry's facts; a
  // sound effect has no file (the catalogue already knows the address) and no tag length/tempo/folder,
  // and a catalogue row has no parsed reverb, so none of those are claimed.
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
  setRowVisible(Field::Reverb, false);
  // ADDRESS AND LENGTH ARE SEPARATE ANSWERS (song_catalog.h's 0/0 contract): the offset row exists only
  // when the family reports an address, the byte row only when it reports a length. Showing "BYTES 0"
  // for a family that simply does not measure the size is the invented-fact defect docs/124 records.
  setRowVisible(Field::Offset, hasRow && hasAddress);
  setRowVisible(Field::Bytes, hasRow && hasLength);
}

void SongListDialog::hideCatalogFields() {
  for (std::size_t i = 0; i < rows_.size(); ++i) {
    setRowVisible(static_cast<Field>(i), false);
  }
}

akseq::collection::CatalogSong const* SongListDialog::selectedSong() const {
  if (!hasCatalog_) return nullptr;
  const auto& rows = catalog_.rows(activeKind_);
  const int row = songListCurrentLogicalRow(list_);
  if (row < 0 || row >= static_cast<int>(rows.size())) return nullptr;
  return &rows[static_cast<std::size_t>(row)];
}

int SongListDialog::musicRow() const {
  if (hasCatalog_) return tabRow_[kSongListTabMusic];
  // The legacy ROM/NES setters are single MUSIC lists; the folder list holds no catalogue row at all.
  return (mode_ == Mode::Rom || mode_ == Mode::Nes) ? selectedRow() : -1;
}

int SongListDialog::soundEffectRow() const {
  return hasCatalog_ ? tabRow_[kSongListTabSoundEffect] : -1;
}

void SongListDialog::setAutoPreviewEnabled(bool enabled) {
  autoPreview_ = enabled;
  if (autoPreviewBox_ != nullptr) {
    const QSignalBlocker blocker(autoPreviewBox_);
    autoPreviewBox_->setChecked(enabled);
  }
}

void SongListDialog::setPreviewStatus(bool playing) {
  if (playPreviewBtn_ != nullptr) {
    playPreviewBtn_->setVisualState(playing ? TransportButton::VisualState::Active
                                           : TransportButton::VisualState::Normal);
  }
  if (stopPreviewBtn_ != nullptr) {
    stopPreviewBtn_->setEnabled(playing);
  }
}

// THE "OPEN GROUP" QUERY (2026-12-06). The shell owns what a channel group IS; the dialog only asks and shows
// its button for a row that has one. Setting the query re-evaluates the row the list is already on, so a dialog
// whose rows were filled before the shell answered cannot keep a stale button.
//
// THE PICKER MUST BE THE SET'S OWN (the user, 2026-12-07: "it's showing for other drivers, and when you click
// it, it opens an unrelated Mega Man song"). Only the GameCube/Wii picker lists the set's own documents, so a
// query installed on any other list is refused HERE as well as in the shell: a folder, ROM, disc or N64 picker
// can never grow the button, whatever the session happens to hold.
void SongListDialog::setGroupQuery(std::function<bool(int row, QString* detail)> query) {
  groupQuery_ = mode_ == Mode::Gc ? std::move(query) : std::function<bool(int, QString*)>{};
  updateGroupButton(selectedRow());
}

void SongListDialog::updateGroupButton(int row) {
  if (groupOpenButton_ == nullptr) return;
  QString detail;
  const bool offered = mode_ == Mode::Gc && row >= 0 && groupQuery_ && groupQuery_(row, &detail);
  if (offered) {
    groupOpenButton_->setToolTip(QString::fromStdString(
        akseq::loc::tr("songlist.group.open.hint", {{"detail", detail.toStdString()}})));
  }
  groupOpenButton_->setVisible(offered);
}

void SongListDialog::onRowChanged(int row) {
  if (playPreviewBtn_ != nullptr) {
    playPreviewBtn_->setEnabled(row >= 0);
  }
  // The group verb follows the highlighted row, so moving off a channel document hides it again.
  updateGroupButton(row);
  if (row < 0) {
    // A cleared catalogued list is the empty-tab state: hide every field rather than leave the last
    // row's captions over blank values.
    if (hasCatalog_) hideCatalogFields();
    clearInfo();
    return;
  }

  if (hasCatalog_) {
    // A CATALOGUE ROW IS DESCRIBED FROM THE CATALOGUE, not from a decode: the row already carries the
    // title, the address and the byte count, and the driver registry supplies the rest.
    tabRow_[static_cast<std::size_t>(songListTabIndex(activeKind_))] = row;
    updateCatalogInfoRow(row);
    // THE SUGGESTED TARGET FOLLOWS THE ROW'S OWN SOURCE through the same registry rule the load applies
    // (docs/86). A mixed catalogue (the CT PSX paired list) states each row's source: its SFC/SNES rows are
    // cartridge songs and must suggest the CT SNES writer, not the disc's PlayStation default (FF9). An
    // unidentified source uses the lowest target, ff7, exactly as the NES rows do.
    const auto& rows = catalog_.rows(activeKind_);
    const std::string rowDriver =
        row < static_cast<int>(rows.size()) ? rows[static_cast<std::size_t>(row)].sourceDriverId
                                            : std::string();
    const std::string driverId = !rowDriver.empty()
                                     ? rowDriver
                                     : (!catalog_.driverId.empty() ? catalog_.driverId : romDriverId_);
    const akseq::driver::OutputDriver* target =
        driverId.empty() ? nullptr : akseq::driver::outputTargetForSource(driverId);
    suggestOutputDriver(target != nullptr ? std::string(target->id()) : std::string("ff7"));
    refreshCacheStatus();
    return;
  }

  if (mode_ == Mode::Nes) {
    refreshCacheStatus();
    // NO 2A03 OUTPUT DRIVER EXISTS YET ("requires more work" in the user's words), so an NES song's
    // default target is the LOWEST one, ff7 — through the same rule the source -> target helper applies
    // in the shell, so the dialog and the load cannot disagree (docs/86).
    suggestOutputDriver("ff7");
    // Everything a NES song can say comes from the research table and the registry: the card holds no
    // titles and no per-song metadata, which is why docs/41 exists at all.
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
      // The hardware designation, untranslated like "SNES AKAO V1": this is the 2A03, and the game's
      // music system rather than an AKAO version. It comes from the registry — the ff1/ff2/ff3 entries
      // carry `AkaoVersion::Nes2A03` — so the NES column and the New Song dialog cannot disagree.
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(driver->akaoVersion))));
      infoRow(Field::Tracks).value->setText(QString::number(driver->budget.maxTracks));
      infoRow(Field::Channels)
          .value->setText(QStringLiteral("%1").arg(driver->budget.channels));
    }
    infoRow(Field::Reverb).caption->setText(QString::fromStdString(akseq::loc::tr("map.reverb")));
    infoRow(Field::Reverb).value->setText(QString::fromStdString(akseq::loc::tr("map.reverb.none")));
    return;
  }

  if (mode_ == Mode::Rom) {
    // THE SONG'S OWN WRITER IS THE DEFAULT TARGET, and this row used to be wrong about it. FF4/FF5/FF6 had
    // no output writer when it was written, so it hard-coded the lowest target (ff7) with a comment that
    // said so; the SPC round then gave those drivers their own writers, and the combo kept suggesting FF7
    // for FF4 music -- the user's "I still opened FF4 music and it default targets to FF7 ... it needs to
    // default target to its own output equivalent". `outputTargetForSource` IS the registry rule the shell
    // applies on load, so the suggestion and the session target cannot disagree. A game with no writer
    // (the NES rows) still resolves to the lowest target, which is what that branch above asks for.
    const std::string romTarget =
        romDriverId_.empty() ? std::string("ff7")
                             : std::string(akseq::driver::outputTargetForSource(romDriverId_)->id());
    suggestOutputDriver(romTarget);
    lastParsedRow_ = row;
    // Everything a ROM song can say is already in the entry the codec read; no parse is needed.
    if (row >= static_cast<int>(romSongs_.size())) return;
    const auto& song = romSongs_[static_cast<std::size_t>(row)];
    infoRow(Field::Title).value->setText(QString::fromStdString(song.title));
    infoRow(Field::File).value->setText(QString());
    infoRow(Field::Game).value->setText(QString::fromStdString(rom_.title));

    // THE ADDRESS ROW IS LABELLED BY WHAT THE NUMBER IS. FF4's and FF6's song catalogs are in the
    // cartridge, so those rows say "ROM OFFSET"; FF5's songs are ARAM state and the ROM holds no song
    // table at all, so its row says "ARAM BASE" and shows the address the song's own eight track pointers
    // are expressed against. Printing a ROM offset for FF5 would be inventing one, and printing 0x0 for
    // every song of two games (which is what the shell used to hand this dialog) read as a fact.
    infoRow(Field::Offset).caption->setText(
        QString::fromStdString(akseq::loc::tr(song.addressIsAram ? "songlist.aramBase" : "songlist.offset")));
    infoRow(Field::Offset).value->setText(QStringLiteral("0x%1").arg(song.romOffset, 0, 16));
    infoRow(Field::Bytes).value->setText(QString::number(song.length));

    // THE DRIVER AND THE HARDWARE, from the registry the import itself uses — the same way
    // `refreshSongPanel` reports them for the loaded song, so the dialog cannot promise a driver the
    // import will not use. THE ID COMES FROM THE ROM THAT WAS OPENED (`setRomSongs`'s `driverId`), not
    // from a literal: this row used to say `driverById("ff4")` and `"SNES AKAO V1"` for every game, which
    // is why an FF5 ROM showed the wrong driver AND the wrong AKAO generation.
    const auto* driver = romDriverId_.empty() ? nullptr : akseq::config::driverById(romDriverId_);
    if (driver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver->title)));
      // The format's own name, from the ONE place that knows it. `AkaoVersion` carries a real generation
      // for every game in the registry (the SNES series and the 2A03 engines have their own enumerators),
      // so this line needs no per-driver string and cannot drift from the codec or the docs.
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(driver->akaoVersion))));
      infoRow(Field::Tracks).value->setText(QString::number(driver->budget.maxTracks));
      infoRow(Field::Channels).value->setText(
          QStringLiteral("%1 %2")
              .arg(driver->budget.channels)
              .arg(QString::fromStdString(akseq::loc::tr(
                  "song.channels.of", {{"count", std::to_string(driver->budget.channels)}}))));
      infoRow(Field::Channels).caption->setText(QString::fromStdString(akseq::loc::tr(
          akseq::config::driverChannelsAreSoftware(*driver) ? "driver.score.channels.software"
                                                            : "driver.score.channels")));
    } else {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr("driver.unknown")));
      infoRow(Field::Akao).value->setText(QString());
      infoRow(Field::Tracks).value->setText(QString());
      infoRow(Field::Channels).value->setText(QString());
      infoRow(Field::Channels).caption->setText(
          QString::fromStdString(akseq::loc::tr("driver.score.channels")));
    }
    // THE ECHO READOUT STAYS ENGLISH BY DECISION, and it is the qualified kind of "English": EDL, EFB and
    // EVOL are the S-DSP's own echo register names (echo delay, echo feedback, echo volume), the same
    // technical identifiers docs/07 section 7.9 keeps untranslated for hex values and opcode names - they
    // have to match the dossier and any bug report verbatim. `songlist.echo` above is the caption and it
    // IS catalogued (ECHO in English, エコー in Japanese).
    infoRow(Field::Reverb).caption->setText(QString::fromStdString(akseq::loc::tr("songlist.echo")));
    // THE VALUES COME FROM THE CODEC'S MEASURED TABLE, NOT A LITERAL. This row used to print
    // "EFB: 48  EVOL: 32" for every game, which matches no driver: the measured house settings are
    // EFB 0x46 (70) on FF4 and 0x64 (100) on FF5/FF6 (reverb_to_echo.h's table, docs/31 §5.2,
    // docs/44 §5.2.1, docs/50 §9.2). EDL is in 16 ms units, so 5 — the value all three games fix —
    // is the 80 ms the old sentence printed.
    const akseq::codec::snes::SnesHouseEcho house = akseq::codec::snes::snesHouseEchoFor(romDriverId_);
    infoRow(Field::Reverb).value->setText(
        house.present ? QStringLiteral("EDL: %1ms  EFB: %2  EVOL: %3")
                            .arg(house.delay * 16)
                            .arg(house.feedback)
                            .arg(house.volume)
                      : QStringLiteral("—"));
    return;
  }

  // FOLDER MODE: the path's own facts answer immediately, the parse follows debounced (see the header).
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
  // A CARTRIDGE ROW'S FACTS COME FROM THE CARTRIDGE, not from the PSF chain the debounced parse below
  // reads: an iNES image has no `_lib` and no tags, so the parse leaves this panel blank and the user
  // sees a row that looks like a dead entry. The probe is the same `probeNesRom` the open route runs,
  // and the registry is the same table the import stamps, so these two lines cannot name a driver the
  // load will not use. An image the build does not recognise keeps the blank state — the open route
  // will say `status.rom.unsupported` when the user actually picks it.
  {
    std::string extension = akseq::ui::pathUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".nes") {
      std::ifstream probeFile(path, std::ios::binary);
      if (probeFile) {
        std::vector<std::uint8_t> probeBytes;
        probeBytes.assign(std::istreambuf_iterator<char>(probeFile),
                          std::istreambuf_iterator<char>());
        const auto probe = akseq::codec::nes::probeNesRom(probeBytes);
        if (probe.game != akseq::codec::nes::NesGame::Unknown) {
          const std::string gameId = akseq::codec::nes::nesGameId(probe.game);
          if (const auto* driver = akseq::config::driverById(gameId); driver != nullptr) {
            const QString title = QString::fromStdString(akseq::loc::tr(driver->title));
            setRowVisible(Field::Game, true);
            infoRow(Field::Game).value->setText(title);
            infoRow(Field::Driver).value->setText(title);
            infoRow(Field::Akao).value->setText(
                QString::fromStdString(std::string(akseq::config::akaoVersionName(driver->akaoVersion))));
            infoRow(Field::Tracks).value->setText(QString::number(driver->budget.maxTracks));
            infoRow(Field::Channels).value->setText(QString::number(driver->budget.channels));
            infoRow(Field::Channels).caption->setText(QString::fromStdString(akseq::loc::tr(
                akseq::config::driverChannelsAreSoftware(*driver) ? "driver.score.channels.software"
                                                                  : "driver.score.channels")));
          }
          // NO 2A03 OUTPUT DRIVER EXISTS YET, so an NES cartridge's own default target is the lowest one,
          // ff7 — the same rule `Mode::Nes` rows apply above, kept here so a folder row and a ROM-mode row
          // for the same image agree before the user touches the combo.
          suggestOutputDriver("ff7");
        }
      }
    } else if (extension == ".spc") {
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
      // A `.spc` ROW NAMES ITS OWN GAME — AND THE COMBO MUST SHOW IT BEFORE THE CLICK.
      // The user, 2026-10-23: "why it's defaulting to FF7's driver ... SD2 and SD3 should be using
      // their own drivers". The debounced PSF parse cannot read a snapshot, so this branch did
      // nothing: the Driver row stayed blank and the output combo sat on index 0 (ff7) until the
      // load corrected the SESSION target — which is exactly the surface the user was reading.
      // The probe order is the open path's (N-SPC, Suzuki, V4/CT, SD2, FF5); the suggestion is the
      // registry's same-id answer when one exists, so a game with a writer shows that writer and a
      // game without one keeps whatever the combo already held.
      std::ifstream spcFile(path, std::ios::binary);
      if (spcFile) {
        std::vector<std::uint8_t> spcBytes;
        spcBytes.assign(std::istreambuf_iterator<char>(spcFile), std::istreambuf_iterator<char>());
        // THE SNAPSHOT'S OWN MINIMUM, NOT THE 0x10200 WITH-TAG SIZE. `loadSpc` accepts from
        // `kSpcMinSize` (header + ARAM + DSP, 0x10180): a valid no-ID666 snapshot opens fine from the
        // File card but its row showed no driver here, so the combo kept a stale default until the load
        // corrected it. Same guard the bank builder documents (`snes_auto_bank.cpp`).
        if (spcBytes.size() >= akseq::codec::snes::kSpcMinSize) {
          const auto spc = akseq::codec::snes::loadSpc(spcBytes);
          if (spc.ok()) {
            const std::span<const std::uint8_t> aram =
                std::span<const std::uint8_t>(spc.value.aram.data(), spc.value.aram.size());
            std::string sourceId;
            const auto ninspc = akseq::codec::snes::probeNinSpcSpc(aram);
            if (ninspc.isNinSpc && ninspc.profile != akseq::codec::snes::NinSpcProfile::Unknown) {
              sourceId = akseq::codec::snes::ninSpcProfileId(ninspc.profile);
            }
            if (sourceId.empty()) {
              const auto suzuki = akseq::codec::snes::probeSuzukiSpc(aram);
              if (suzuki.isSuzuki && suzuki.version != akseq::codec::snes::SuzukiVersion::Unknown) {
                sourceId = akseq::codec::snes::suzukiVersionId(suzuki.version);
              }
            }
            if (sourceId.empty()) {
              const auto lufia = akseq::codec::snes::probeLufiaSpc(aram, spc.value.dsp);
              if (lufia.isLufia && lufia.version != akseq::codec::snes::LufiaVersion::Unknown) {
                sourceId = akseq::codec::snes::lufiaVersionId(lufia.version);
              }
            }
            if (sourceId.empty()) {
              const auto mmx2 = akseq::codec::snes::probeMmx2Spc(aram, spc.value.dsp);
              if (mmx2.isMmx2) {
                sourceId = "mmx2";
              }
            }
            if (sourceId.empty()) {
              const auto konami = akseq::codec::snes::probeKonamiSnesSpc(aram, spc.value.dsp);
              if (konami.isKonami) {
                sourceId = "konamisnes";
              }
            }
            if (sourceId.empty()) {
              const auto snesmod = akseq::codec::snes::probeSnesModSpc(aram, spc.value.dsp);
              if (snesmod.isSnesMod) {
                sourceId = "snesmod";
              }
            }
            if (sourceId.empty()) {
              const auto v4 = akseq::codec::snes::probeFf6SpcAram(aram);
              if (v4.isFf6) {
                // THE THREE V4 MINORS, the same answer `spcPreviewSourceId` gives (a BSGAME row is `rd`).
                sourceId = v4.variant == akseq::codec::snes::Ff6Variant::ChronoTrigger ? "ct"
                           : v4.variant == akseq::codec::snes::Ff6Variant::BsGame      ? "rd"
                                                                                       : "ff6";
              }
            }
            if (sourceId.empty() && akseq::codec::snes::probeSd2Spc(spc.value).isSd2) {
              sourceId = "sd2";
            }
            if (sourceId.empty()) {
              const auto ff5 = akseq::codec::snes::probeFf5Spc(spc.value);
              if (ff5.isFf5) {
                sourceId = "ff5";
              } else if (ff5.looksLikeFf4Header) {
                // FF4 IS THE LAST FAMILY IN THE OPEN PATH'S ORDER (`openSpcBytes` -> `openFf4Spc`), and
                // it was missing here: an FF4 row left the combo on ff7, so the preview auditioned an FF4
                // snapshot through FF7's output driver — the user's 2026-11-08 "FF4 ... not defaulting to
                // FF4 output mode (It's playing back with FF7's output driver)". Same predicate the open
                // path uses (the eight-pointer header or the V1 driver image at $0C71).
                sourceId = "ff4";
              }
            }
            if (!sourceId.empty()) {
              if (const auto* sourceRow = akseq::config::driverById(sourceId); sourceRow != nullptr) {
                const QString title = QString::fromStdString(akseq::loc::tr(sourceRow->title));
                infoRow(Field::Driver).value->setText(title);
                infoRow(Field::Akao).value->setText(QString::fromStdString(
                    std::string(akseq::config::akaoVersionName(sourceRow->akaoVersion))));
                infoRow(Field::Tracks).value->setText(QString::number(sourceRow->budget.maxTracks));
                infoRow(Field::Channels).value->setText(
                    QStringLiteral("%1 %2")
                        .arg(sourceRow->budget.channels)
                        .arg(QString::fromStdString(akseq::loc::tr(
                            "song.channels.of", {{"count", std::to_string(sourceRow->budget.channels)}}))));
                infoRow(Field::Channels).caption->setText(QString::fromStdString(akseq::loc::tr(
                    akseq::config::driverChannelsAreSoftware(*sourceRow) ? "driver.score.channels.software"
                                                                         : "driver.score.channels")));
              }
              if (const auto* target = akseq::driver::outputTargetForSource(sourceId);
                  target != nullptr) {
                suggestOutputDriver(std::string(target->id()));
              }
            }
          }
        }
      }
    } else if (extension == ".it") {
      // A STANDALONE MODULE ROW NAMES ITS OWN DRIVER BEFORE THE USER CLICKS (docs/148). `it` is both the
      // input and the output driver (the registry's same-id rule), so the combo must say IMPULSE TRACKER
      // now: a preview that started on the session's ff7 default would audition the module through the
      // wrong allocator and effect vocabulary. The row's own title, track count and tempo arrive with the
      // debounced describe below, which is also where the module's 26-byte name replaces the file stem.
      if (const auto* target = akseq::driver::outputTargetForSource("it"); target != nullptr) {
        suggestOutputDriver(std::string(target->id()));
      }
      if (const auto* driverRow = akseq::config::driverById("it"); driverRow != nullptr) {
        infoRow(Field::Driver)
            .value->setText(QString::fromStdString(akseq::loc::tr(driverRow->title)));
        infoRow(Field::Akao)
            .value->setText(QString::fromStdString(
                std::string(akseq::config::akaoVersionName(driverRow->akaoVersion))));
      }
    } else if (extension == ".vgm" || extension == ".vgz" || extension == ".mp3") {
      const std::string vgmDriver =
          (extension == ".mp3") ? std::string("segacd") : std::string("genesis");
      if (const auto* target = akseq::driver::outputTargetForSource(vgmDriver); target != nullptr) {
        suggestOutputDriver(std::string(target->id()));
      }
      if (const auto* driverRow = akseq::config::driverById(vgmDriver); driverRow != nullptr) {
        infoRow(Field::Driver)
            .value->setText(QString::fromStdString(akseq::loc::tr(driverRow->title)));
        infoRow(Field::Akao)
            .value->setText(QString::fromStdString(
                std::string(akseq::config::akaoVersionName(driverRow->akaoVersion))));
      }
    }
  }
  parseTimer_->start();
}

// ---- THE PSX SETS' DEFAULT OUTPUT TARGET (declared in the header) --------------------------------------
//
// 2026-10-20, the user: "make CTPSX, FF1/2 PSX, FF5/6PSX all output to FF9's music system by default ...
// It makes it less clicky." The four non-AKAO PlayStation sets have no writer of their own; the registry's
// preferred target for them is ff9 (config::kSourceOutputTargets). The FF9-native documents (the FF9 set
// itself, and FF2 Origins, which is AKAO VERSION_3_2 under the FF9 reader) already belong to that system.
// Everything else answers false and keeps the old rule (FF7's own target, FF8's own target).
bool SongListDialog::psxPreferredOutputTargetForImage(std::span<const std::uint8_t> image,
                                                      std::uint32_t loadVma,
                                                      std::string& outputTargetId,
                                                      std::string& sourceDriverId) {
  outputTargetId.clear();
  sourceDriverId.clear();
  if (image.empty()) return false;
  // AN FF9 DOCUMENT IS ITS OWN SYSTEM: this is both the FF9 set and FF2 Origins (the FF9 importer accepts
  // 27/27 of the latter, docs/101 §3). The predicate is the importer's own, so the dialog cannot call a
  // file FF9 that the open path would import as something else.
  if (akseq::codec::akao::looksLikeFf9Image(image)) {
    outputTargetId = "ff9";
    sourceDriverId = "ff9";
    return true;
  }
  const auto resolveTarget = [&](const std::string& game) -> bool {
    if (game.empty()) return false;
    const akseq::driver::OutputDriver* target = akseq::driver::outputTargetForSource(game);
    if (target == nullptr) return false;
    outputTargetId = std::string(target->id());
    sourceDriverId = game;
    return true;
  };
  if (akseq::codec::psx::looksLikeSonySeqImage(image, loadVma)) {
    return resolveTarget(akseq::codec::psx::sonySeqGameId(image, loadVma));
  }
  if (akseq::codec::psx::looksLikeSntpImage(image, loadVma)) {
    return resolveTarget(akseq::codec::psx::sntpGameId(image, loadVma));
  }
  // SQUARE SMD/WDS (XENOGEARS / FINAL FANTASY TACTICS, docs/118): the same rule as its two siblings — a
  // source-only PlayStation system whose default target is ff9 (config::kSourceOutputTargets). The game id
  // is the bank variant: FFT's `dwds` vs Xenogears' `wds `.
  if (akseq::codec::smd::looksLikeXgImage(image, loadVma)) {
    return resolveTarget(akseq::codec::smd::smdGameId(image, loadVma));
  }
  // NINTENDO DS 2SF (docs/120, 2026-10-21): the Nitro SDAT family's game id comes from the archive's own
  // SYMB sequence names ("ctds"/"ff3ds"/"ff4ds"); a standard archive matching none uses the general "nds"
  // row. Both rows prefer ff9 in the registry (config::kSourceOutputTargets), so a DS row previews through
  // the same system its import targets by default.
  if (akseq::codec::nds::looksLikeNdsImage(image)) {
    const std::string game = akseq::codec::nds::ndsGameId(image);
    return resolveTarget(game.empty() ? std::string("nds") : game);
  }
  return false;
}

bool SongListDialog::psxPreferredOutputTarget(const std::filesystem::path& path,
                                              std::string& outputTargetId,
                                              std::string& sourceDriverId) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) return false;
  // PSF2 / FFX: flatten refuses a 0x02 container, so the chain itself decides (the same
  // structural fact openSong and parseSelectedFile key on). Input and output match: the
  // ffx PSF2 writer is registered with the input driver.
  if (std::any_of(chain.value.begin(), chain.value.end(),
                  [](const akseq::psf::Psf& member) { return member.isPsf2; })) {
    outputTargetId = "ffx";
    sourceDriverId = "ffx";
    return true;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) return false;
  return psxPreferredOutputTargetForImage(program.value.image, program.value.loadVma, outputTargetId,
                                          sourceDriverId);
}

void SongListDialog::parseSelectedFile() {
  const int row = songListCurrentLogicalRow(list_);
  if (row < 0 || row >= static_cast<int>(folderPaths_.size()) || row == lastParsedRow_) return;
  lastParsedRow_ = row;
  const std::filesystem::path& path = folderPaths_[static_cast<std::size_t>(row)];

  // A `.it` ROW IS NOT A PSF (docs/148): there is no chain to read, no tags, no flattened image. The
  // module describes the column through the ONE registry read the open path and the preview also use, so
  // the name/track/tempo the user reads here cannot disagree with what accepting the row loads. The cheap
  // describe (no PSX-ADPCM bank) is what keeps an arrow-key walk over a folder of modules from transcoding
  // every sample on every selection change.
  {
    std::string extension = akseq::ui::pathUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".it") {
      const auto info = akseq::ui::describeItModuleFile(path);
      if (!info.ok()) return;
      if (!info.value.title.empty()) {
        infoRow(Field::Title).value->setText(QString::fromStdString(info.value.title));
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
      // IMPULSE TRACKER HAS NO REVERB UNIT (docs/138): say "none" rather than leaving the row with the
      // previous file's caption/value.
      infoRow(Field::Reverb).caption->setText(QString::fromStdString(akseq::loc::tr("map.reverb")));
      infoRow(Field::Reverb).value->setText(QString::fromStdString(akseq::loc::tr("map.reverb.none")));
      return;
    }
  }

  // THE SAME THREE CORE CALLS `openSong` makes, minus the audio: read the container chain, flatten it
  // against its `_lib`, decode the AKAO image. A failure leaves what the path alone could answer — the
  // state the Open itself reports when the user picks this file.
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) return;

  // THE PSF'S OWN TAGS, which travel with the outermost file: the title it claims and the length its
  // player is told. Both are metadata, not measurements, so the column says what the FILE says.
  // Read from the CHAIN rather than the flattened program so a PSF2 row gets them too (flatten
  // refuses 0x02 by design — see below).
  if (!chain.value.empty()) {
    if (auto v = chain.value.front().tags.find("title")) {
      // The tag is a view into the chain's own storage; `fromStdString` needs a std::string, so copy it.
      infoRow(Field::Title).value->setText(QString::fromStdString(std::string(*v)));
    }
    if (auto v = chain.value.front().tags.find("length")) {
      if (auto s = akseq::psf::parseTagSeconds(*v)) {
        infoRow(Field::Length).value->setText(formatTime(*s));
      }
    }
  }

  // PSF2 / FFX (docs/122/123): flatten refuses a 0x02 container (the filesystem is not a program
  // image), so without this branch the dialog returned above any suggestion and the output-driver
  // combo sat on its ff7 default — the user's report: "importing FF10 music tries to play it
  // through FF7's driver by default". The chain itself says what the file is: any member flagged
  // isPsf2 (the same structural fact openSong keys on).
  const bool isPsf2Chain =
      std::any_of(chain.value.begin(), chain.value.end(),
                  [](const akseq::psf::Psf& member) { return member.isPsf2; });
  if (isPsf2Chain) {
    if (const auto* d = akseq::config::driverById("ffx"); d != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(d->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(d->akaoVersion))));
    }
    // INPUT AND OUTPUT MATCH: the ffx PSF2 writer is registered with the input driver, so the
    // same-id rule targets it — the combo says so before the user touches it.
    suggestOutputDriver("ffx");
    return;
  }

  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) return;

  // THE FILE'S OWN GAME DECIDES THE OUTPUT TARGET (the user's rule, docs/86). An FF8/FF9 document is not
  // VERSION_1_0, so the V1.0 decode below fails for it and this branch is the only place the dialog can
  // name its driver. The predicates are the importers' own structural checks, so the dialog cannot call a
  // file FF9 that the open path would import as something else.
  const bool isFf8 = akseq::codec::akao::looksLikeFf8Image(program.value.image);
  const bool isFf9 = !isFf8 && akseq::codec::akao::looksLikeFf9Image(program.value.image);
  if (isFf8 || isFf9) {
    const char* driverId = isFf8 ? "ff8" : "ff9";
    if (const auto* d = akseq::config::driverById(driverId); d != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(d->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(d->akaoVersion))));
    }
    // Its own game HAS an output driver, so that is what the session will target.
    suggestOutputDriver(driverId);
    return;
  }
  // PARASITE EVE (AKAO VERSION_2, docs/235): not VERSION_1_0 either, so the decode below cannot describe
  // it and this dialog would suggest an FF7 target for a file that cannot decode as FF7.
  if (akseq::codec::akao::looksLikePeImage(program.value.image)) {
    // Source-only PlayStation driver in the catalogue (`pe`, AKAO VERSION_2) whose preferred
    // output target is `ff9`.
    infoRow(Field::Driver).value->setText(QStringLiteral("Parasite Eve"));
    infoRow(Field::Akao).value->setText(QString::fromStdString(
        std::string(akseq::config::akaoVersionName(akseq::config::AkaoVersion::V2))));
    // There is no `pe` output driver, so ask the registry for the preferred existing target (ff9).
    const akseq::driver::OutputDriver* peTarget = akseq::driver::outputTargetForSource("pe");
    suggestOutputDriver(peTarget != nullptr ? std::string(peTarget->id()) : std::string("ff7"));
    const auto imported = akseq::codec::akao::importPe(program.value.image, program.value.loadVma);
    if (!imported.ok()) return;
    infoRow(Field::Tracks).value->setText(QString::number(imported.value.sequence.tracks.size()));
    double peBpm = 0.0;
    std::uint16_t pePeriod = 0;
    if (akseq::edit::findTempo(imported.value.sequence, &pePeriod, &peBpm)) {
      infoRow(Field::Tempo).value->setText(QString::fromStdString(
          akseq::loc::tr("transport.bpm", {{"value", QString::number(peBpm, 'f', 2).toStdString()}})));
    }
    return;
  }

  // NINTENDO DS NITRO (docs/120, 2026-10-21): the third non-AKAO family and the first that is not a PS-X
  // EXE at all - a 2SF flattens to a DS ARM7 firmware image plus its SDAT archive, and the mini2sf's
  // two-byte overlay names the SDAT record. The FF7 decode below cannot read that image, so the dialog
  // imports the song the same way `openSong` will and reads tracks/tempo off the converted sequence; the
  // target is the registry's preferred one for the DS rows (ff9).
  if (akseq::codec::nds::looksLikeNdsImage(program.value.image)) {
    const std::string game = akseq::codec::nds::ndsGameId(program.value.image);
    const std::string ndsDriverId = game.empty() ? std::string("nds") : game;
    if (const auto* driver = akseq::config::driverById(ndsDriverId); driver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver->title)));
      infoRow(Field::Akao).value->setText(
          QString::fromStdString(std::string(akseq::config::akaoVersionName(driver->akaoVersion))));
    }
    suggestOutputDriver("ff9");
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
    return;
  }

  // THE NON-AKAO PLAYSTATION SETS: Sony SEQ+VAB (FF5 PSX, FF1 Origins) and TOSE SNTp (FF6 PSX, Chrono
  // Trigger PSX) are not VERSION_1_0 either, so the FF7 decode below cannot describe them and this dialog
  // used to fall through to an FF7 target suggestion for files that cannot even decode as FF7. Their
  // default target is the registry's preferred one, which is ff9 (config::kSourceOutputTargets) — the
  // user's "make ... output to FF9's music system by default ... less clicky".
  {
    std::string targetId;
    std::string sourceId;
    if (psxPreferredOutputTargetForImage(program.value.image, program.value.loadVma, targetId, sourceId) &&
        sourceId != "ff9") {
      if (const auto* sourceRow = akseq::config::driverById(sourceId); sourceRow != nullptr) {
        infoRow(Field::Driver).value->setText(
            QString::fromStdString(akseq::loc::tr(sourceRow->title)));
        infoRow(Field::Akao).value->setText(
            QString::fromStdString(std::string(akseq::config::akaoVersionName(sourceRow->akaoVersion))));
      }
      suggestOutputDriver(targetId);
      return;
    }
  }
  // A VERSION_1_0 (FF7) file: its own target exists and is the default.
  suggestOutputDriver("ff7");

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

  // THE DRIVER THE OPEN WILL USE, from the registry's default — not a guess about the file: the format
  // says AKAO, and which system driver the session treats it as is the registry's answer. The AKAO
  // version is the driver's own declaration, and the version NAME is the hardware's (the same choice
  // the reverb preset names make).
  const auto& driver = akseq::config::defaultDriver();
  infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver.title)));
  infoRow(Field::Akao).value->setText(
      // The version NAME is a std::string_view into the registry's own table; the label needs a copy.
      QString::fromStdString(std::string(akseq::config::akaoVersionName(driver.akaoVersion))));

  infoRow(Field::Reverb).caption->setText(QString::fromStdString(akseq::loc::tr("map.reverb")));
  // THE PRESET'S NAME IS THE SPU TABLE'S OWN NAME ("Hall", "Studio Large"): the same identifier the reverb
  // dialog lists and the Japanese notes quote, so it stays English in both locales like the register names
  // (docs/07 section 7.9). The number in front is what the song header stores.
  if (seq.reverbType > 0 && seq.reverbType < akseq::chip::spu::kReverbPresetCount) {
    const char* pName = akseq::chip::spu::kReverbPresets[seq.reverbType].name;
    infoRow(Field::Reverb).value->setText(
        QStringLiteral("%1: %2").arg(seq.reverbType).arg(QString::fromUtf8(pName)));
  } else if (seq.reverbType == 0) {
    infoRow(Field::Reverb).value->setText(QString::fromStdString(akseq::loc::tr("map.reverb.none")));
  } else {
    infoRow(Field::Reverb).value->setText(QString::number(seq.reverbType));
  }
}

void SongListDialog::buildOutputDriverSection(QVBoxLayout* column) {
  auto* title = new QLabel(QString::fromStdString(akseq::loc::tr("songlist.output.title")), this);
  title->setObjectName(QStringLiteral("songListHeroTitle"));
  column->addWidget(title);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("songlist.output.prompt")), this);
  prompt->setObjectName(QStringLiteral("songListHeroSub"));
  prompt->setWordWrap(true);
  column->addWidget(prompt);

  auto* form = new QFormLayout();
  form->setContentsMargins(0, 2, 0, 0);
  form->setVerticalSpacing(3);
  form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  outputDriverCombo_ = new QComboBox(this);
  outputDriverCombo_->setObjectName(QStringLiteral("songListOutputDriverCombo"));

  // THE LIST COMES FROM THE PLUGIN REGISTRY, NOT A LITERAL. It used to be `{"ff7", "ff8"}`, so the FF9
  // writer existed, was verified end to end (docs/85) and was still absent from the one place a session
  // chooses its target — the user's "We don't have FF9 output yet, we need that". Every registered output
  // driver whose catalogue row is `Current` is offered; the session target has to be playable, so a
  // registered-but-Future plugin writer is not (yet) a legal answer here.
  //
  // THE ORDER IS THE CATALOGUE'S RELEASE ORDER, WITH THE SYSTEM BEFORE THE GAME (the user, 2026-11-08):
  // `outputWritersInCatalogueOrder` asks the registry WHICH ids have a writer and the catalogue for the
  // order, so this list reads "SFC/SNES - FINAL FANTASY IV ... PSX - FINAL FANTASY VII" like the other
  // four pickers. Registration order is the ff7 fallback rule, not a UI order.
  int index = 0;
  for (const akseq::driver::OutputDriver* output : outputWritersInCatalogueOrder()) {
    const auto* d = akseq::config::driverById(output->id());
    if (d == nullptr) continue;
    outputDriverCombo_->addItem(driverPickerLabel(*d));
    outputDriverCombo_->setItemData(
        index, QString::fromLatin1(output->id().data(), static_cast<int>(output->id().size())),
        Qt::UserRole);
    ++index;
  }
  // A BUILD WITH NO PLAYABLE WRITER WOULD HAVE AN EMPTY COMBO, which reads as a broken dialog; the
  // registry guarantees ff7, and it is the lowest target the fallback rule names (docs/86).
  if (outputDriverCombo_->count() == 0) {
    const akseq::config::MusicSystemDriver& fallback = akseq::config::defaultDriver();
    outputDriverCombo_->addItem(driverPickerLabel(fallback));
    outputDriverCombo_->setItemData(
        0, QString::fromLatin1(fallback.id.data(), static_cast<int>(fallback.id.size())), Qt::UserRole);
  }
  // THE PRESELECTION IS THE BUILD'S DEFAULT DRIVER, NOT ROW 0. The list is now in release order, whose
  // first playable entry is a Super Famicom game; a dialog that opened on it would claim a session target
  // nobody chose. `selectedOutputDriverId()` already falls back to ff7 for an empty combo, so this is the
  // same fact asked of the list.
  const int defaultIndex = outputDriverCombo_->findData(
      QString::fromStdString(std::string(akseq::config::kDefaultDriverId)), Qt::UserRole);
  outputDriverCombo_->setCurrentIndex(defaultIndex >= 0 ? defaultIndex : 0);
  // THE "i" TO THE RIGHT OF THE DROPDOWN, using the Open modal's design: a text `i` in the same 24x24
  // square as that modal's close button, styled by `songListDriverInfo` (theme.cpp carries it in the
  // `modalCloseButton` rule, so the two surfaces cannot drift apart).
  //
  // THE CAPABILITY BLOCK MOVED INTO ITS TOOLTIP, at the user's request, 2026-11-21: "all the information
  // under it (that shows the driver's capabilities) shows up in a tooltip popup when someone hovers over
  // the 'i'". Hovering reads the selected driver's playable note and the same three capability lines the
  // label used to show; clicking opens the Driver Status modal, exactly as the Open modal's "i" does, so
  // that modal now has a second visible route instead of being reachable only from the Open dialog.
  auto* driverField = new QWidget(this);
  auto* driverFieldRow = new QHBoxLayout(driverField);
  driverFieldRow->setContentsMargins(0, 0, 0, 0);
  driverFieldRow->setSpacing(6);
  driverFieldRow->addWidget(outputDriverCombo_, 1);
  driverInfo_ = new QPushButton(QStringLiteral("i"), driverField);
  driverInfo_->setObjectName(QStringLiteral("songListDriverInfo"));
  driverInfo_->setFixedSize(24, 24);
  driverInfo_->setCursor(Qt::PointingHandCursor);
  driverInfo_->setAccessibleName(QString::fromStdString(akseq::loc::tr("songlist.output.info")));
  // THE SAME MODAL THE OPEN MODAL'S "i" OPENS. It is shown without a click target of its own here because
  // the hover tooltip already carries the selected driver's answer; the click is for the whole list.
  connect(driverInfo_, &QPushButton::clicked, this, [this]() {
    DriverStatusDialog dlg(theme_, this);
    dlg.exec();
  });
  driverFieldRow->addWidget(driverInfo_, 0, Qt::AlignVCenter);
  form->addRow(QString::fromStdString(akseq::loc::tr("newsong.driver")), driverField);
  column->addLayout(form);

  connect(outputDriverCombo_, &QComboBox::currentIndexChanged, this, [this](int) { refreshDriverInfo(); });
  // `activated` IS THE USER, `currentIndexChanged` IS NOT: the per-song suggestion below calls
  // `setCurrentIndex`, so marking the choice there would make the first row look like a manual override
  // and freeze the target for every later row.
  connect(outputDriverCombo_, QOverload<int>::of(&QComboBox::activated), this,
          [this](int) { outputDriverUserChosen_ = true; });
  refreshDriverInfo();
}

void SongListDialog::suggestOutputDriver(const std::string& driverId) {
  if (outputDriverCombo_ == nullptr || outputDriverUserChosen_) return;
  const int wanted =
      outputDriverCombo_->findData(QString::fromStdString(driverId), Qt::UserRole);
  if (wanted < 0 || wanted == outputDriverCombo_->currentIndex()) return;
  outputDriverCombo_->setCurrentIndex(wanted);
  refreshDriverInfo();
}

void SongListDialog::refreshDriverInfo() {
  if (driverInfo_ == nullptr || outputDriverCombo_ == nullptr) return;
  const QString id = outputDriverCombo_->currentData(Qt::UserRole).toString();
  const auto* d = akseq::config::driverById(id.toStdString());
  if (d == nullptr) {
    driverInfo_->setToolTip(QString());
    return;
  }
  // THE NOTE IS COMPOSED IN ONE PLACE (ui/driver_picker.h `driverPlayableNote`): playable/roadmap, the
  // hardware-voice vs software-channel wording, the measured virtual-voice count, and the version string that
  // already carries its own family name. The New Song dialog calls the same function — the two used to be
  // copies, and the 2026-11-12 `.hw`/`.sw` key split left the New Song copy calling a removed key.
  //
  // IT IS THE TOOLTIP NOW, not a label under the combo: the user asked for the capability block to move
  // behind the "i" so the Target Driver pane holds one row of controls instead of a paragraph. The
  // `[Locked]` sentence stays in the same text rather than being appended to the combo's item label, whose
  // plain form the `--selftest-ui` driver-picker check pins.
  QString tip = akseq::ui::driverPlayableNote(*d) + QStringLiteral("\n") +
                akseq::ui::driverCapabilitySummary(id.toStdString());

  if (!akseq::driver::isDriverUnlocked(id.toStdString())) {
    const std::string req = akseq::driver::driverRequirementDescription(id.toStdString());
    if (!req.empty()) {
      tip += QStringLiteral("\n[Locked] ") + QString::fromStdString(req);
    }
  }
  driverInfo_->setToolTip(tip);
}

std::string SongListDialog::selectedOutputDriverId() const {
  if (outputDriverCombo_ == nullptr) return "ff7";
  const QString id = outputDriverCombo_->currentData().toString();
  return id.isEmpty() ? "ff7" : id.toStdString();
}

void SongListDialog::clearInfo() {
  lastParsedRow_ = -1;
  for (InfoRow& r : rows_) {
    if (r.value != nullptr) r.value->setText(QString());
  }
}

void SongListDialog::refreshCacheStatus() {
  if (cacheBadge_ == nullptr || clearCacheBtn_ == nullptr) return;
  std::string activeId;
  if (hasCatalog_) {
    const auto& rows = catalog_.rows(activeKind_);
    const int row = songListCurrentLogicalRow(list_);
    const std::string rowDriver =
        (row >= 0 && row < static_cast<int>(rows.size()))
            ? rows[static_cast<std::size_t>(row)].sourceDriverId
            : std::string();
    activeId = !rowDriver.empty()
                   ? rowDriver
                   : (!catalog_.driverId.empty() ? catalog_.driverId : romDriverId_);
  } else if (mode_ == Mode::Rom) {
    activeId = romDriverId_;
  } else if (mode_ == Mode::Nes) {
    activeId = nesDriverId_;
  } else if (mode_ == Mode::Folder) {
    const int row = songListCurrentLogicalRow(list_);
    if (row >= 0 && row < static_cast<int>(folderPaths_.size())) {
      std::string targetId;
      std::string sourceId;
      if (psxPreferredOutputTarget(folderPaths_[static_cast<std::size_t>(row)], targetId, sourceId)) {
        activeId = sourceId;
      }
    }
  }

  if (activeId.empty()) {
    cacheBadge_->setVisible(false);
    clearCacheBtn_->setVisible(false);
    return;
  }

  const bool cached = akseq::driver::hasGameCache(activeId);
  cacheBadge_->setVisible(true);
  clearCacheBtn_->setVisible(cached);

  if (cached) {
    cacheBadge_->setText(QStringLiteral("Local Library: Cached"));
    cacheBadge_->setStyleSheet(
        QStringLiteral("background-color: #1e3a1e; color: #73d216; border: 1px solid #4e9a06; "
                       "font-size: 11px; font-weight: bold; padding: 2px 6px; border-radius: 5px;"));
  } else {
    cacheBadge_->setText(QStringLiteral("Local Library: None"));
    cacheBadge_->setStyleSheet(
        QStringLiteral("background-color: #2a2a2a; color: #888888; border: 1px solid #444444; "
                       "font-size: 11px; font-weight: bold; padding: 2px 6px; border-radius: 5px;"));
  }
}

void SongListDialog::onClearCacheClicked() {
  std::string activeId;
  if (hasCatalog_) {
    const auto& rows = catalog_.rows(activeKind_);
    const int row = songListCurrentLogicalRow(list_);
    const std::string rowDriver =
        (row >= 0 && row < static_cast<int>(rows.size()))
            ? rows[static_cast<std::size_t>(row)].sourceDriverId
            : std::string();
    activeId = !rowDriver.empty()
                   ? rowDriver
                   : (!catalog_.driverId.empty() ? catalog_.driverId : romDriverId_);
  } else if (mode_ == Mode::Rom) {
    activeId = romDriverId_;
  } else if (mode_ == Mode::Nes) {
    activeId = nesDriverId_;
  } else if (mode_ == Mode::Folder) {
    const int row = songListCurrentLogicalRow(list_);
    if (row >= 0 && row < static_cast<int>(folderPaths_.size())) {
      std::string targetId;
      std::string sourceId;
      if (psxPreferredOutputTarget(folderPaths_[static_cast<std::size_t>(row)], targetId, sourceId)) {
        activeId = sourceId;
      }
    }
  }

  if (activeId.empty()) return;

  const auto reply = QMessageBox::warning(
      this, QStringLiteral("Clear Sound Library Cache"),
      QStringLiteral("This will remove the local copy of this game's sample library and exportation "
                     "will require saving the sample library again.\n\nAre you sure you want to proceed?"),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

  if (reply == QMessageBox::Yes) {
    (void)akseq::driver::clearGameCache(activeId);
    refreshCacheStatus();
  }
}

}  // namespace akseq::ui
