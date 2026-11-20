#include "insert_dialogs.h"
#include "dialog_chrome.h"

#include "akseq/edit/song_edit.h"
#include "akseq/edit/source_control.h"  // insertSourceTempo: the dialect's own tempo command
#include "akseq/edit/source_notes.h"    // isSourceByteDocument: which model these events belong to
#include "akseq/loc/loc.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>  // `QDialogButtonBox::button()` returns one, and setText needs the complete type
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <vector>

namespace akseq::ui {

namespace {

QString text(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

QSpinBox* makeSpin(QWidget* parent, int lo, int hi, int value) {
  auto* s = new QSpinBox(parent);
  s->setRange(lo, hi);
  s->setValue(value);
  s->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  s->setFixedWidth(72);
  return s;
}

// The position field, shared by both dialogs so they cannot disagree about what "3:2:048" means — the failure
// mode being a tempo inserted one beat away from the metre change beside it.
//
// ONE LINE EDIT, "MM:BB:TTT", per the user: "Measure Beat and Tick shouldn't be 3 different fields. Can we make
// them one field and we follow the MM:BB:TTT schema?" Three spin boxes also made the dialog three rows taller
// for one value.
QLineEdit* makePositionEdit(QWidget* parent, const InsertPosition& seed) {
  auto* e = new QLineEdit(parent);
  e->setObjectName(QStringLiteral("insertPosition"));
  e->setText(seed.toString());
  e->setFixedWidth(96);
  e->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  e->setToolTip(text("insert.position.hint"));
  return e;
}

}  // namespace

QString InsertPosition::toString() const {
  return QStringLiteral("%1:%2:%3")
      .arg(measure)
      .arg(beat)
      .arg(tick, 3, 10, QLatin1Char('0'));
}

bool InsertPosition::parse(const QString& text, InsertPosition* out) {
  const QStringList parts = text.trimmed().split(QLatin1Char(':'));
  if (parts.size() != 3) return false;
  bool okM = false;
  bool okB = false;
  bool okT = false;
  const int m = parts.at(0).trimmed().toInt(&okM);
  const int b = parts.at(1).trimmed().toInt(&okB);
  const int t = parts.at(2).trimmed().toInt(&okT);
  // A NEGATIVE OR ZERO MEASURE IS REFUSED, not clamped. A position that was silently corrected would put the
  // change somewhere the user did not ask for, and they would have no way to tell.
  if (!okM || !okB || !okT || m < 1 || b < 1 || t < 0) return false;
  out->measure = m;
  out->beat = b;
  out->tick = t;
  return true;
}

int tickForPosition(const InsertPosition& position, int ticksPerBeat, int beatsPerMeasure) {
  const int tpb = std::max(1, ticksPerBeat);
  const int bpm = std::max(1, beatsPerMeasure);
  // Measure and beat are 1-based, so the first bar is offset 0 — `(measure - 1)`, not `measure`.
  return ((std::max(1, position.measure) - 1) * bpm + (std::max(1, position.beat) - 1)) * tpb +
         std::max(0, position.tick);
}

InsertTempoDialog::InsertTempoDialog(const Theme& theme, int ticksPerBeat, int beatsPerMeasure,
                                     double currentBpm, const InsertPosition& seed, QWidget* parent)
    : QDialog(parent), theme_(theme), ticksPerBeat_(ticksPerBeat), beatsPerMeasure_(beatsPerMeasure) {
  setWindowTitle(text("insert.tempo.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(360);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* dialogTitle = new QLabel(text("insert.tempo.title"), this);
  dialogTitle->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(dialogTitle);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  topRow->addWidget(closeBtn);

  column->addLayout(topRow);

  auto* form = new QFormLayout();
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);

  at_ = makePositionEdit(this, seed);
  seed_ = seed;
  form->addRow(text("insert.position"), at_);

  bpm_ = new QSpinBox(this);
  bpm_->setRange(20, 400);
  bpm_->setValue(static_cast<int>(currentBpm > 0.0 ? currentBpm + 0.5 : 120.0));
  bpm_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  bpm_->setFixedWidth(72);
  form->addRow(text("insert.tempo.bpm"), bpm_);

  column->addLayout(form);

  auto* note = new QLabel(text("insert.tempo.constant"), this);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("dialogNote"));
  column->addWidget(note);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);
  okBtn->setText(text("dialog.ok"));
  okBtn->setObjectName(QStringLiteral("primaryButton"));
  okBtn->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void InsertTempoDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

InsertPosition InsertTempoDialog::position() const {
  // The typed value when it parses, the SEED when it does not. A malformed position does not silently become
  // bar 1: falling back to what the dialog opened on keeps the edit where the user was looking, and `summary()`
  // reports the value actually used so a check can see it.
  InsertPosition p;
  return InsertPosition::parse(at_->text(), &p) ? p : seed_;
}

double InsertTempoDialog::bpm() const { return static_cast<double>(bpm_->value()); }

QString InsertTempoDialog::summary() const {
  const InsertPosition p = position();
  return QStringLiteral("tempo %1 bpm at %2:%3:%4 (tick %5)")
      .arg(bpm())
      .arg(p.measure)
      .arg(p.beat)
      .arg(p.tick)
      .arg(tickForPosition(p, ticksPerBeat_, beatsPerMeasure_));
}

InsertMeterDialog::InsertMeterDialog(const Theme& theme, int ticksPerBeat, int beatsPerMeasure, int numerator,
                                     int denominator, const InsertPosition& seed, QWidget* parent)
    : QDialog(parent), theme_(theme), ticksPerBeat_(ticksPerBeat), beatsPerMeasure_(beatsPerMeasure) {
  setWindowTitle(text("insert.meter.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(360);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* dialogTitle = new QLabel(text("insert.meter.title"), this);
  dialogTitle->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(dialogTitle);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  topRow->addWidget(closeBtn);

  column->addLayout(topRow);

  auto* form = new QFormLayout();
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);

  measure_ = new QLineEdit(this);
  measure_->setObjectName(QStringLiteral("insertMeasure"));
  measure_->setFixedWidth(96);
  measure_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  QString measureText;
  measureText.setNum(std::max(1, seed.measure));
  measure_->setText(measureText);
  measure_->setToolTip(text("insert.measure.hint"));
  form->addRow(text("insert.measure"), measure_);

  form->addRow(QString(), new QWidget(this));

  numerator_ = makeSpin(this, 1, 32, numerator > 0 ? numerator : 4);
  denominator_ = makeSpin(this, 1, 64, denominator > 0 ? denominator : 4);
  form->addRow(text("insert.meter.beats"), numerator_);
  form->addRow(text("insert.meter.unit"), denominator_);

  column->addLayout(form);

  auto* note = new QLabel(text("insert.meter.note"), this);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("dialogNote"));
  column->addWidget(note);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);
  okBtn->setText(text("dialog.ok"));
  okBtn->setObjectName(QStringLiteral("primaryButton"));
  okBtn->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void InsertMeterDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

InsertPosition InsertMeterDialog::position() const {
  // BEAT AND TICK ARE ALWAYS THE TOP OF THE BAR, which is the only place a metre change can take effect. The
  // dialog no longer offers them, so there is nothing to read back.
  InsertPosition p;
  p.measure = measure_->text().toInt();
  if (p.measure < 1) p.measure = 1;  // a blank or malformed field means bar 1 rather than bar 0
  p.beat = 1;
  p.tick = 0;
  return p;
}
int InsertMeterDialog::numerator() const { return numerator_->value(); }
int InsertMeterDialog::denominator() const { return denominator_->value(); }

QString InsertMeterDialog::summary() const {
  const InsertPosition p = position();
  return QStringLiteral("metre %1/%2 at %3:%4:%5 (tick %6)")
      .arg(numerator())
      .arg(denominator())
      .arg(p.measure)
      .arg(p.beat)
      .arg(p.tick)
      .arg(tickForPosition(p, ticksPerBeat_, beatsPerMeasure_));
}

namespace {

// WHERE A CONTROL EVENT GOES IN A TRACK'S EVENT LIST, which is ordered by tick. Found by scanning for the
// first event LATER than the target, and inserting before it — so the new event lands in tick order and the
// events after it keep their order. Inserting at the end whenever the tick is past the last event is the same
// rule with the sentinel on the other side.
//
// This is the part that is easy to get wrong and impossible to see: `insertControlEventBytes` places the bytes
// before the index it is GIVEN, so passing "the last event" for a mid-song tick would put a tempo change at the
// end of the track while its tick said bar 3.
std::size_t indexForTick(const akseq::codec::akao::Sequence& seq, std::size_t track, int tick) {
  const auto& events = seq.tracks[track].events;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].tick > tick) return i;
  }
  return events.size();
}

InsertOutcome fromEdit(const akseq::edit::Result<akseq::edit::NoteEdit>& r, int tick, std::string label,
                       const char* what) {
  InsertOutcome out;
  out.tick = tick;
  out.label = std::move(label);
  if (!r.ok()) {
    out.detail = std::string(what) + ": " + r.error.detail;
    return out;
  }
  out.ok = true;
  out.eventIndex = r.value.eventIndex;
  return out;
}

}  // namespace

InsertOutcome insertTempoEvent(akseq::codec::akao::Sequence& seq, int tick, double bpm) {
  InsertOutcome out;
  out.tick = tick;
  if (seq.tracks.empty()) {
    out.detail = "insertTempoEvent: the sequence has no tracks";
    return out;
  }
  // A SOURCE-BYTE DOCUMENT: the tempo is the DIALECT's own command (N-SPC's vcmd at base + $08, measured law
  // BPM = 625 * operand / 256), not an AKAO 0xE8. Writing an AKAO opcode into this model would be a foreign
  // command the writer cannot re-emit; the dialect command both plays and exports.
  if (akseq::edit::isSourceByteDocument(seq)) {
    auto inserted = akseq::edit::insertSourceTempo(seq, 0, tick, bpm);
    if (!inserted.ok()) {
      out.detail = inserted.detail;
      return out;
    }
    out.ok = true;
    out.eventIndex = inserted.eventIndex;
    out.tick = inserted.tick;
    out.label = akseq::loc::tr("undo.label.tempoInsert",
                               {{"bpm", std::to_string(static_cast<int>(bpm + 0.5))}});
    return out;
  }
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  const std::uint16_t period = akseq::edit::periodForBpm(bpm, ppqn);
  if (period == 0) {
    out.detail = "insertTempoEvent: " + std::to_string(bpm) + " BPM cannot be expressed at this resolution";
    return out;
  }
  // THE OPERAND IS LITTLE-ENDIAN, because that is how `setTempo` reads it back (`raw[0] | raw[1] << 8`). A
  // big-endian write would produce an event that looks right in a hex dump and plays at the wrong tempo.
  const std::uint8_t operands[2] = {static_cast<std::uint8_t>(period & 0xFF),
                                    static_cast<std::uint8_t>((period >> 8) & 0xFF)};
  const std::size_t index = indexForTick(seq, 0, tick);
  std::vector<akseq::edit::Shift> shifts;
  auto r = akseq::edit::insertControlEventBytes(seq, 0, index, 0xE8, operands, "Tempo", &shifts);
  // THE UNDO LABEL IS USER-VISIBLE TEXT: `applyModelChange` shows it inside `status.undid`/`status.redid`
  // ("{label} を元に戻しました"), so a literal here produced a half-English sentence in Japanese mode — the
  // same defect class docs/21 Part II §10.4 records for the other undo labels.
  out = fromEdit(r, tick,
                 akseq::loc::tr("undo.label.tempoInsert",
                                {{"bpm", std::to_string(static_cast<int>(bpm + 0.5))}}),
                 "insertTempoEvent");
  out.tick = tick;
  // The tick of the event we just wrote, which is what the status line should report. Read back rather than
  // assumed: `insertControlEventBytes` shifts offsets, and a silent mismatch here would be a lie about where
  // the change landed.
  if (out.ok && seq.tracks[0].events.size() > out.eventIndex) {
    out.tick = seq.tracks[0].events[out.eventIndex].tick;
  }
  return out;
}

InsertOutcome insertMeterEvent(akseq::codec::akao::Sequence& seq, int tick, int numerator, int denominator,
                               int ppqn) {
  InsertOutcome out;
  out.tick = tick;
  if (seq.tracks.empty()) {
    out.detail = "insertMeterEvent: the sequence has no tracks";
    return out;
  }
  if (numerator <= 0 || numerator > 255 || denominator <= 0) {
    out.detail = "insertMeterEvent: bad metre";
    return out;
  }
  // A SOURCE-BYTE DOCUMENT: these drivers have no time-signature command at all (the N-SPC, Neverland and
  // 2A03 streams only advance a tick clock), so the bar grid a metre change would feed does not exist in the
  // model. Said by name rather than attempted as an AKAO 0xFD, which the source stream would reject.
  if (akseq::edit::isSourceByteDocument(seq)) {
    out.detail =
        "this driver's own stream has no time-signature command, so a metre change cannot be written into it";
    return out;
  }
  const int whole = (ppqn > 0 ? ppqn : 48) * 4;
  if (whole % denominator != 0) {
    // THE ARITHMETIC, not a policy: `ticksPerBeat` is `ppqn * 4 / denominator` and has to be a whole number, so
    // a denominator of 5 or 7 cannot be expressed at all. The dialog says so too.
    out.detail = "insertMeterEvent: " + std::to_string(numerator) + "/" + std::to_string(denominator) +
                 " is not expressible at this resolution";
    return out;
  }
  const int ticksPerBeat = whole / denominator;
  if (ticksPerBeat <= 0 || ticksPerBeat > 255) {
    out.detail = "insertMeterEvent: ticksPerBeat does not fit in the operand byte";
    return out;
  }
  // THE OPERAND ORDER IS (ticksPerBeat, numerator), which is what `setTimeSignature` writes and reads. Two
  // bytes, so the event is the same width as the one it sits beside and the timeline does not move.
  const std::uint8_t operands[2] = {static_cast<std::uint8_t>(ticksPerBeat),
                                    static_cast<std::uint8_t>(numerator)};
  const std::size_t index = indexForTick(seq, 0, tick);
  std::vector<akseq::edit::Shift> shifts;
  auto r = akseq::edit::insertControlEventBytes(seq, 0, index, 0xFD, operands, "TimeSignature", &shifts);
  out = fromEdit(r, tick,
                 akseq::loc::tr("undo.label.meterInsert", {{"beats", std::to_string(numerator)},
                                                          {"unit", std::to_string(denominator)}}),
                 "insertMeterEvent");
  out.tick = tick;
  if (out.ok && seq.tracks[0].events.size() > out.eventIndex) {
    out.tick = seq.tracks[0].events[out.eventIndex].tick;
  }
  return out;
}

}  // namespace akseq::ui
