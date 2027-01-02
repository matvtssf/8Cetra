#pragma once

#include "akseq/hub/adaptation.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "theme.h"

#include <QDialog>
#include <QPoint>
#include <QString>

#include <functional>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QMouseEvent;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;
class QTimer;

namespace akseq::ui {

class RamBudgetMeterWidget;
class TransportButton;

class AdaptationDialog : public QDialog {
  Q_OBJECT

 public:
  using AuditionSampleFn = std::function<void(std::size_t articulationIndex,
                                              const akseq::hub::SampleOptimizationOptions& sampleOpts)>;
  using PreviewSongFn = std::function<void(const akseq::hub::AdaptationOptions& opts)>;
  using StopPreviewFn = std::function<void()>;

  AdaptationDialog(const Theme& theme,
                   akseq::hub::HubScore sourceScore,
                   const akseq::play::AkaoBank* sourceBank,
                   std::string targetDriverId,
                   const akseq::hub::AdaptationOptions& initialOptions,
                   bool autoApplyOnOpen = false,
                   QWidget* parent = nullptr);
  ~AdaptationDialog() override;

  void setAuditionCallback(AuditionSampleFn callback) { auditionCallback_ = std::move(callback); }
  void setPreviewSongCallback(PreviewSongFn callback);
  void setStopPreviewSongCallback(StopPreviewFn callback) { stopPreviewSongCallback_ = std::move(callback); }
  void setInitialTab(int index);

  [[nodiscard]] const akseq::hub::AdaptationAnalysis& analysis() const noexcept {
    return analysis_;
  }
  [[nodiscard]] const akseq::hub::AdaptationOptions& options() const noexcept { return options_; }
  [[nodiscard]] const akseq::hub::AdaptationResult& result() const noexcept { return result_; }

 protected:
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  void buildUi();
  void populateTrackTable();
  void populateSampleTable();
  void syncControlsFromOptions();
  void readOptionsFromControls();
  void recomputePreview();
  void applyRecommendedPreset();
  void onAcceptClicked();
  void stopSongPreview();
  void toggleSongPreview();
  void scheduleSongPreviewRefresh();

  Theme theme_;
  akseq::hub::HubScore sourceScore_;
  const akseq::play::AkaoBank* sourceBank_ = nullptr;
  std::string targetDriverId_;
  akseq::hub::AdaptationAnalysis analysis_;
  akseq::hub::AdaptationOptions options_;
  akseq::hub::AdaptationResult result_;
  AuditionSampleFn auditionCallback_;
  PreviewSongFn previewSongCallback_;
  StopPreviewFn stopPreviewSongCallback_;
  QTimer* previewRefreshTimer_ = nullptr;
  bool songPreviewPlaying_ = false;

  // Header & Summary
  QLabel* subtitleLabel_ = nullptr;
  QLabel* summaryTracksLabel_ = nullptr;
  QLabel* summaryVoicesLabel_ = nullptr;
  QLabel* summaryNotesLabel_ = nullptr;
  QLabel* summaryRamLabel_ = nullptr;
  RamBudgetMeterWidget* ramMeter_ = nullptr;

  // Tabs
  QTabWidget* tabs_ = nullptr;

  // Chords & Channels controls
  QComboBox* chordPolicyCombo_ = nullptr;
  QComboBox* overflowPolicyCombo_ = nullptr;
  QSpinBox* arpStepSpin_ = nullptr;
  QCheckBox* bakeMultisampleCheck_ = nullptr;
  QCheckBox* insertProgChangesCheck_ = nullptr;
  QTableWidget* trackTable_ = nullptr;
  std::vector<QComboBox*> trackActionCombos_;

  // Samples & RAM controls
  QCheckBox* autoFitRamCheck_ = nullptr;
  QCheckBox* stripUnusedCheck_ = nullptr;
  QComboBox* globalMaxRateCombo_ = nullptr;
  QCheckBox* trimLoopsCheck_ = nullptr;
  QCheckBox* foldStereoCheck_ = nullptr;
  QSpinBox* maxPreLoopSpin_ = nullptr;
  QTableWidget* sampleTable_ = nullptr;
  std::vector<QComboBox*> sampleRateCombos_;

  // Driver Capabilities & Report
  QPlainTextEdit* reportView_ = nullptr;
  QPushButton* autoFitButton_ = nullptr;
  TransportButton* previewSongBtn_ = nullptr;
  QPushButton* applyButton_ = nullptr;

  bool syncLock_ = false;
  bool dragging_ = false;
  QPoint dragOffset_;
};

}  // namespace akseq::ui
