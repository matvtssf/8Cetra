#include "lfo_picker.h"

#include "akseq/loc/loc.h"
#include "akseq/play/lfo_forms.h"

#include <QApplication>
#include <QDialog>
#include <QGridLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <string>

namespace akseq::ui {

namespace {

// The form's loop as a path in `area`, plus whether the form is one this build carries. One implementation, used
// by the button, the dialog cells and the check render.
QPainterPath formPath(int form, const QRectF& area) {
  QPainterPath path;
  const akseq::play::LfoForm* shape = akseq::play::lfoForm(static_cast<unsigned>(form));
  const bool usable = shape != nullptr && shape->count > 3 && shape->values != nullptr;
  const double midY = area.center().y();
  const double halfH = area.height() * 0.42;
  if (!usable) {
    path.moveTo(area.left(), midY);
    path.lineTo(area.right(), midY);
    return path;
  }
  const std::size_t loopLength = shape->count - 3 - shape->loopStart;
  if (loopLength == 0) return path;
  const int points = 128;
  for (int i = 0; i <= points; ++i) {
    const double t = static_cast<double>(i) / points;
    const auto step = static_cast<std::uint32_t>(
        shape->loopStart + static_cast<std::size_t>(t * static_cast<double>(loopLength - 1) + 0.5));
    const double norm = std::clamp(static_cast<double>(shape->value(step)) / 32768.0, -1.0, 1.0);
    const QPointF point(area.left() + t * area.width(), midY - norm * halfH);
    if (i == 0) {
      path.moveTo(point);
    } else {
      path.lineTo(point);
    }
  }
  return path;
}

bool formUsable(int form) {
  const akseq::play::LfoForm* shape = akseq::play::lfoForm(static_cast<unsigned>(form));
  return shape != nullptr && shape->count > 3 && shape->values != nullptr;
}

// One cell of the modal: the rendered shape, its index number in the corner, click to choose.
class LfoFormCell : public QWidget {
  Q_OBJECT

 public:
  LfoFormCell(int form, const Theme& theme, bool selected, QWidget* parent)
      : QWidget(parent), form_(form), theme_(theme), selected_(selected) {
    setMinimumSize(84, 56);
    setCursor(Qt::PointingHandCursor);
    setToolTip(QString::fromStdString(akseq::loc::tr("effect.edit.formPickerTitle")) +
               QStringLiteral(" %1").arg(form));
  }
  [[nodiscard]] int form() const noexcept { return form_; }
  void setHot(bool hot) {
    if (hot_ == hot) return;
    hot_ = hot;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF cell = QRectF(rect()).adjusted(1, 1, -1, -1);
    QColor bg = selected_ ? theme_.controlBgPressed : (hot_ ? theme_.controlBgHover : theme_.controlBg);
    p.setPen(QPen(selected_ ? theme_.accent : theme_.border, selected_ ? 1.6 : 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(cell, 5.0, 5.0);
    const QRectF plot = cell.adjusted(6, 8, -6, -8);
    const bool usable = formUsable(form_);
    if (!usable) {
      // A form this build does not carry says so with a dashed flat line, never an invented shape.
      p.setPen(QPen(theme_.textFaint, 1.0, Qt::DashLine));
      p.drawLine(QPointF(plot.left(), plot.center().y()), QPointF(plot.right(), plot.center().y()));
    } else {
      p.setPen(QPen(theme_.effectPan, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      p.setBrush(Qt::NoBrush);
      p.drawPath(formPath(form_, plot));
    }
    // THE INDEX IN THE CORNER - what the user asked to see.
    p.setFont(theme_.uiFont(-3, true));
    p.setPen(usable ? theme_.textPrimary : theme_.textFaint);
    p.drawText(cell.adjusted(4, 1, -4, -1), Qt::AlignLeft | Qt::AlignTop, QString::number(form_));
  }
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      emit clicked(form_);
      auto* dialog = qobject_cast<QDialog*>(window());
      if (dialog != nullptr) dialog->accept();
      return;
    }
    QWidget::mousePressEvent(event);
  }
  void enterEvent(QEnterEvent* /*event*/) override { setHot(true); }
  void leaveEvent(QEvent* /*event*/) override { setHot(false); }
 signals:
  void clicked(int form);

 private:
  int form_ = 0;
  Theme theme_ = Theme::dark();
  bool selected_ = false;
  bool hot_ = false;
};

}  // namespace

void paintLfoForm(QPainter& painter, int form, const QRectF& area, const Theme& theme, bool hot) {
  if (formUsable(form)) {
    painter.setPen(QPen(hot ? theme.accentHover : theme.effectPan, 1.4, Qt::SolidLine, Qt::RoundCap,
                        Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(formPath(form, area));
  } else {
    painter.setPen(QPen(theme.textFaint, 1.0, Qt::DashLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawLine(QPointF(area.left(), area.center().y()), QPointF(area.right(), area.center().y()));
  }
}

// The modal: a small grid of rendered forms. It is a QDialog (exec'd by the button) and it lists EVERY form the
// driver's table carries, with the current one highlighted.
class LfoPickerDialog : public QDialog {
  Q_OBJECT

 public:
  LfoPickerDialog(int currentForm, const Theme& theme, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QString::fromStdString(akseq::loc::tr("effect.edit.formPickerTitle")));
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
    // THE SHARED DIALOG SHEET, because this modal had none. Its body and the gaps between the cells fell
    // through to the shell's global `QWidget { background: @window; }` and were painted windowBg #0e1015 -
    // the 18% near-black measured around the 16 control-faced cells before this line. The cells paint their
    // own faces, so the sheet changes nothing about them; it gives the surrounding surface the theme's
    // dialog panel instead of the shell's darkest one.
    setStyleSheet(theme.dialogStyleSheet());
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);
    auto* grid = new QGridLayout();
    grid->setSpacing(4);
    constexpr int kColumns = 4;
    for (int form = 0; form < kLfoFormCount; ++form) {
      auto* cell = new LfoFormCell(form, theme, form == currentForm, this);
      connect(cell, &LfoFormCell::clicked, this, [this](int form) {
        chosen_ = form;
        accept();
      });
      grid->addWidget(cell, form / kColumns, form % kColumns);
      ++entries_;
    }
    layout->addLayout(grid);
    adjustSize();
  }
  [[nodiscard]] int chosenForm() const noexcept { return chosen_; }
  [[nodiscard]] int entryCount() const noexcept { return entries_; }

 private:
  int chosen_ = -1;
  int entries_ = 0;
};

LfoShapeButton::LfoShapeButton(QWidget* parent) : QAbstractButton(parent) {
  setMinimumSize(58, 20);
  setMaximumHeight(24);
  setCursor(Qt::PointingHandCursor);
  setToolTip(QString::fromStdString(akseq::loc::tr("effect.edit.formPickerTitle")));
}

void LfoShapeButton::setTheme(const Theme& theme) {
  theme_ = theme;
  setFont(theme_.uiFont(-3));
  update();
}

void LfoShapeButton::setForm(int form) {
  form_ = form & 0x0F;
  update();
}

void LfoShapeButton::paintEvent(QPaintEvent* /*event*/) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  p.setPen(QPen(theme_.border, 1.0));
  p.setBrush(theme_.controlBg);
  p.drawRoundedRect(box, 4.5, 4.5);
  // The shape, then its index in the corner: the same two facts as a picker cell, in miniature.
  const QRectF plot = box.adjusted(4, 2, -18, -2);
  paintLfoForm(p, form_, plot, theme_, underMouse());
  p.setFont(theme_.uiFont(-3, true));
  p.setPen(theme_.textPrimary);
  p.drawText(box.adjusted(0, 0, -4, 0), Qt::AlignRight | Qt::AlignVCenter, QString::number(form_));
}

void LfoShapeButton::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QAbstractButton::mousePressEvent(event);
    return;
  }
  LfoPickerDialog dialog(form_, theme_, window());
  if (dialog.exec() == QDialog::Accepted && dialog.chosenForm() >= 0 &&
      dialog.chosenForm() != form_) {
    form_ = dialog.chosenForm();
    update();
    emit formChosen(form_);
  }
}

int LfoShapeButton::pickerEntryCountForCheck() const {
  LfoPickerDialog dialog(form_, theme_, nullptr);
  return dialog.entryCount();
}

bool writeLfoPickerDialogShotForCheck(const Theme& theme, int currentForm, const QString& path) {
  LfoPickerDialog dialog(currentForm, theme, nullptr);
  dialog.adjustSize();
  dialog.show();
  QApplication::processEvents();
  const QPixmap shot = dialog.grab();
  QApplication::processEvents();
  dialog.close();
  return !shot.isNull() && shot.save(path, "PNG");
}

QDialog* makeLfoPickerDialogForCheck(int currentForm, const Theme& theme, QWidget* parent) {
  return new LfoPickerDialog(currentForm, theme, parent);
}

QImage renderLfoFormGridForCheck(const Theme& theme, QSize cell, int columns) {
  columns = std::max(1, columns);
  const int rows = (kLfoFormCount + columns - 1) / columns;
  QImage image(columns * (cell.width() + 4) + 8, rows * (cell.height() + 4) + 8,
               QImage::Format_ARGB32_Premultiplied);
  image.fill(theme.windowBg);
  QPainter p(&image);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setFont(theme.uiFont(-3, true));
  for (int form = 0; form < kLfoFormCount; ++form) {
    const int x = 4 + (form % columns) * (cell.width() + 4);
    const int y = 4 + (form / columns) * (cell.height() + 4);
    const QRect box(x, y, cell.width(), cell.height());
    p.setPen(QPen(theme.border, 1.0));
    p.setBrush(theme.controlBg);
    p.drawRoundedRect(QRectF(box).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
    paintLfoForm(p, form, QRectF(box).adjusted(6, 10, -6, -10), theme, false);
    p.setPen(theme.textPrimary);
    p.drawText(box.adjusted(4, 1, -4, -1), Qt::AlignLeft | Qt::AlignTop, QString::number(form));
  }
  p.end();
  return image;
}

}  // namespace akseq::ui

// AUTOMOC: LfoFormCell has a signal and is defined in this .cpp, so its moc output has to be compiled into this
// translation unit (Qt's convention for Q_OBJECT in a .cpp).
#include "lfo_picker.moc"
