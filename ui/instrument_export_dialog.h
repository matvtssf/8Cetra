#pragma once

#include "akseq/export/instrument_export.h"
#include "theme.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace akseq::ui {

// The Instrument tab's export modal.  It is deliberately a separate dialog from the song Export modal:
// the unit is an instrument bank or one instrument, not a rendered sequence.  Every row is always present
// and every variable-length label has a fixed reserve, so changing format never changes the frame.
class InstrumentExportDialog : public QDialog {
  Q_OBJECT

 public:
  InstrumentExportDialog(const Theme& theme, bool individual, const QString& instrumentName,
                         int instrumentCount, int sampleCount, QWidget* parent = nullptr);

  [[nodiscard]] akseq::exporter::InstrumentExportFormat format() const;
  [[nodiscard]] bool includeEnvelope() const;
  [[nodiscard]] bool includeVibrato() const;
  [[nodiscard]] bool includeChipsynthCcMatrix() const;
  [[nodiscard]] QString summary() const;

  // Stable seams for the rendered-layout gate; they use the same controls a user changes.
  void setFormatForCheck(akseq::exporter::InstrumentExportFormat format);
  void setSettingsForCheck(bool envelope, bool vibrato, bool ccMatrix = false);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  void syncText();

  Theme theme_;
  bool individual_ = false;
  QString instrumentName_;
  int instrumentCount_ = 0;
  int sampleCount_ = 0;
  QComboBox* format_ = nullptr;
  QCheckBox* envelope_ = nullptr;
  QCheckBox* vibrato_ = nullptr;
  QCheckBox* ccMatrix_ = nullptr;
  QLabel* description_ = nullptr;
  QLabel* limitNote_ = nullptr;
  QPushButton* exportButton_ = nullptr;
};

}  // namespace akseq::ui
