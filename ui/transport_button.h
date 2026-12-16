#pragma once

#include "icons.h"
#include "theme.h"

#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>

#include <algorithm>
#include <functional>
#include <utility>

namespace akseq::ui {

class TransportButton : public QToolButton {
 public:
  enum class VisualState {
    Normal,
    Active,
    ActiveAlt,
  };

  TransportButton(TransportIcon icon, const Theme& theme, QWidget* parent = nullptr)
      : QToolButton(parent), iconType_(icon), theme_(theme) {
    // CAPPED: the ribbon is tall enough for the metronome now, and without this the play/stop/loop and File buttons would
    // grow with it. 40 is what they were at the 52px ribbon, so the controls stay the size the user has been looking at.
    setFixedSize(30, std::min(40, metrics::kRibbonHeight - 12));
    setFocusPolicy(Qt::NoFocus);
  }

  void setBaseColor(const QColor& c, const QColor& hoverC) {
    baseColor_ = c;
    hoverColor_ = hoverC;
    update();
  }

  void setActiveColor(const QColor& c, const QColor& hoverC) {
    activeColor_ = c;
    activeHoverColor_ = hoverC;
    update();
  }

  void setAltColor(const QColor& c, const QColor& hoverC) {
    altColor_ = c;
    altHoverColor_ = hoverC;
    update();
  }

  void setVisualState(VisualState st) {
    if (state_ == st) return;
    state_ = st;
    update();
  }

  [[nodiscard]] VisualState visualState() const { return state_; }

  void setIconType(TransportIcon icon) {
    if (iconType_ == icon) return;
    iconType_ = icon;
    update();
  }

  void setRightClickHandler(std::function<void()> handler) {
    onRightClick_ = std::move(handler);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::RightButton) {
      if (onRightClick_) onRightClick_();
      event->accept();
      return;
    }
    QToolButton::mousePressEvent(event);
  }

  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const bool enabled = isEnabled();
    const bool hovered = enabled && underMouse();
    const bool pressed = isDown();

    // 1. Background and border
    QColor bg = Qt::transparent;
    QColor border = Qt::transparent;

    if (enabled && state_ == VisualState::Active) {
      bg = (hovered || pressed) ? activeHoverColor_ : activeColor_;
      border = activeHoverColor_;
    } else if (enabled && state_ == VisualState::ActiveAlt) {
      bg = (hovered || pressed) ? altHoverColor_ : altColor_;
      border = altHoverColor_;
    } else {
      if (hovered || pressed) {
        bg = pressed ? theme_.controlBgPressed : theme_.controlBgHover;
        border = theme_.border;
      }
    }

    if (bg.alpha() > 0) {
      p.setPen(border.alpha() > 0 ? QPen(border, 1) : Qt::NoPen);
      p.setBrush(bg);
      p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), metrics::kRadius, metrics::kRadius);
    }

    // 2. Glyph color
    QColor glyphColor;
    if (!enabled) {
      glyphColor = theme_.textFaint;
    } else if (state_ == VisualState::Active || state_ == VisualState::ActiveAlt) {
      glyphColor = theme_.controlBg;
    } else {
      glyphColor = baseColor_;
    }

    // 3. Draw icon glyph
    const int iconSize = std::min(18, std::min(width(), height()) - 8);
    const int x = (width() - iconSize) / 2;
    const int y = (height() - iconSize) / 2;
    p.save();
    p.translate(x, y);
    const QIcon icon = transportIcon(iconType_, glyphColor, iconSize, state_ != VisualState::Normal);
    icon.paint(&p, 0, 0, iconSize, iconSize, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
    p.restore();
  }

 private:
  TransportIcon iconType_;
  Theme theme_;
  VisualState state_ = VisualState::Normal;
  std::function<void()> onRightClick_;
  QColor baseColor_;
  QColor hoverColor_;
  QColor activeColor_;
  QColor activeHoverColor_;
  QColor altColor_;
  QColor altHoverColor_;
};

}  // namespace akseq::ui
