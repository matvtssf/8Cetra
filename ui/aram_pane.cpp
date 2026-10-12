#include "aram_pane.h"
#include "icons.h"

#include "akseq/loc/loc.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace akseq::ui {

namespace {

QString text(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

// The same bridge WITH SUBSTITUTIONS. Two overloads rather than one so a call site reads like the sentence
// it produces, and the named placeholders stay visible at the point of use (docs/07 §7.3).
QString text(const char* key, std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

// "512K" / "64K". KiB, because that is what the hardware figures mean — the user said "64K" and "512K" and both
// are 1024-based. A value under a kilobyte shows in bytes so a tiny song does not read as "0K".
//
// ROUNDED TO NEAREST so the breakdown adds up to the readout above it. Flooring each part independently made the
// three printed parts sum to less than their own total (471 + 5 + 9 = 485 under a readout of 486), because each
// floor threw away its own fraction. `song_panel.cpp`'s `kib` is rounded the same way, so the ribbon and the
// Songs tab cannot print the same quantity two different ways.
QString asK(long long bytes) {
  if (bytes < 0) bytes = 0;
  if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
  return QStringLiteral("%1K").arg((bytes + 512) / 1024);
}

}  // namespace

AramMeter::AramMeter(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
  setMinimumHeight(18);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void AramMeter::setUsage(long long usedBytes, long long limitBytes, long long bankBytes, long long opcodeBytes,
                         long long echoBytes) {
  usedBytes_ = std::max<long long>(0, usedBytes);
  limitBytes_ = std::max<long long>(0, limitBytes);
  bankBytes_ = std::max<long long>(0, bankBytes);
  opcodeBytes_ = std::max<long long>(0, opcodeBytes);
  echoBytes_ = std::max<long long>(0, echoBytes);
  update();
}

double AramMeter::fraction() const {
  if (limitBytes_ <= 0) return 0.0;
  return std::clamp(static_cast<double>(usedBytes_) / static_cast<double>(limitBytes_), 0.0, 1.0);
}

AramPane::AramPane(const Theme& theme, QWidget* parent) : QFrame(parent), theme_(theme) {
  setObjectName(QStringLiteral("aramPane"));
  auto* column = new QVBoxLayout(this);
  // Tight: the ribbon is a fixed height and this pane shares it. 2px between rows is enough to separate the
  // label from the bar without spending height the transport needs.
  column->setContentsMargins(8, 3, 8, 3);
  column->setSpacing(2);

  auto* head = new QHBoxLayout();
  head->setContentsMargins(0, 0, 0, 0);
  head->setSpacing(4);
  title_ = new QLabel(this);
  title_->setObjectName(QStringLiteral("aramTitle"));
  head->addWidget(title_);
  head->addStretch(1);
  readout_ = new QLabel(this);
  readout_->setObjectName(QStringLiteral("aramReadout"));
  readout_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  head->addWidget(readout_);
  column->addLayout(head);

  meter_ = new AramMeter(theme_, this);
  column->addWidget(meter_);

  // Condensed row with designated shared icons for samples, opcodes, and echo/reverb
  auto* botRow = new QHBoxLayout();
  botRow->setContentsMargins(0, 0, 0, 0);
  botRow->setSpacing(8);

  auto makeGroup = [this, botRow](const QIcon& icon, QLabel** valOut) {
    auto* cell = new QWidget(this);
    auto* row = new QHBoxLayout(cell);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(2);

    auto* ic = new QLabel(cell);
    ic->setFixedSize(12, 12);
    ic->setPixmap(icon.pixmap(12, 12));
    row->addWidget(ic, 0, Qt::AlignVCenter);

    auto* val = new QLabel(cell);
    val->setObjectName(QStringLiteral("aramValue"));
    QFont f = val->font();
    f.setPixelSize(9);
    val->setFont(f);
    val->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
    row->addWidget(val, 0, Qt::AlignVCenter);

    botRow->addWidget(cell);
    *valOut = val;
    return cell;
  };

  samplesCol_ = makeGroup(sidebarIcon(SidebarIcon::Samples, theme_.accent, 12), &samplesVal_);
  opcodesCol_ = makeGroup(chipIcon(theme_.accentHover, 12), &opcodesVal_);
  echoCol_ = makeGroup(transportIcon(TransportIcon::Reverb, theme_.soloed, 12), &echoVal_);
  botRow->addStretch(1);
  column->addLayout(botRow);
}

void AramPane::setUsage(long long usedBytes, long long limitBytes, long long bankBytes, long long opcodeBytes,
                        long long echoBytes) {
  usedBytes_ = std::max<long long>(0, usedBytes);
  limitBytes_ = std::max<long long>(0, limitBytes);
  bankBytes_ = std::max<long long>(0, bankBytes);
  opcodeBytes_ = std::max<long long>(0, opcodeBytes);
  echoBytes_ = std::max<long long>(0, echoBytes);

  if (meter_ != nullptr) meter_->setUsage(usedBytes, limitBytes, bankBytes, opcodeBytes, echoBytes);
  if (readout_ != nullptr) {
    const int pct = limitBytes_ > 0
                        ? static_cast<int>(std::clamp(std::round(100.0 * usedBytes_ / limitBytes_), 0.0, 999.0))
                        : 0;
    readout_->setText(QStringLiteral("%1 / %2 (%3%)")
                          .arg(asK(usedBytes_))
                          .arg(asK(limitBytes_))
                          .arg(pct));
  }
  applyBreakdown();
  applyTargetOnlyNote();
}

void AramPane::applyBreakdown() {
  if (samplesVal_ != nullptr) samplesVal_->setText(asK(bankBytes_));
  if (opcodesVal_ != nullptr) opcodesVal_->setText(asK(opcodeBytes_));
  if (echoVal_ != nullptr) echoVal_->setText(asK(echoBytes_));

  if (samplesCol_ != nullptr) {
    samplesCol_->setToolTip(text("aram.samples.hint", {{"samples", asK(bankBytes_).toStdString()}}));
  }
  if (opcodesCol_ != nullptr) {
    opcodesCol_->setToolTip(text("aram.opcodes.hint", {{"opcodes", asK(opcodeBytes_).toStdString()}}));
  }
  if (echoCol_ != nullptr) {
    const bool isPsx = driverName_ == QLatin1String("PSX");
    echoCol_->setToolTip(text(isPsx ? "aram.reverb.hint" : "aram.echo.hint",
                              {{isPsx ? "reverb" : "echo", asK(echoBytes_).toStdString()}}));
  }
}

// A LANGUAGE CHANGE reaches the pane through here. Neither `setUsage` nor `setDriverLabel` is called again by
// the switch, so the pane re-words itself from what it already holds.
void AramPane::retranslate() {
  if (title_ != nullptr && !driverName_.isEmpty()) {
    title_->setText(text("aram.title", {{"driver", driverName_.toStdString()}}));
  }
  applyTargetOnlyNote();
  applyBreakdown();
}

void AramPane::setDriverLabel(const QString& driverName) {
  driverName_ = driverName;
  if (title_ != nullptr) {
    title_->setText(text("aram.title", {{"driver", driverName.toStdString()}}));
  }
  applyTargetOnlyNote();
}

// WHOSE BUDGET IS THIS? A one-line answer, shown when it is NOT the song's own.
//
// The user reported the symptom directly: on a Super Famicom song the pane read "11 KiB / 512 KiB" and
// "ARAM PSX", and they asked "these y is the ram budget 512KB? Am I missing something?" They were not
// missing anything -- 512 KiB is the FF7 TARGET's sample RAM, and 64 KiB is the Super Famicom's. The pane
// describes the EDITING TARGET, which is a defensible choice (that is the hardware the converted song is
// sized against) but only if it SAYS so. It did not, so on a source song it read as a fact about the source.
//
// The note appears exactly when a bank has NOT been loaded from the song's own source, because that is when
// the number is furthest from what the user expects: a source bank contributes its own bytes to `samples`,
// and with none loaded the figure is target bookkeeping alone.
//
// IT DOES NOT DECIDE THE PRODUCT QUESTION, and is not offered as deciding it. Whether the pane should show
// the source budget, the target budget, or both is a choice for the user; this only stops the existing pane
// from asserting something it does not mean.
void AramPane::applyTargetOnlyNote() {
  if (title_ == nullptr) return;
  const bool noSourceBank = bankBytes_ == 0;
  if (!noSourceBank || driverName_.isEmpty()) {
    // The tooltip is the pane's existing one, restored rather than left as the note.
    title_->setToolTip(QString());
    return;
  }
  title_->setToolTip(text("aram.targetOnly", {{"driver", driverName_.toStdString()}}));
}

QString AramPane::readoutText() const { return readout_ == nullptr ? QString() : readout_->text(); }

void AramMeter::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  if (r.width() <= 2.0 || r.height() <= 2.0) return;

  // THE TROUGH, with a rim so it reads as a slot rather than as a painted line — the same idiom the transport's
  // progress bar uses, so the two meters in the ribbon look like the same instrument.
  p.setPen(QPen(theme_.border, 1));
  p.setBrush(theme_.windowBg);
  p.drawRoundedRect(r, metrics::kRadiusSmall, metrics::kRadiusSmall);

  const QRectF inner = r.adjusted(1.5, 1.5, -1.5, -1.5);
  if (limitBytes_ > 0) {
    // THE BREAKDOWN, BOTTOM LAYER: samples first, then opcodes, then echo, each as its own band. A single fill
    // would say "full" without saying what filled it, and the point of the budget is to know WHAT to reduce.
    double at = 0.0;
    const double total = static_cast<double>(limitBytes_);
    const struct {
      long long bytes;
      QColor colour;
    } bands[] = {
        {bankBytes_, theme_.accent},         // the samples: the real, measured quantity
        {opcodeBytes_, theme_.accentHover},  // the sequence itself — grows with the song
        {echoBytes_, theme_.soloed},         // the reverb delay line — grows with the echo setting
    };
    QRectF fill = inner;
    for (const auto& band : bands) {
      if (band.bytes <= 0) continue;
      const double w = inner.width() * std::min(1.0, static_cast<double>(band.bytes) / total);
      if (w <= 0.0) continue;
      QRectF seg(inner.left() + at, inner.top(), w, inner.height());
      // Clipped to what is left, so a song over budget cannot draw past its own bar.
      seg.setWidth(std::min(seg.width(), inner.right() - seg.left()));
      if (seg.width() > 0.0) {
        p.setPen(Qt::NoPen);
        p.setBrush(band.colour);
        p.drawRect(seg);
      }
      at += w;
      if (at >= inner.width()) break;
    }
  }

  // THE LIMIT MARK, drawn AFTER the fill so it stays visible on a full bar. This is the "indicator" the user
  // asked for: it is where 64K or 512K falls, so the fill can be read against it at a glance. It sits at the
  // right edge because the bar is scaled TO the limit — the mark is what says "this is the end of the budget",
  // and a bar that overran it would be the over-budget case.
  if (limitBytes_ > 0) {
    p.setPen(QPen(theme_.textFaint, 1, Qt::DashLine));
    p.drawLine(QPointF(inner.right() - 0.5, inner.top()), QPointF(inner.right() - 0.5, inner.bottom()));
  }

  // OVER BUDGET is stated in colour on the rim, because a full bar and an over-budget bar look identical
  // otherwise and they mean very different things. `warning` is the theme's own alarm colour — the palette has
  // no separate "danger", and inventing a literal here would break the one-Theme rule.
  const bool over = limitBytes_ > 0 && usedBytes_ > limitBytes_;
  p.setPen(QPen(over ? theme_.warning : theme_.border, over ? 2 : 1));
  p.setBrush(Qt::NoBrush);
  p.drawRoundedRect(r, metrics::kRadiusSmall, metrics::kRadiusSmall);
}

}  // namespace akseq::ui
