#pragma once

#include "akseq/codec/genesis/sample_to_fm.h"
#include "akseq/play/akao_bank.h"
#include "theme.h"

#include <QDialog>
#include <QPoint>

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QMouseEvent;
class QProgressBar;
class QPushButton;
class QSlider;
class QStackedWidget;
class QTableWidget;
class QTabWidget;
class QTimer;

namespace akseq::ui {

class FmAlgorithmDiagram;
class Knob;
class Playback;
class SampleToFmChart;
class TransportButton;
class ValueSpin;

// Native Samples -> YM2612 workbench.
//
// Every source row comes from the loaded bank.  DAC Copy converts that PCM for
// the chosen chip destination; FM Rebuild fits all selected YM2612 algorithms
// in a worker thread, scores the survivors through GenesisRenderer and lets
// every operator field be edited with live re-evaluation.  Source and result
// previews use the modal's own playback slot (or an injected callback).
class SampleToFmDialog : public QDialog {
  Q_OBJECT

 public:
  // One preview request. A PCM request carries the exact selected source sample (or DAC-copy
  // result); an FM request carries the exact patch shown in the operator editor. Both become a
  // one-row Genesis-family bank so audition uses the same GenesisRenderer voice path as the
  // song once accepted.
  struct PreviewRequest {
    enum class Kind : std::uint8_t { Pcm = 0, FmPatch = 1, PsgPatch = 2 };
    Kind kind = Kind::Pcm;
    const std::vector<std::int16_t>* pcm = nullptr;
    unsigned sampleRate = 44100;
    int key = 60;
    int rootKey = -1;
    int fineTuneCents = 0;
    bool looped = false;
    std::uint32_t loopStart = 0;
    std::uint32_t loopEnd = 0;
    std::array<std::uint8_t, 8> adsrFields{0, 15, 15, 0x7F, 8, 0, 0, 0};
    bool hasAdsr = false;
    double holdSeconds = 1.6;
    akseq::config::FmPatch fmPatch{};
    akseq::config::GenesisPatch psgPatch{};
  };
  // One of the loaded song's tracks, for the per-track chip routing table.  The shell
  // resolves the track's primary bank row; the dialog converts that row's sample to a
  // PSG patch only when the user (or the automatic overflow rule) pushes the track.
  struct SongTrackInfo {
    int trackIndex = 0;
    std::string name;
    int primaryBankRow = -1;
    bool percussion = false;
  };
  using PreviewFn = std::function<void(const PreviewRequest&)>;
  using StopPreviewFn = std::function<void()>;
  using PreviewSongFn =
      std::function<void(akseq::codec::genesis::SampleToFmTarget,
                         const std::vector<akseq::codec::genesis::SampleToFmBatchEntry>&,
                         const std::vector<akseq::play::AkaoBank::GenesisTrackRoute>&)>;
  using UpdatePreviewSongFn =
      std::function<bool(akseq::codec::genesis::SampleToFmTarget,
                         const std::vector<akseq::codec::genesis::SampleToFmBatchEntry>&,
                         const std::vector<akseq::play::AkaoBank::GenesisTrackRoute>&)>;
  using StopPreviewSongFn = std::function<void()>;

  SampleToFmDialog(const Theme& theme, const akseq::play::AkaoBank* sourceBank,
                   QWidget* parent = nullptr);
  ~SampleToFmDialog() override;

  void setPreviewCallback(PreviewFn fn, StopPreviewFn stop = {});
  void setPreviewSongCallback(PreviewSongFn fn, StopPreviewSongFn stop = {},
                              UpdatePreviewSongFn liveUpdate = {});
  // Optional existing converted bank so reopening Samples to FM on an already-converted
  // song shows every sample with its current FM/PSG/DAC conversion ready to tweak/reconvert.
  void setExistingConvertedBank(const akseq::play::AkaoBank* convertedBank);
  void setUsedBankRows(std::vector<int> bankRows);
  // The shell sets the hardware profile that matches the session's running
  // Genesis-family target before exec().  All four profiles stay selectable.
  void setInitialTarget(akseq::codec::genesis::SampleToFmTarget target);
  // Optional source image (the flattened .spc/.psf/ROM bytes) for sample rows
  // whose PCM lives in BRR form in that image instead of SourcePcm.
  void setSourceImage(std::vector<std::uint8_t> image);

  [[nodiscard]] bool hasConversion() const noexcept { return applied_ && result_.ok; }
  [[nodiscard]] const akseq::codec::genesis::SampleToFmResult& result() const noexcept {
    return result_;
  }
  [[nodiscard]] int selectedBankRow() const noexcept { return selectedBankRow_; }
  [[nodiscard]] int selectedCandidateIndex() const noexcept { return selectedCandidate_; }
  [[nodiscard]] bool busy() const noexcept { return workerRunning_; }
  [[nodiscard]] bool hasBatchConversion() const noexcept { return batchApplied_; }
  [[nodiscard]] const std::vector<akseq::codec::genesis::SampleToFmBatchEntry>& batchConversion()
      const noexcept {
    return batchResults_;
  }
  [[nodiscard]] int batchSkippedCount() const noexcept { return batchSkipped_; }
  // Optional per-track routing, indexed by session track index.  The empty/short vector
  // from `genesisTrackRoutes()` means every track is automatic.
  void setSongTracks(std::vector<SongTrackInfo> tracks, bool suggestOverflowRouting = true);
  [[nodiscard]] std::vector<akseq::play::AkaoBank::GenesisTrackRoute> genesisTrackRoutes() const;

  // Headless verification helpers.  They read the controls' own state rather
  // than a parallel model, so a check sees what the user would.
  [[nodiscard]] QString summary() const;
  [[nodiscard]] QString previewSummary() const;
  [[nodiscard]] int visibleSourceCount() const;
  void setSourceSearchText(const QString& text);
  void setSampleDacForCheck(int bankRow, bool dac);
  [[nodiscard]] bool fitNowForCheck();
  [[nodiscard]] bool previewResultForCheck();

 protected:
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void closeEvent(QCloseEvent* event) override;
  void done(int r) override;

 private:
  enum class RowStatus : std::uint8_t { Pending = 0, Analyzed = 1, Converted = 2, Failed = 3 };

  struct SourceRow {
    std::size_t bankRow = 0;
    std::string name;
    std::size_t frames = 0;
    unsigned sampleRate = 0;
    int rootKey = 60;
    int fineTuneCents = 0;
    bool looped = false;
    std::uint32_t loopStart = 0;
    std::uint32_t loopEnd = 0;
    std::array<std::uint8_t, 8> adsrFields{0, 15, 15, 0x7F, 8, 0, 0, 0};
    bool hasAdsr = false;
    bool decodedFromBank = false;
    bool usedInSong = false;
    bool isDrum = false;
    bool manualRoute = false;
    // Per-row conversion routing: FM rebuild, PSG Tone, PSG Noise (2-ch), or DAC/PCM copy.
    bool dac = false;
    akseq::codec::genesis::SampleToFmMode mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
    akseq::codec::genesis::SampleToFmDestination destination =
        akseq::codec::genesis::SampleToFmDestination::Ym2612Dac;
    bool usable = false;
    RowStatus status = RowStatus::Pending;
    double matchScore = -1.0;
    bool hasConvertedResult = false;
    akseq::codec::genesis::SampleToFmResult convertedResult{};
    int convertedCandidateIndex = -1;
    akseq::codec::genesis::SampleToFmBatchEntry convertedEntry{};
  };

  struct PendingBatchUpdate {
    int listIndex = -1;
    bool ok = false;
    double score = -1.0;
    akseq::codec::genesis::SampleToFmResult result{};
    akseq::codec::genesis::SampleToFmBatchEntry entry{};
  };

  struct TrackRouteRow {
    SongTrackInfo info{};
    QComboBox* combo = nullptr;
  };

  void buildUi();
  void populateSourceTable();
  void updateSourceRowVisuals(int row);
  void drainPendingBatchUpdates();
  [[nodiscard]] std::vector<akseq::codec::genesis::SampleToFmBatchEntry> collectPendingConversions()
      const;
  void applySourceFilter();
  void selectSourceRow(int listIndex);
  [[nodiscard]] akseq::codec::genesis::SampleToFmSource sourceAt(int listIndex) const;
  [[nodiscard]] akseq::codec::genesis::SampleToFmSource currentSource() const;
  void refreshAnalysis();
  void updateTargetUi();
  void updateModeUi();
  void updateDestinationOptions();
  void updateApplyState();
  void updateCharts();
  void updateSourceHeader();
  void refreshDacPreview();
  void refreshPsgPreview();
  [[nodiscard]] akseq::codec::genesis::SampleToFmMode currentMode() const;
  void setCurrentMode(akseq::codec::genesis::SampleToFmMode mode);
  [[nodiscard]] QString routeLabelFor(const SourceRow& row) const;
  void rebuildCandidateTable();
  void selectCandidate(int index);
  void loadPatchToControls();
  void updateOperatorRolesAndDiagram(int algorithm, int feedback);
  [[nodiscard]] akseq::config::FmPatch readPatchFromControls() const;
  void schedulePatchEvaluation();
  void evaluateEditedPatchNow();
  void onEditorChanged();

  void startFit();
  void startAutoConvert();
  void setBatchControlsEnabled(bool enabled);
  void cancelAndJoinWorker();
  void pollWorker();
  [[nodiscard]] akseq::codec::genesis::SampleToFmOptions collectOptions() const;
  [[nodiscard]] int selectedAlgorithmMask() const;

  void previewSource();
  void previewResult();
  void stopPreview();
  void toggleSongPreview();
  void stopSongPreview();
  void scheduleSongPreviewRefresh();
  void previewInstrument(const PreviewRequest& request);
  void recordPreview(const PreviewRequest& request);
  void applyAndAccept();
  void populateTrackTable();
  [[nodiscard]] int listIndexForBankRow(int bankRow) const;
  [[nodiscard]] akseq::config::GenesisPatch psgPatchForTrack(const TrackRouteRow& row,
                                                             bool noise) const;

  Theme theme_;
  const akseq::play::AkaoBank* sourceBank_ = nullptr;
  const akseq::play::AkaoBank* existingConvertedBank_ = nullptr;
  std::set<int> usedBankRows_;
  std::vector<SourceRow> sources_;
  std::vector<TrackRouteRow> trackRoutes_;
  bool suggestOverflowRouting_ = true;
  std::vector<std::vector<std::int16_t>> decodedPcm_;
  std::vector<std::uint8_t> sourceImage_;
  int selectedSource_ = -1;
  int selectedBankRow_ = -1;
  akseq::codec::genesis::SampleToFmSource sourceData_{};
  akseq::codec::genesis::SampleToFmAnalysis analysis_{};
  akseq::codec::genesis::SampleToFmOptions options_{};
  akseq::codec::genesis::SampleToFmResult result_{};
  akseq::codec::genesis::SampleToFmResult editedResult_{};
  akseq::codec::genesis::SampleToFmDacResult dacPreview_{};
  akseq::codec::genesis::SampleToFmPsgResult psgPreview_{};
  std::vector<akseq::codec::genesis::SampleToFmCandidate> candidates_;
  int selectedCandidate_ = -1;
  std::vector<std::int16_t> sourceChartPcm_;
  unsigned sourceChartRate_ = 44100;
  bool applied_ = false;
  bool syncingControls_ = false;
  bool syncingSources_ = false;
  bool batchApplied_ = false;
  bool batchWorker_ = false;
  int batchSkipped_ = 0;
  std::vector<akseq::codec::genesis::SampleToFmBatchEntry> batchResults_;

  // Worker state.  The fitter never touches a widget and the UI thread never
  // reads the pending result until workerDone_ is published under the mutex.
  std::thread worker_;
  std::mutex workerMutex_;
  bool workerRunning_ = false;
  std::atomic<bool> workerCancel_{false};
  std::atomic<bool> workerDone_{false};
  std::atomic<int> workerDoneCount_{0};
  std::atomic<int> workerTotalCount_{1};
  std::mutex stageMutex_;
  std::string workerStage_;
  akseq::codec::genesis::SampleToFmResult pendingResult_{};
  std::vector<akseq::codec::genesis::SampleToFmBatchEntry> pendingBatch_;
  std::vector<PendingBatchUpdate> pendingBatchUpdates_;
  int pendingBatchSkipped_ = 0;

  // Preview fallback.  Created lazily only when no callback was injected.
  std::unique_ptr<Playback> previewPlayback_;
  PreviewFn previewCallback_;
  StopPreviewFn stopPreviewCallback_;
  PreviewSongFn previewSongCallback_;
  UpdatePreviewSongFn updatePreviewSongCallback_;
  StopPreviewSongFn stopPreviewSongCallback_;
  QTimer* songPreviewRefreshTimer_ = nullptr;
  bool songPreviewPlaying_ = false;
  akseq::codec::genesis::SampleToFmTarget songPreviewTarget_ =
      akseq::codec::genesis::SampleToFmTarget::MegaDrive;
  bool lastPreviewWasSource_ = false;
  int previewRequests_ = 0;
  PreviewRequest::Kind lastPreviewKind_ = PreviewRequest::Kind::Pcm;
  std::size_t lastPreviewFrames_ = 0;
  unsigned lastPreviewRate_ = 0;
  int lastPreviewKey_ = 60;
  std::uint64_t lastPreviewPcmHash_ = 0;
  int lastPreviewFmAlgorithm_ = 0;
  int lastPreviewFmFeedback_ = 0;
  int lastPreviewFmOp0Mul_ = 0;
  struct PreviewRecord {
    int calls = 0;
    std::size_t frames = 0;
    unsigned rate = 0;
    int key = 60;
    std::uint64_t hash = 0;
    int fmAlgorithm = 0;
    int fmFeedback = 0;
    int fmOp0Mul = 0;
  };
  PreviewRecord sourcePreview_;
  PreviewRecord resultPreview_;

  // Widgets
  QLabel* titleLabel_ = nullptr;
  QLabel* sourceTitleLabel_ = nullptr;
  QLabel* sourceMetaLabel_ = nullptr;
  QLabel* analysisLabel_ = nullptr;
  QLabel* recommendationLabel_ = nullptr;
  QLabel* capabilityLabel_ = nullptr;
  QLabel* destinationLabel_ = nullptr;
  QLabel* candidatesEmptyLabel_ = nullptr;
  QLabel* editorHintLabel_ = nullptr;
  QLineEdit* sourceSearch_ = nullptr;
  QTableWidget* sourceTable_ = nullptr;
  QTableWidget* candidateTable_ = nullptr;
  QTableWidget* operatorTable_ = nullptr;
  QTableWidget* trackTable_ = nullptr;
  QLabel* trackTitleLabel_ = nullptr;
  QLabel* trackHintLabel_ = nullptr;
  QWidget* candidateColumn_ = nullptr;
  QGroupBox* editorBox_ = nullptr;
  QComboBox* targetCombo_ = nullptr;
  QComboBox* modeCombo_ = nullptr;
  QComboBox* destinationCombo_ = nullptr;
  QComboBox* qualityCombo_ = nullptr;
  QComboBox* psgNoiseTypeCombo_ = nullptr;
  QLabel* psgInfoLabel_ = nullptr;
  QStackedWidget* modeOptionsStack_ = nullptr;
  QTabWidget* chartTabs_ = nullptr;
  SampleToFmChart* waveformChart_ = nullptr;
  SampleToFmChart* envelopeChart_ = nullptr;
  SampleToFmChart* harmonicChart_ = nullptr;
  FmAlgorithmDiagram* algorithmDiagram_ = nullptr;
  QLabel* seedLabel_ = nullptr;
  ValueSpin* seedSpin_ = nullptr;
  ValueSpin* rootKeySpin_ = nullptr;
  ValueSpin* jitterAmountSpin_ = nullptr;
  ValueSpin* feedbackSpin_ = nullptr;
  ValueSpin* algorithmSpin_ = nullptr;
  ValueSpin* lfoRateSpin_ = nullptr;
  ValueSpin* amsSpin_ = nullptr;
  ValueSpin* pmsSpin_ = nullptr;
  QCheckBox* normalizeCheck_ = nullptr;
  QCheckBox* quantizeCheck_ = nullptr;
  QCheckBox* jitterCheck_ = nullptr;
  QCheckBox* loopCheck_ = nullptr;
  QCheckBox* fitDetuneCheck_ = nullptr;
  QCheckBox* fitAttackSustainCheck_ = nullptr;
  QCheckBox* fitTimeMorphCheck_ = nullptr;
  ValueSpin* morphStepSpin_ = nullptr;
  QCheckBox* lfoEnableCheck_ = nullptr;
  std::array<QCheckBox*, 8> algorithmChecks_{};
  std::array<QSlider*, 3> weightSliders_{};
  std::array<QLabel*, 3> weightValueLabels_{};
  std::array<QLabel*, 4> opRoleLabels_{};
  std::array<std::array<Knob*, 10>, 4> opKnobs_{};
  std::array<QCheckBox*, 4> opAmChecks_{};
  QPushButton* fitButton_ = nullptr;
  QPushButton* autoConvertButton_ = nullptr;
  TransportButton* previewSourceButton_ = nullptr;
  TransportButton* previewResultButton_ = nullptr;
  TransportButton* stopPreviewButton_ = nullptr;
  TransportButton* previewSongBtn_ = nullptr;
  QPushButton* applyButton_ = nullptr;
  QPushButton* closeButton_ = nullptr;
  QProgressBar* progressBar_ = nullptr;
  QTimer* workerPollTimer_ = nullptr;
  QTimer* editDebounce_ = nullptr;
  QTimer* keyDebounce_ = nullptr;

  bool dragging_ = false;
  QPoint dragOffset_;
};

}  // namespace akseq::ui
