#pragma once

#include "icons.h"
#include "theme.h"

#include <QFontMetrics>
#include <QIcon>
#include <QMouseEvent>
#include <QPainter>
#include <QSizePolicy>
#include <QString>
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

  void setLabel(const QString& label) {
    if (label_ == label) return;
    label_ = label;
    if (!label_.isEmpty()) {
      setMinimumWidth(0);
      setMaximumWidth(QWIDGETSIZE_MAX);
      setFixedHeight(30);
      setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    updateGeometry();
    update();
  }

  [[nodiscard]] QString label() const { return label_; }

  [[nodiscard]] QSize sizeHint() const override {
    if (label_.isEmpty()) return QToolButton::sizeHint();
    const QFontMetrics fm(theme_.uiFont(-1));
    return QSize(8 + 15 + 6 + fm.horizontalAdvance(label_) + 10, 30);
  }

  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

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

    if (!label_.isEmpty()) {
      QColor bg = theme_.panelAltBg;
      QColor border = theme_.border;
      if (enabled && state_ == VisualState::Active) {
        bg = (hovered || pressed) ? activeHoverColor_ : activeColor_;
        border = activeHoverColor_;
      } else if (enabled && state_ == VisualState::ActiveAlt) {
        bg = (hovered || pressed) ? altHoverColor_ : altColor_;
        border = altHoverColor_;
      } else if (hovered || pressed) {
        bg = pressed ? theme_.controlBgPressed : theme_.controlBgHover;
        border = theme_.border;
      }

      p.setPen(border.alpha() > 0 ? QPen(border, 1) : Qt::NoPen);
      p.setBrush(bg);
      p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), metrics::kRadius, metrics::kRadius);

      QColor glyphColor;
      QColor textColor;
      if (!enabled) {
        glyphColor = theme_.textFaint;
        textColor = theme_.textFaint;
      } else if (state_ == VisualState::Active || state_ == VisualState::ActiveAlt) {
        glyphColor = theme_.controlBg;
        textColor = theme_.controlBg;
      } else {
        glyphColor = baseColor_;
        textColor = theme_.textPrimary;
      }

      const int iconSize = 15;
      const int iconX = 8;
      const int iconY = (height() - iconSize) / 2;
      p.save();
      p.translate(iconX, iconY);
      const QIcon icon = transportIcon(iconType_, glyphColor, iconSize, state_ != VisualState::Normal);
      icon.paint(&p, 0, 0, iconSize, iconSize, Qt::AlignCenter,
                 enabled ? QIcon::Normal : QIcon::Disabled);
      p.restore();

      p.setFont(theme_.uiFont(-1));
      p.setPen(textColor);
      const QRect textRect(iconX + iconSize + 6, 0, std::max(0, width() - (iconX + iconSize + 6) - 8),
                           height());
      p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, label_);
      return;
    }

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
  QString label_;
  std::function<void()> onRightClick_;
  QColor baseColor_;
  QColor hoverColor_;
  QColor activeColor_;
  QColor activeHoverColor_;
  QColor altColor_;
  QColor altHoverColor_;
};

[[nodiscard]] inline TransportButton* makeModalPlayButton(const Theme& theme,
                                                          const QString& label,
                                                          const QString& tip,
                                                          QWidget* parent,
                                                          int iconOnlySize = 30) {
  auto* btn = new TransportButton(TransportIcon::Play, theme, parent);
  btn->setBaseColor(theme.transportPlay, theme.transportPlayHover);
  btn->setActiveColor(theme.transportPlay, theme.transportPlayHover);
  btn->setCursor(Qt::PointingHandCursor);
  btn->setToolTip(tip);
  if (!label.isEmpty()) {
    btn->setLabel(label);
  } else {
    btn->setFixedSize(iconOnlySize, iconOnlySize);
  }
  return btn;
}

[[nodiscard]] inline TransportButton* makeModalStopButton(const Theme& theme,
                                                          const QString& tip,
                                                          QWidget* parent,
                                                          int size = 30) {
  auto* btn = new TransportButton(TransportIcon::Stop, theme, parent);
  btn->setBaseColor(theme.transportStop, theme.transportStopHover);
  btn->setActiveColor(theme.transportStop, theme.transportStopHover);
  btn->setCursor(Qt::PointingHandCursor);
  btn->setToolTip(tip);
  btn->setFixedSize(size, size);
  return btn;
}

inline void setModalSongPreviewButtonState(TransportButton* btn, const Theme& theme, bool playing,
                                           const QString& playLabel, const QString& stopLabel) {
  if (btn == nullptr) return;
  if (playing) {
    btn->setIconType(TransportIcon::Stop);
    btn->setBaseColor(theme.transportStop, theme.transportStopHover);
    btn->setActiveColor(theme.transportStop, theme.transportStopHover);
    btn->setVisualState(TransportButton::VisualState::Active);
    btn->setLabel(stopLabel);
  } else {
    btn->setIconType(TransportIcon::Play);
    btn->setBaseColor(theme.transportPlay, theme.transportPlayHover);
    btn->setActiveColor(theme.transportPlay, theme.transportPlayHover);
    btn->setVisualState(TransportButton::VisualState::Normal);
    btn->setLabel(playLabel);
  }
}

}  // namespace akseq::ui
