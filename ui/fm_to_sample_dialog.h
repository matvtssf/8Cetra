#pragma once

// DIAGNOSTIC ONLY: preset training session logger. Set to 0 before public release.
#ifndef AKSEQ_FM_PRESET_TRAINER
#define AKSEQ_FM_PRESET_TRAINER 1
#endif

#include "akseq/codec/genesis/fm_bake.h"
#include "akseq/play/akao_bank.h"
#include "theme.h"

#include <QDialog>
#include <QPoint>
#include <QString>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QMouseEvent;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTimer;

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::ui {

class FmLoopLockButton;
class TransportButton;
class FmRamMeterWidget;
class FmWaveformPreviewWidget;

// Per-instrument YM2612 FM -> Sample conversion modal.
// Supports the real-world SNESMOD / PS1 sample-saving techniques observed in the
// "Best of Super Sonic" soundtrack:
//   1. Trimmed start / ultra-short single-cycle loops
//   2. Movable short loop position (attack transient + short loop)
//   3. Decimation / reduced sample rate for ARAM
//   4. Oversample options (1x / 2x / 4x / 8x)
//   5. Matching target ADSR + carrier decay flattening
//   6. Detune handling (strip, record phase cycle, Sonic 1 Green Hill volume envelope mimic)
//   7. Chord sampling (intervals baked into one channel)
class FmToSampleDialog : public QDialog {
  Q_OBJECT

 public:
  using AuditionOriginalFn =
      std::function<void(std::size_t rowIndex, int key, const std::vector<int>& chordIntervals)>;
  using AuditionConvertedFn =
      std::function<void(const akseq::codec::genesis::FmBakeResult& baked, int key)>;
  using StopAuditionFn = std::function<void()>;
  using PreviewSongFn =
      std::function<void(const akseq::codec::genesis::GenesisBankBakePlan& plan)>;

  FmToSampleDialog(const Theme& theme,
                   const akseq::play::AkaoBank& sourceBank,
                   const akseq::codec::akao::Sequence* sequence,
                   std::string targetDriverId,
                   const akseq::codec::genesis::GenesisBankBakePlan* initialPlan = nullptr,
                   QWidget* parent = nullptr);
  ~FmToSampleDialog() override;

  void setAuditionOriginalCallback(AuditionOriginalFn cb) { auditionOriginal_ = std::move(cb); }
  void setAuditionConvertedCallback(AuditionConvertedFn cb) { auditionConverted_ = std::move(cb); }
  void setStopAuditionCallback(StopAuditionFn cb) { stopAudition_ = std::move(cb); }
  void setPreviewSongCallback(PreviewSongFn cb);
  void setStopPreviewSongCallback(StopAuditionFn cb) { stopPreviewSong_ = std::move(cb); }

  [[nodiscard]] const akseq::codec::genesis::GenesisBankBakePlan& plan() const noexcept {
    return plan_;
  }
  [[nodiscard]] const akseq::codec::genesis::GenesisBankBakeResult& result() const noexcept {
    return result_;
  }
  [[nodiscard]] QString summary() const;
  [[nodiscard]] bool runLoopLockSelfTest(std::string* outReport = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  void buildUi();
  void populateInstrumentTable();
  void rebakeAll();
  void rebakeItem(int index);
  void selectItem(int index);
  void syncControlsFromItem(int index);
  void readControlsIntoItem(int index);
  void updateTableRow(int index);
  void updateRamSummary();
  void updatePreviewAndInfo(int index);
  void applyPresetToAll();
  void onAutoFindLoop(akseq::codec::genesis::FmAutoLoopKind kind);
  void onAutoFitRam();
  void onApplyClicked();
  void stopSongPreview();
  void toggleSongPreview();
  void scheduleSongPreviewRefresh();
  [[nodiscard]] int resolvedCurrentLoopEnd(int index) const;
  void applyLoopStartChange(int newStart);
  void applyLoopEndChange(int newEnd);
#if AKSEQ_FM_PRESET_TRAINER
  struct TrainActionEntry {
    int itemIndex = -1;
    QString action;
    QString fromVal;
    QString toVal;
  };
  void resetTrainingBaseline(const QString& reason);
  void recordTrainAction(int itemIndex, const QString& action, const QString& value,
                         bool coalesce = false);
  [[nodiscard]] QString resolveTrainingLogPath() const;
  bool saveTrainingLogEntry(const QString& overridePath = {}, QString* outPath = nullptr);
#endif

  Theme theme_;
  akseq::play::AkaoBank sourceBank_;
  const akseq::codec::akao::Sequence* sequence_ = nullptr;
  std::string targetDriverId_;
  akseq::codec::genesis::GenesisBankBakePlan plan_;
  akseq::codec::genesis::GenesisBankBakeResult result_;
  std::vector<akseq::codec::genesis::FmBakeResult> cachedBakes_;
  std::uint32_t nonFmBytes_ = 0;
  int selectedIndex_ = -1;
  bool syncLock_ = false;

  AuditionOriginalFn auditionOriginal_;
  AuditionConvertedFn auditionConverted_;
  StopAuditionFn stopAudition_;
  PreviewSongFn previewSong_;
  StopAuditionFn stopPreviewSong_;
  QTimer* previewRefreshTimer_ = nullptr;
  bool songPreviewPlaying_ = false;

  // Header & toolbar
  QLabel* targetBadge_ = nullptr;
  FmRamMeterWidget* ramMeter_ = nullptr;
  QLabel* ramReadoutLabel_ = nullptr;
  QComboBox* presetCombo_ = nullptr;
  QCheckBox* akaoLegatoCheck_ = nullptr;
  QComboBox* globalOversampleCombo_ = nullptr;
#if AKSEQ_FM_PRESET_TRAINER
  QCheckBox* trainPresetCheck_ = nullptr;
  QPushButton* trainSaveBtn_ = nullptr;
  std::vector<akseq::codec::genesis::FmInstrumentBakePlan> trainBaselineItems_;
  std::vector<TrainActionEntry> trainActionLog_;
  bool trainDirty_ = false;
#endif

  // Left table
  QTableWidget* table_ = nullptr;

  // Right inspector
  QLabel* instTitleLabel_ = nullptr;
  QLabel* instAnalysisLabel_ = nullptr;
  FmWaveformPreviewWidget* waveform_ = nullptr;
  QLabel* statsLabel_ = nullptr;
  TransportButton* playOrigBtn_ = nullptr;
  TransportButton* playConvBtn_ = nullptr;
  TransportButton* stopBtn_ = nullptr;

  // FM Controls
  QStackedWidget* controlsStack_ = nullptr;
  QComboBox* loopModeCombo_ = nullptr;
  QSlider* loopStartSlider_ = nullptr;
  QSpinBox* loopStartSpin_ = nullptr;
  FmLoopLockButton* loopLockBtn_ = nullptr;
  QCheckBox* trimBeforeCheck_ = nullptr;
  QPushButton* autoShortBtn_ = nullptr;
  QPushButton* autoLongBtn_ = nullptr;
  QSlider* loopEndSlider_ = nullptr;
  QSpinBox* loopEndSpin_ = nullptr;
  QCheckBox* trimAfterCheck_ = nullptr;
  int lastLoopStart_ = 0;
  int lastLoopEnd_ = 0;
  int lockedLoopSpan_ = 0;
  int sliderMaxSamples_ = 0;
  QSpinBox* loopCyclesSpin_ = nullptr;
  QSpinBox* crossfadeSpin_ = nullptr;
  QComboBox* baseRateCombo_ = nullptr;
  QComboBox* decimationCombo_ = nullptr;
  QLabel* effRateLabel_ = nullptr;
  QComboBox* oversampleCombo_ = nullptr;
  QComboBox* blockAlignCombo_ = nullptr;
  QComboBox* detuneModeCombo_ = nullptr;
  QSpinBox* maxPhaseSpin_ = nullptr;
  QCheckBox* matchAdsrCheck_ = nullptr;
  QCheckBox* flattenCarrierCheck_ = nullptr;
  QCheckBox* normalizeCheck_ = nullptr;
  QCheckBox* drumLoopDecayCheck_ = nullptr;
  QLineEdit* multiSampleEdit_ = nullptr;
  QLabel* playedRangeLabel_ = nullptr;
  QComboBox* chordPresetCombo_ = nullptr;
  QLineEdit* chordIntervalsEdit_ = nullptr;
  QSpinBox* rootKeySpin_ = nullptr;
  QLabel* chordCostLabel_ = nullptr;

  // Sequence Chord & Overlap Automation
  QWidget* chordAutoBox_ = nullptr;
  QComboBox* chordAutoGroupCombo_ = nullptr;
  QCheckBox* chordAutoEnableCheck_ = nullptr;
  QComboBox* chordAutoStrategyCombo_ = nullptr;
  QLabel* chordAutoSummaryLabel_ = nullptr;

  // PSG / PSG Noise Controls
  QLabel* psgNoiseModeLabel_ = nullptr;
  QComboBox* psgNoiseModeCombo_ = nullptr;
  QCheckBox* psgHwNoiseCheck_ = nullptr;
  QLabel* psgHwClockLabel_ = nullptr;
  QSlider* psgHwClockSlider_ = nullptr;
  QSpinBox* psgHwClockSpin_ = nullptr;
  QLabel* psgHwClockHzLabel_ = nullptr;
  QLabel* psgNoiseCharLabel_ = nullptr;
  QComboBox* psgNoiseCharCombo_ = nullptr;
  QLabel* psgToneWaveLabel_ = nullptr;
  QComboBox* psgToneWaveCombo_ = nullptr;
  QComboBox* psgSampleRateCombo_ = nullptr;
  QSpinBox* psgLoopLenSpin_ = nullptr;
  QSpinBox* psgGainSpin_ = nullptr;

  QLabel* diagnosticLabel_ = nullptr;

  // Footer
  QLabel* footerSummaryLabel_ = nullptr;
  QProgressBar* bakeProgressBar_ = nullptr;
  TransportButton* previewSongBtn_ = nullptr;
  QPushButton* applyBtn_ = nullptr;

  bool dragging_ = false;
  QPoint dragOffset_;
};

}  // namespace akseq::ui
