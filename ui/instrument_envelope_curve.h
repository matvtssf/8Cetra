// InstrumentEnvelopeCurve — the tracker instrument's 25-point envelope, drawn and edited (docs/221).
//
// WHAT IT EDITS. An Impulse Tracker instrument carries a volume, a panning and a pitch envelope, each a
// short list of (tick, value) nodes with optional loop and sustain ranges; the pitch envelope can instead
// be the FILTER (cutoff) envelope. The Instruments tab shows the selected instrument's own envelope here:
// drag a node, click empty space to add one, right-click a node to remove it.
//
// THE WIDGET IS A VIEW. It copies the envelope it is handed, draws it, and emits the gesture; the panel
// owns the model and the dirty marker. A drag is committed on release as ONE move so one gesture is one
// undoable edit.
//
// THE UNITS ARE THE TRACKER'S: volume 0..64, panning/pitch -32..+32 (filter mode uses the same range).
// `trackerEnvelopeRange` is the one range table, shared with the codec, so the graph and the file cannot
// disagree about what "full" means.

#pragma once

#include "theme.h"

#include "akseq/config/instrument_model.h"

#include <QString>
#include <QWidget>

namespace akseq::ui {

class InstrumentEnvelopeCurve : public QWidget {
  Q_OBJECT

 public:
  explicit InstrumentEnvelopeCurve(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void setEnvelope(const akseq::config::TrackerEnvelope* envelope,
                   akseq::config::TrackerEnvelopeKind kind);
  void clear();
  // The envelope the widget is drawing (a copy; safe across a model rebuild).
  [[nodiscard]] const akseq::config::TrackerEnvelope& envelope() const { return envelope_; }
  [[nodiscard]] int pointCount() const { return static_cast<int>(envelope_.points.size()); }
  // A headless readback, so a check can prove a curve is real rather than a blank panel.
  [[nodiscard]] QString summary() const;

 signals:
  // A click on empty space: a new node at that tick/value.
  void pointAdded(int tick, int value);
  // A drag committed on release.
  void pointMoved(int index, int tick, int value);
  // A right-click on a node.
  void pointRemoved(int index);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  [[nodiscard]] QRect plotRect() const;
  [[nodiscard]] int lastTick() const;
  [[nodiscard]] int valueForY(int y) const;
  [[nodiscard]] int tickForX(int x) const;
  [[nodiscard]] int xForTick(int tick) const;
  [[nodiscard]] int yForValue(int value) const;
  [[nodiscard]] int nodeAt(const QPoint& pos, int radius) const;
  void clampNode(int* tick, int* value) const;

  Theme theme_;
  akseq::config::TrackerEnvelope envelope_;
  akseq::config::TrackerEnvelopeKind kind_ = akseq::config::TrackerEnvelopeKind::Volume;
  // A drag's live copy: the model is only written on release.
  int dragIndex_ = -1;
  QPoint dragPos_;
};

}  // namespace akseq::ui
