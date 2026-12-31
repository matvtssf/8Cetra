#pragma once

#include "akseq/play/akao_bank.h"
#include "theme.h"

#include <QDialog>
#include <QPoint>

class QMouseEvent;

namespace akseq::ui {

// Placeholder modal for future Sample -> YM2612 FM conversion.
// Displays planned analysis stages and a read-only preview of the session's sampled instruments.
class SampleToFmDialog : public QDialog {
  Q_OBJECT

 public:
  SampleToFmDialog(const Theme& theme,
                   const akseq::play::AkaoBank* sourceBank,
                   QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  bool dragging_ = false;
  QPoint dragOffset_;
};

}  // namespace akseq::ui
