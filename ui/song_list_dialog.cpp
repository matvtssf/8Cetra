#include "song_list_dialog.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/config/driver.h"
#include "akseq/edit/song_edit.h"  // findTempo: the tempo an unselected file would open at
#include "akseq/loc/loc.h"
#include "akseq/psf/psf_file.h"  // loadChain / flatten / parseTagSeconds: the same read openSong does

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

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

// One INFO ROW: a caption above its value, the readout shape every pane here uses. Both labels are
// returned because a row can be hidden for the mode that has nothing to say (a ROM song has no folder,
// a folder file has no ROM offset). A pair, not the class's own InfoRow: a free function cannot name a
// private nested type.
std::pair<QLabel*, QLabel*> addInfoRow(QVBoxLayout* column, std::string_view captionKey) {
  auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(captionKey)));
  caption->setObjectName(QStringLiteral("songListCaption"));
  caption->setWordWrap(true);
  column->addWidget(caption);

  auto* value = new QLabel();
  value->setObjectName(QStringLiteral("songListValue"));
  value->setWordWrap(true);
  // Selectable, for the same reason the Song panel's readouts are: a title or an offset is something
  // the user may want to copy, and a readout that cannot be copied is a screenshot.
  value->setTextInteractionFlags(Qt::TextSelectableByMouse);
  column->addWidget(value);
  column->addSpacing(6);
  return {caption, value};
}

}  // namespace

// ===============================================================================================

SongListDialog::SongListDialog(const Theme& theme, Mode mode, QWidget* parent)
    : QDialog(parent), theme_(theme), mode_(mode) {
  // Built fresh for every opening (see the header): the words are resolved once, here, and no
  // retranslate path exists because the dialog does not outlive the action that opened it.
  setWindowTitle(QString::fromStdString(akseq::loc::tr("songlist.title")));
  // WIDER THAN TALL, and that is the point of moving the list out of the Songs tab: a landscape
  // dialog has room for the list AND its facts side by side, which a 220px tab column never did.
  resize(880, 520);
  setMinimumSize(720, 440);

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(metrics::kPad, metrics::kPad, metrics::kPad, metrics::kPad);
  column->setSpacing(metrics::kPadSmall);

  auto* row = new QHBoxLayout();
  row->setSpacing(metrics::kPad);

  // ---- the list: one row per song, in the order the source gave -------------------------
  list_ = new QListWidget(this);
  list_->setObjectName(QStringLiteral("songListDialogList"));
  list_->setUniformItemSizes(true);
  list_->setFrameShape(QFrame::NoFrame);
  list_->setFixedWidth(300);
  row->addWidget(list_);

  // ---- the info column: what the selection is -------------------------------------------
  auto* infoPane = new QFrame(this);
  infoPane->setObjectName(QStringLiteral("songListInfo"));
  infoPane->setFrameShape(QFrame::NoFrame);
  auto* infoColumn = new QVBoxLayout(infoPane);
  infoColumn->setContentsMargins(12, 10, 12, 10);
  infoColumn->setSpacing(2);
  buildInfoColumn(infoColumn);
  infoColumn->addStretch(1);
  row->addWidget(infoPane, 1);

  column->addLayout(row, 1);

  // ---- the buttons ----------------------------------------------------------------------
  auto* buttons = new QHBoxLayout();
  buttons->addStretch(1);
  auto* cancel = new QPushButton(QString::fromStdString(akseq::loc::tr("dialog.cancel")), this);
  connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
  buttons->addWidget(cancel);
  auto* acceptButton = new QPushButton(QString::fromStdString(akseq::loc::tr("action.open")), this);
  acceptButton->setDefault(true);
  connect(acceptButton, &QPushButton::clicked, this, &QDialog::accept);
  buttons->addWidget(acceptButton);
  column->addLayout(buttons);

  // THE SELECTION DRIVES THE COLUMN. `itemActivated` is the double-click / Enter path, which accepts
  // directly — the same verb the Open button performs.
  connect(list_, &QListWidget::currentRowChanged, this, &SongListDialog::onRowChanged);
  connect(list_, &QListWidget::itemActivated, this, [this](QListWidgetItem*) { accept(); });

  // THE DEBOUNCE. One timer, restarted by every selection: it fires only when the selection has been
  // still for 250 ms, so arrowing through the folder reads nothing until the user pauses on a file.
  parseTimer_ = new QTimer(this);
  parseTimer_->setSingleShot(true);
  parseTimer_->setInterval(250);
  connect(parseTimer_, &QTimer::timeout, this, &SongListDialog::parseSelectedFile);

  setStyleSheet(QStringLiteral(
                    "QDialog { background: %1; color: %2; }"
                    "QLabel#songListCaption { color: %3; font-size: 11px; }"
                    "QLabel#songListValue { color: %2; }"
                    "QLabel#songListHint { color: %4; }"
                    "QFrame#songListInfo { background: %5; border: 1px solid %6; border-radius: %7px; }"
                    "QListWidget#songListDialogList { background: %5; color: %2; }"
                    "QListWidget#songListDialogList::item { padding: 3px 6px; }"
                    "QListWidget#songListDialogList::item:selected { background: %8; color: %2; }"
                    "QPushButton { background: %9; color: %2; border: 1px solid %6;"
                    " border-radius: %7px; padding: 4px 14px; }"
                    "QPushButton:hover { background: %10; }"
                    "QPushButton:default { border: 1px solid %11; }")
                    .arg(theme_.panelBg.name())
                    .arg(theme_.textPrimary.name())
                    .arg(theme_.textDim.name())
                    .arg(theme_.textFaint.name())
                    .arg(theme_.paneBg.name())
                    .arg(theme_.border.name())
                    .arg(metrics::kRadius)
                    .arg(theme_.accent.name())
                    .arg(theme_.controlBg.name())
                    .arg(theme_.controlBgHover.name())
                    .arg(theme_.accentHover.name()));
}

void SongListDialog::buildInfoColumn(QVBoxLayout* column) {
  // The hint leads: with a selection the rows below answer "what is this", and before one the column
  // says what it is for rather than showing twelve empty rows.
  hint_ = new QLabel(QString::fromStdString(akseq::loc::tr("songlist.hint")), this);
  hint_->setObjectName(QStringLiteral("songListHint"));
  hint_->setWordWrap(true);
  column->addWidget(hint_);
  column->addSpacing(6);

  const auto title = addInfoRow(column, "song.title");
  infoRow(Field::Title) = {title.first, title.second};
  const auto file = addInfoRow(column, "song.filename");
  infoRow(Field::File) = {file.first, file.second};
  const auto folder = addInfoRow(column, "songlist.folder");
  infoRow(Field::Folder) = {folder.first, folder.second};
  const auto game = addInfoRow(column, "songlist.game");
  infoRow(Field::Game) = {game.first, game.second};
  const auto driver = addInfoRow(column, "driver.label");
  infoRow(Field::Driver) = {driver.first, driver.second};
  const auto akao = addInfoRow(column, "songlist.akao");
  infoRow(Field::Akao) = {akao.first, akao.second};
  const auto tracks = addInfoRow(column, "driver.score.tracks");
  infoRow(Field::Tracks) = {tracks.first, tracks.second};
  const auto channels = addInfoRow(column, "driver.score.channels");
  infoRow(Field::Channels) = {channels.first, channels.second};
  const auto length = addInfoRow(column, "songlist.length");
  infoRow(Field::Length) = {length.first, length.second};
  const auto tempo = addInfoRow(column, "songlist.tempo");
  infoRow(Field::Tempo) = {tempo.first, tempo.second};
  const auto offset = addInfoRow(column, "songlist.offset");
  infoRow(Field::Offset) = {offset.first, offset.second};
  const auto bytes = addInfoRow(column, "songlist.bytes");
  infoRow(Field::Bytes) = {bytes.first, bytes.second};
}

void SongListDialog::setRowVisible(Field field, bool visible) {
  rows_[static_cast<std::size_t>(field)].caption->setVisible(visible);
  rows_[static_cast<std::size_t>(field)].value->setVisible(visible);
}

void SongListDialog::setFolderSongs(const std::vector<std::filesystem::path>& paths, int currentRow) {
  mode_ = Mode::Folder;
  folderPaths_ = paths;
  list_->clear();
  for (const auto& p : paths) {
    auto* item = new QListWidgetItem(QString::fromStdString(p.stem().string()), list_);
    item->setToolTip(QString::fromStdString(p.filename().string()));
  }
  // FOLDER MODE hides what a file on disk has no answer for, and shows what a ROM song has none for.
  setRowVisible(Field::Game, false);
  setRowVisible(Field::Channels, false);
  setRowVisible(Field::Offset, false);
  setRowVisible(Field::Bytes, false);
  setRowVisible(Field::Folder, true);
  setRowVisible(Field::Length, true);
  setRowVisible(Field::Tempo, true);
  const int row =
      (currentRow >= 0 && currentRow < list_->count()) ? currentRow : (list_->count() > 0 ? 0 : -1);
  // CLEAR BEFORE the selection, not after: `setCurrentRow` fires `onRowChanged`, which fills the path's
  // own facts and starts the parse debounce. Clearing afterwards would wipe them and re-show the hint —
  // the dialog would open with a selected row and an empty column.
  clearInfo();
  if (row >= 0) list_->setCurrentRow(row);
}

void SongListDialog::setRomSongs(const std::vector<akseq::codec::snes::SnesSongEntry>& songs,
                                 const akseq::codec::snes::SnesRomInfo& rom, int currentRow) {
  mode_ = Mode::Rom;
  romSongs_ = songs;
  rom_ = rom;
  list_->clear();
  for (const auto& song : songs) {
    const QString label = QStringLiteral("%1: %2")
                              .arg(song.index, 2, 10, QChar('0'))
                              .arg(QString::fromStdString(song.title));
    auto* item = new QListWidgetItem(label, list_);
    item->setData(Qt::UserRole, song.index);
  }
  // ROM MODE hides what a song inside a ROM has no answer for: a folder path, a tag length and a tempo
  // are facts of a file on disk.
  setRowVisible(Field::Folder, false);
  setRowVisible(Field::Length, false);
  setRowVisible(Field::Tempo, false);
  setRowVisible(Field::Game, true);
  setRowVisible(Field::Channels, true);
  setRowVisible(Field::Offset, true);
  setRowVisible(Field::Bytes, true);
  const int row =
      (currentRow >= 0 && currentRow < list_->count()) ? currentRow : (list_->count() > 0 ? 0 : -1);
  // CLEAR BEFORE the selection — the same order the folder setter uses (see the comment there).
  clearInfo();
  if (row >= 0) list_->setCurrentRow(row);
}

int SongListDialog::selectedRow() const { return list_ == nullptr ? -1 : list_->currentRow(); }

void SongListDialog::onRowChanged(int row) {
  if (row < 0) {
    clearInfo();
    return;
  }
  hint_->setVisible(false);

  if (mode_ == Mode::Rom) {
    lastParsedRow_ = row;
    // Everything a ROM song can say is already in the entry the codec read; no parse is needed.
    if (row >= static_cast<int>(romSongs_.size())) return;
    const auto& song = romSongs_[static_cast<std::size_t>(row)];
    infoRow(Field::Title).value->setText(QString::fromStdString(song.title));
    infoRow(Field::File).value->setText(QString());
    infoRow(Field::Game).value->setText(QString::fromStdString(rom_.title));
    infoRow(Field::Offset).value->setText(QStringLiteral("0x%1").arg(song.romOffset, 0, 16));
    infoRow(Field::Bytes).value->setText(QString::number(song.length));

    // THE DRIVER AND THE HARDWARE, from the registry the import itself uses — the same way
    // `refreshSongPanel` reports them for the loaded song, so the dialog cannot promise a driver the
    // import will not use.
    const auto* driver = akseq::config::driverById("ff4");
    if (driver != nullptr) {
      infoRow(Field::Driver).value->setText(QString::fromStdString(akseq::loc::tr(driver->title)));
      // THE FORMAT'S OWN NAME, not the registry's PS1 version enum: the ff4 entry records
      // AkaoVersion::Unknown because the SNES variant predates and sits outside that table, and
      // printing "unknown" over an import this build demonstrably decodes would be a lie. "SNES AKAO
      // V1" is the name the codec, the tests and docs/24 all use for it — a hardware designation, so
      // it travels untranslated like the reverb preset names.
      infoRow(Field::Akao).value->setText(QStringLiteral("SNES AKAO V1"));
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

  // FOLDER MODE: the path's own facts answer immediately, the parse follows debounced (see the header).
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

void SongListDialog::parseSelectedFile() {
  const int row = list_->currentRow();
  if (row < 0 || row >= static_cast<int>(folderPaths_.size()) || row == lastParsedRow_) return;
  lastParsedRow_ = row;
  const std::filesystem::path& path = folderPaths_[static_cast<std::size_t>(row)];

  // THE SAME THREE CORE CALLS `openSong` makes, minus the audio: read the container chain, flatten it
  // against its `_lib`, decode the AKAO image. A failure leaves what the path alone could answer — the
  // state the Open itself reports when the user picks this file.
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) return;
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) return;

  // THE PSF'S OWN TAGS, which travel with the outermost file: the title it claims and the length its
  // player is told. Both are metadata, not measurements, so the column says what the FILE says.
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
}

void SongListDialog::clearInfo() {
  lastParsedRow_ = -1;
  hint_->setVisible(true);
  for (InfoRow& r : rows_) {
    if (r.value != nullptr) r.value->setText(QString());
  }
}

}  // namespace akseq::ui
