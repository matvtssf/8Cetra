#include "new_song_dialog.h"
#include "dialog_chrome.h"
#include "driver_picker.h"  // driverPickerLabel: "<system> - <game>", the one label every picker composes

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"
#include "akseq/loc/loc.h"  // akseq::loc::tr — the driver names and statuses in the list are KEYS

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>

namespace akseq::ui {

namespace {

// A 120 bpm period, in the units the format stores. The Win32 shell's own value, kept so a new song
// sounds the same from either shell.
constexpr std::uint16_t kDefaultPeriod = 25800;
constexpr int kDefaultTracks = 24;  // the FF7 driver's own channel count, as a starting point

}  // namespace

akseq::codec::akao::Sequence buildNewSong(int trackCount, int defaultProgram) {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;

  akseq::codec::akao::Sequence seq;
  seq.ppqn = akseq::codec::akao::kPpqn;
  seq.reverbType = 1;  // Studio Small, the standard FF7 preset
  // Clamped rather than trusted: a dialog is not the only thing that can call this, and a zero-track song
  // is not a thing the rest of the app can render.
  seq.tracks.resize(static_cast<std::size_t>(std::clamp(trackCount, 1, 64)));

  auto& track0 = seq.tracks[0].events;

  Event tempo;
  tempo.tick = 0;
  tempo.opcode = 0xE8;
  tempo.category = Category::Tempo;
  tempo.mnemonic = "Tempo";
  tempo.raw = {static_cast<std::uint8_t>(kDefaultPeriod & 0xFF),
               static_cast<std::uint8_t>((kDefaultPeriod >> 8) & 0xFF), 0};
  tempo.operand = kDefaultPeriod;
  track0.push_back(tempo);

  Event reverbOn;
  reverbOn.tick = 0;
  reverbOn.opcode = 0xC2;
  reverbOn.category = Category::Control;
  reverbOn.mnemonic = "ReverbOn";
  track0.push_back(reverbOn);

  Event reverbDepth;
  reverbDepth.tick = 0;
  reverbDepth.opcode = 0xEA;
  reverbDepth.category = Category::Control;
  reverbDepth.mnemonic = "ReverbDepth";
  reverbDepth.operand = 10240;
  reverbDepth.raw = {0x00, 0x28, 0};
  track0.push_back(reverbDepth);

  Event program;
  program.tick = 0;
  program.opcode = 0xA1;
  program.category = Category::Control;
  program.mnemonic = "ProgramChange";
  program.operand = std::clamp(defaultProgram, 0, 127);
  program.raw[0] = static_cast<std::uint8_t>(program.operand & 0xFF);
  track0.push_back(program);

  return seq;
}

NewSongDialog::NewSongDialog(const Theme& theme, QWidget* parent) : QDialog(parent) {
  theme_ = theme;
  setWindowTitle(QString::fromStdString(akseq::loc::tr("newsong.title")));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(380);

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* dialogTitle = new QLabel(QString::fromStdString(akseq::loc::tr("newsong.title")), this);
  dialogTitle->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(dialogTitle);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  topRow->addWidget(closeBtn);

  column->addLayout(topRow);

  auto* form = new QFormLayout();
  form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  // EVERY DRIVER, FROM THE REGISTRY. Not a hardcoded pair: the registry is where "all drivers listed will
  // be 'future' except for FF7" lives, and a dialog with its own list would drift from it.
  driver_ = new QComboBox(this);
  // NAMED FOR THE CHECK THAT READS IT: `--selftest-ui` builds this dialog and asserts every item's text and
  // data key in order, which is only possible by finding the combo (the Song List's and the MIDI import's
  // have carried names for the same reason).
  driver_->setObjectName(QStringLiteral("newSongDriverCombo"));
  int currentIndex = 0;
  int index = 0;
  for (const auto& d : akseq::config::drivers()) {
    // `title` is a CATALOGUE KEY, not the display name — the registry is deliberately toolkit- and
    // language-neutral, so the key is what travels and the catalog resolves it. It is resolved HERE now:
    // the label used to strip the "driver.title." prefix and show the key, and the status was a hardcoded
    // English suffix ("— current"/"— future"). Both are the catalog's own words this time, exactly as the
    // Win32 shell composed them (`tr(title) + "   " + tr(status)`, app/main.cpp:3304-3306).
    //
    // THE SYSTEM COMES BEFORE THE GAME (the user, 2026-11-08): "SFC/SNES - FINAL FANTASY IV". The shared
    // helper composes it, and the list order is the registry's own — release order — so this dialog shows
    // the same sequence as the four output-target pickers.
    const QString label = driverPickerLabel(d);
    const QString status =
        QString::fromStdString(akseq::loc::tr(akseq::config::driverStatusKey(d.status)));
    // The status is part of the label, so an unplayable driver cannot be selected by accident — a driver
    // that is a roadmap entry must not look like a working choice.
    driver_->addItem(QStringLiteral("%1   %2").arg(label, status));
    driver_->setItemData(index, QString::fromLatin1(d.id.data(), static_cast<int>(d.id.size())),
                         Qt::UserRole);
    if (d.id == akseq::config::defaultDriver().id) currentIndex = index;
    ++index;
  }
  driver_->setCurrentIndex(currentIndex);
  // The Win32 label was its own hardcoded literal too ("Output music system driver:", :3288).
  form->addRow(QString::fromStdString(akseq::loc::tr("newsong.driver")), driver_);

  tracks_ = new QSpinBox(this);
  tracks_->setRange(1, 64);
  tracks_->setValue(kDefaultTracks);
  form->addRow(QString::fromStdString(akseq::loc::tr("newsong.tracks")), tracks_);
  column->addLayout(form);

  driverNote_ = new QLabel(this);
  driverNote_->setWordWrap(true);
  column->addWidget(driverNote_);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  // NO qtbase_ja TRANSLATOR IS LOADED, so Qt's own standard-button text stays English. The catalog holds
  // the words (`dialog.ok`, `dialog.cancel`) and every other dialog applies them the same way.
  buttons->button(QDialogButtonBox::Ok)->setText(QString::fromStdString(akseq::loc::tr("dialog.ok")));
  buttons->button(QDialogButtonBox::Cancel)->setText(QString::fromStdString(akseq::loc::tr("dialog.cancel")));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  // The note follows the selection, so "future" explains itself rather than needing the documentation.
  connect(driver_, &QComboBox::currentIndexChanged, this, [this]() {
    const int i = driver_->currentIndex();
    const auto& all = akseq::config::drivers();
    if (i < 0 || i >= static_cast<int>(all.size())) {
      driverNote_->setText(QString());
      return;
    }
    const auto& d = all[static_cast<std::size_t>(i)];
    const int channels = d.budget.channels;
    // Both notes come from the catalog. These are this dialog's own English — the Win32 dialog had
    // neither, it carried a hardcoded note about track counts instead — so they were keys no earlier
    // shell needed. `driver.alloc.*` does not fit: it names the allocation RULE, which this note says is
    // not implemented, and reusing it would claim the opposite of what the sentence says.
    const std::string version(akseq::config::akaoVersionName(d.akaoVersion));
    driverNote_->setText(
        d.status == akseq::config::DriverStatus::Current
            ? QString::fromStdString(akseq::loc::tr(
                  "newsong.driver.playable",
                  {{"channels", std::to_string(channels)}, {"version", version}}))
            : QString::fromStdString(akseq::loc::tr(
                  "newsong.driver.roadmap", {{"channels", std::to_string(channels)}})));
  });
  // Trigger the initial note.
  emit driver_->currentIndexChanged(driver_->currentIndex());

  setStyleSheet(theme_.dialogStyleSheet());
}

std::string NewSongDialog::driverId() const {
  // Not `data`: QObject has a `data()` member, so a local of that name hides it (C4458) and reads to the
  // next person as if the widget's own function were being called.
  const QVariant current = driver_->currentData(Qt::UserRole);
  return current.toString().toStdString();
}

int NewSongDialog::trackCount() const { return tracks_->value(); }

QString NewSongDialog::summary() const {
  return QStringLiteral("driver=%1 tracks=%2").arg(QString::fromStdString(driverId())).arg(trackCount());
}

void NewSongDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
