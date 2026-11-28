#include "aram_pane.h"
#include "icons.h"

#include "akseq/loc/loc.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QResizeEvent>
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

// THE ONE BUDGET-RATIO RULE (docs/87 §3; the user's words are on the declaration). `used * 16 >= limit * 15`
// is the same comparison as `used / limit >= 0.9375` without a division, so it is exact for the integers the
// hardware declares (a 64 KiB limit is yellow from 61440 bytes, which is the "60 to 64K" the user named).
AramBudgetState aramBudgetState(long long usedBytes, long long limitBytes) noexcept {
  if (limitBytes <= 0 || usedBytes <= 0) return AramBudgetState::Normal;
  if (usedBytes > limitBytes) return AramBudgetState::OverLimit;
  return usedBytes * 16 >= limitBytes * 15 ? AramBudgetState::NearLimit : AramBudgetState::Normal;
}

AramMeter::AramMeter(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
  setMinimumHeight(18);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void AramMeter::setUsage(long long usedBytes, long long limitBytes, long long samplesBytes, long long opcodeBytes,
                         long long driverRuntimeBytes, long long echoBytes) {
  usedBytes_ = std::max<long long>(0, usedBytes);
  limitBytes_ = std::max<long long>(0, limitBytes);
  samplesBytes_ = std::max<long long>(0, samplesBytes);
  opcodeBytes_ = std::max<long long>(0, opcodeBytes);
  driverRuntimeBytes_ = std::max<long long>(0, driverRuntimeBytes);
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
  // THE DRIVER'S OWN RUNTIME, which the Songs tab has always had a row for and the pane never did. It is the
  // estimated part of the sum, and hiding it is how a reader who adds the visible columns up arrives at less
  // than the total and concludes the numbers are broken. It is a narrow column and reads 0K until something
  // measures it, which is the honest value rather than a number invented to fill the cell.
  driverCol_ = makeGroup(chipIcon(theme_.textFaint, 12), &driverVal_);
  echoCol_ = makeGroup(transportIcon(TransportIcon::Reverb, theme_.soloed, 12), &echoVal_);
  botRow->addStretch(1);
  column->addLayout(botRow);
}

void AramPane::setUsage(long long usedBytes, long long limitBytes, long long samplesBytes, long long opcodeBytes,
                        long long driverRuntimeBytes, long long echoBytes) {
  usedBytes_ = std::max<long long>(0, usedBytes);
  limitBytes_ = std::max<long long>(0, limitBytes);
  samplesBytes_ = std::max<long long>(0, samplesBytes);
  opcodeBytes_ = std::max<long long>(0, opcodeBytes);
  driverRuntimeBytes_ = std::max<long long>(0, driverRuntimeBytes);
  echoBytes_ = std::max<long long>(0, echoBytes);

  if (meter_ != nullptr) {
    meter_->setUsage(usedBytes, limitBytes, samplesBytes, opcodeBytes, driverRuntimeBytes, echoBytes);
  }
  // THE READOUT'S COLOURS (docs/87 §3; the user's example is `499K / 64K (780%)` with the 499K and the
  // 780% red, and `64K` left normal). So the USED figure and the PERCENTAGE are the two halves that turn
  // `danger` (over) or `caution` (the top 6.25% of the budget); the LIMIT is the target's own hardware and
  // never changes colour, which is why this is rich text inside one label instead of a stylesheet on the
  // whole label. `readoutPlain_` is what the report prints, so the markup never leaks into a check.
  budgetState_ = aramBudgetState(usedBytes_, limitBytes_);
  if (limitBytes_ <= 0) {
    readoutPlain_ = asK(usedBytes_);
    if (readout_ != nullptr) readout_->setText(readoutPlain_);
  } else {
    const int pct =
        static_cast<int>(std::clamp(std::round(100.0 * usedBytes_ / limitBytes_), 0.0, 999.0));
    readoutPlain_ = QStringLiteral("%1 / %2 (%3%)").arg(asK(usedBytes_)).arg(asK(limitBytes_)).arg(pct);
    if (readout_ != nullptr) {
      if (budgetState_ == AramBudgetState::Normal) {
        readout_->setText(readoutPlain_);
      } else {
        const QColor colour = budgetState_ == AramBudgetState::OverLimit ? theme_.danger : theme_.caution;
        // ONE place the state becomes a colour, so the ribbon and the Songs card cannot pick different ones.
        readout_->setText(QStringLiteral("<span style=\"color:%1;\">%2</span> / %3 (<span "
                                         "style=\"color:%1;\">%4%</span>)")
                              .arg(colour.name(), asK(usedBytes_), asK(limitBytes_))
                              .arg(pct));
      }
    }
  }
  applyBreakdown();
}

// THE BREAKDOWN DROPS ITS FOURTH CELL WHEN THE PANE IS NARROW. See the declaration in the header for why: the
// ribbon row cannot hold a two-row channel strip (384 px at the default 800 px window), a 208 px ARAM pane and
// everything else, and what Qt does with the overflow is clip the RIGHTMOST widget — the pane, i.e. the surface
// the user's report was about. Peeking at the layout only decides which of two arrangements is drawn; every
// number is still computed and handed in, and the driver's share (the estimated one, normally 0K) is the part
// that goes, into a tooltip rather than a cell.
void AramPane::resizeEvent(QResizeEvent* event) {
  QFrame::resizeEvent(event);
  applyBreakdown();
}

void AramPane::setSampleDetail(long long libraryBytes, int songArticulations, int bankArticulations,
                               int unmappedPrograms) {
  libraryBytes_ = std::max<long long>(0, libraryBytes);
  songArticulations_ = songArticulations;
  bankArticulations_ = bankArticulations;
  unmappedPrograms_ = unmappedPrograms;
  applyBreakdown();
}

void AramPane::applyBreakdown() {
  if (samplesVal_ != nullptr) samplesVal_->setText(asK(samplesBytes_));
  if (opcodesVal_ != nullptr) opcodesVal_->setText(asK(opcodeBytes_));
  if (driverVal_ != nullptr) driverVal_->setText(asK(driverRuntimeBytes_));
  if (echoVal_ != nullptr) echoVal_->setText(asK(echoBytes_));

  // FOUR CELLS OR THREE, decided from the width the pane actually has. The driver cell is the one that goes:
  // it is the estimated share and normally reads 0K, while the other three are measured quantities.
  constexpr int kFourCellWidth = 196;
  const bool roomForAll = width() >= kFourCellWidth;
  driverCellShown_ = roomForAll;
  if (driverCol_ != nullptr) driverCol_->setVisible(roomForAll);

  if (samplesCol_ != nullptr) {
    // THE SAMPLES HINT SAYS WHICH QUANTITY THE CELL IS: this song's samples, with the loaded bank's total beside
    // it, because "236 KiB of library" and "61 KiB this song uses" are the two readings of one number and the
    // user's rule is the second one.
    samplesCol_->setToolTip(text("aram.samples.hint",
                                 {{"samples", asK(samplesBytes_).toStdString()},
                                  {"articulations", std::to_string(songArticulations_)},
                                  {"library", asK(libraryBytes_).toStdString()},
                                  {"bankArticulations", std::to_string(bankArticulations_)},
                                  {"unmapped", std::to_string(unmappedPrograms_)}}));
  }
  if (opcodesCol_ != nullptr) {
    opcodesCol_->setToolTip(text("aram.opcodes.hint", {{"opcodes", asK(opcodeBytes_).toStdString()}}));
  }
  if (driverCol_ != nullptr) {
    // The tooltip exists whichever arrangement is drawn, so a hidden cell's number is still reachable.
    driverCol_->setToolTip(text("aram.driver.hint", {{"driver", asK(driverRuntimeBytes_).toStdString()}}));
  }
  // WHICH MACHINE'S EFFECT THIS IS. Only SNES/SFC engines call this unit "Echo"; PSX/PS2/N64/GC call it "Reverb".
  const bool isSnes = driverName_.contains(QLatin1String("SNES")) ||
                      driverName_.contains(QLatin1String("SFC")) ||
                      driverName_.contains(QLatin1String("S-DSP"));
  const QString effectWord = text(isSnes ? "effect.name.snes" : "effect.name.psx");
  if (meter_ != nullptr) {
    // THE READOUT'S OWN HINT: every part of the sum is named, so a reader who adds the four columns up and
    // finds them short of the total knows which part to blame rather than assuming the arithmetic is wrong.
    const QString hint = text("aram.used.hint",
                              {{"used", asK(usedBytes_).toStdString()},
                               {"limit", limitBytes_ > 0 ? asK(limitBytes_).toStdString() : std::string("unbounded")},
                               {"effect", effectWord.toStdString()}});
    meter_->setToolTip(hint);
    // THE TITLE CARRIES IT TOO, because the pane is 208 px and the title is what a reader hovers first. It is
    // the same sentence as the bar's, from the same call, so the two cannot describe different sums.
    if (title_ != nullptr) title_->setToolTip(hint);
  }
  if (echoCol_ != nullptr) {
    echoCol_->setToolTip(text(isSnes ? "aram.echo.hint" : "aram.reverb.hint",
                              {{isSnes ? "echo" : "reverb", asK(echoBytes_).toStdString()}}));
  }
}

// A LANGUAGE CHANGE reaches the pane through here. Neither `setUsage` nor `setDriverLabel` is called again by
// the switch, so the pane re-words itself from what it already holds.
void AramPane::retranslate() {
  if (title_ != nullptr && !driverName_.isEmpty()) {
    title_->setText(text("aram.title", {{"driver", driverName_.toStdString()}}));
  }
  applyBreakdown();
}

void AramPane::setDriverLabel(const QString& driverName) {
  driverName_ = driverName;
  if (title_ != nullptr) {
    title_->setText(text("aram.title", {{"driver", driverName.toStdString()}}));
  }
  applyBreakdown();
}


QString AramPane::readoutText() const {
  // THE PLAIN SENTENCE, not `QLabel::text()`: the label may carry rich text when the figures are coloured,
  // and a report that printed the markup would be evidence about the wrong thing.
  return readoutPlain_;
}
bool AramPane::driverCellVisible() const { return driverCellShown_; }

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
    // THE BREAKDOWN, BOTTOM LAYER: samples first, then opcodes, then the driver's own runtime, then echo, each
    // as its own band. A single fill would say "full" without saying what filled it, and the point of the budget
    // is to know WHAT to reduce.
    double at = 0.0;
    const double total = static_cast<double>(limitBytes_);
    const struct {
      long long bytes;
      QColor colour;
    } bands[] = {
        {samplesBytes_, theme_.accent},              // the samples: the real, measured quantity
        {opcodeBytes_, theme_.accentHover},       // the sequence itself — grows with the song
        {driverRuntimeBytes_, theme_.textFaint},  // the driver's own footprint — the estimated share
        {echoBytes_, theme_.soloed},              // the reverb delay line — grows with the echo setting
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
  // otherwise and they mean very different things. `danger` is the Theme's own hardware-limit red — the same
  // colour the VU strip's out-of-reach channel numbers use (docs/87 §3), so "over the target's limit" is one
  // idea everywhere.
  const bool over = limitBytes_ > 0 && usedBytes_ > limitBytes_;
  p.setPen(QPen(over ? theme_.danger : theme_.border, over ? 2 : 1));
  p.setBrush(Qt::NoBrush);
  p.drawRoundedRect(r, metrics::kRadiusSmall, metrics::kRadiusSmall);
}

}  // namespace akseq::ui
