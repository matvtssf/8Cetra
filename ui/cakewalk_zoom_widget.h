// CakewalkZoomWidget — Cakewalk-style zoom interface for scrollbars.
//
// In the vertical scrollbar:
//   - A "-" button matching scrollbar width, right underneath the bottom of the bar (zooms out a level).
//   - A meter showing zoom level that fills in horizontally. Clicking and holding opens a vertical
//     modal with a zoom track (top "-", bottom "+", starting vertical centre). Let go to dismiss.
//   - A "+" button that zooms in a level.
//   - Buttons are perfectly square, and the meter is half the vertical size of one button.
//
// In the horizontal scrollbar:
//   - Positioned to the right of the horizontal bar, rotated -90 degrees (left "-", meter, right "+").

#pragma once

#include "theme.h"

#include <QWidget>
#include <functional>

namespace akseq::ui {

class ZoomTrackModal;

class CakewalkZoomWidget : public QWidget {
  Q_OBJECT

 public:
  explicit CakewalkZoomWidget(Qt::Orientation orientation, QWidget* parent = nullptr);
  ~CakewalkZoomWidget() override;

  void setTheme(const Theme& theme);
  [[nodiscard]] Qt::Orientation orientation() const noexcept { return orientation_; }

  void setZoomRange(double minZoom, double maxZoom);
  void setZoomQuery(std::function<double()> query);
  void setZoomStep(std::function<void(bool zoomIn)> step);
  void setZoomContinuous(std::function<void(double newZoom)> continuous);

  void triggerZoomIn();
  void triggerZoomOut();

  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

  // (The old zoomInClicked/zoomOutClicked/zoomContinuousChanged signals were emitted here and connected
  // nowhere; the shell drives zoom through its own callbacks. Removed for the signal audit -- UI-06.)

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void enterEvent(QEnterEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void hideEvent(QHideEvent* event) override;

 private:
  enum class Part : std::uint8_t { None, Minus, Meter, Plus };

  [[nodiscard]] int thickness() const;
  [[nodiscard]] QRect minusRect() const;
  [[nodiscard]] QRect meterRect() const;
  [[nodiscard]] QRect plusRect() const;
  [[nodiscard]] Part partAt(const QPoint& pt) const;
  [[nodiscard]] double currentZoom() const;
  [[nodiscard]] double zoomFillRatio() const;

  Qt::Orientation orientation_ = Qt::Vertical;
  Theme theme_ = Theme::dark();

  double minZoom_ = 0.25;
  double maxZoom_ = 4.0;
  std::function<double()> zoomQuery_;
  std::function<void(bool zoomIn)> zoomStep_;
  std::function<void(double newZoom)> zoomContinuous_;

  Part hoverPart_ = Part::None;
  Part pressedPart_ = Part::None;

  QPoint dragStartGlobalPos_;
  double dragStartZoom_ = 1.0;
  ZoomTrackModal* modal_ = nullptr;
};

}  // namespace akseq::ui
