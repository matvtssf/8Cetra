#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"

#include <QWidget>
#include <QString>
#include <QStringList>
#include <vector>
#include <cstdint>

class QScrollBar;
class QToolButton;

namespace akseq::ui {

class TrackerGrid;

// TrackerView — Amiga-style pattern/stream grid view for sequence tracks.
class TrackerView : public QWidget {
  Q_OBJECT

 public:
  explicit TrackerView(QWidget* parent = nullptr);
  ~TrackerView() override;

  void setTheme(const Theme& theme);
  void setSequence(const akseq::codec::akao::Sequence* seq);
  void setProgramLabels(const QStringList& labels);
  void setDriver(const akseq::config::MusicSystemDriver* driver);
  void setPlayheadTick(std::int32_t tick);
  // Re-resolve the header's two catalog strings after a runtime language switch (the shell's
  // `retranslateUi` walks every pane that owns words of its own).
  void retranslate();

  [[nodiscard]] bool polyphonyExpanded() const noexcept;
  void setPolyphonyExpanded(bool expanded);

 signals:
  void seekRequested(std::int32_t tick);
  void trackSelected(int track);

 private:
  Theme theme_ = Theme::dark();
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  const akseq::config::MusicSystemDriver* driver_ = nullptr;
  QStringList programLabels_;

  class QLabel* title_ = nullptr;
  QWidget* headerBar_ = nullptr;
  QToolButton* expandChordsBtn_ = nullptr;
  TrackerGrid* grid_ = nullptr;
};

}  // namespace akseq::ui
