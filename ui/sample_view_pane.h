// SampleViewPane — THE SAMPLE LIST and the selected sample's waveform (docs/17 Q5; docs/19 item 4).
//
// THE SHAPE IS THE SPEC. docs/19 item 4: "the sample list moves out of the left column and into the Sample
// View pane ... left column = the sample list ... right column = a much smaller waveform view than today".
// So the list is not a separate control above this pane any more, it is this pane's left column, and the
// waveform is a SMALL fixed view beside it rather than a graph that grew to fill whatever was left.
//
// THE DECODE IS THE HARDWARE'S. The bytes are ADPCM blocks and are decoded with
// `chip::spu::decodeBlock` — the same function the voice uses — carrying the two-sample history across
// block boundaries, which is what the filter prediction needs. A waveform drawn from any other
// interpretation of those bytes would be a picture of a different sound.
//
// THE WHOLE SAMPLE IS DRAWN, not `spuStart..spuLoop`. The loop is a small part of a sample; taking
// `spuLoop` as the end (which the Win32 shell did at first) drew only the attack and made every loop
// invisible. The end is the next articulation's start when one begins after this one, and the end of the
// sample section otherwise — and the loop is drawn as a REGION inside it.
//
// AND WHETHER THE HARDWARE LOOPS IS CARRIED BY THE BLOCKS: the loop points come from the
// ADSR-independent loop record, but the repeat flag is read from the ADPCM blocks' own flags, which is why
// it is reported rather than assumed.

#pragma once

#include "theme.h"
#include "value_spin.h"

#include "akseq/play/akao_bank.h"

#include <QWidget>

#include <cstdint>
#include <memory>
#include <vector>

class QLabel;
class QListWidget;
class QSpinBox;
class QPushButton;
class QCheckBox;

namespace akseq::ui {

class SampleViewPane : public QWidget {
  Q_OBJECT

 public:
  explicit SampleViewPane(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  // Re-read every word from the catalog in the current language (see EnvelopePane::retranslate for why a pane
  // may not keep the strings it was built with).
  void retranslate();
  // THE OWNING HANDLE (2026-11-15): the pane renders the bank across reloads, and every `Playback::load`
  // replaces the bank's shared_ptr and destroys the previous object — a borrowed raw pointer here read
  // freed memory on the first use after a session switch (the SMW-to-IT open crash). The owner keeps the
  // bank alive for as long as the pane describes it; `bank()` stays a raw view for the drawing code.
  void setBank(std::shared_ptr<const akseq::play::AkaoBank> bank);
  [[nodiscard]] const akseq::play::AkaoBank* bank() const noexcept { return bank_; }
  // SOURCE PCM SAMPLES (GC/Wii): these are decoded PCM, not PSX ADPCM blocks, so the AkaoBank path cannot draw
  // them. The caller hands the model's sample id, the PCM, and the source loop/root metadata; `setArticulation`
  // uses this lane whenever the bank is null. Without it the Samples tab listed 459 names and said "no bank".
  struct NativeSample {
    int id = -1;
    std::vector<std::int16_t> samples;
    int loopStart = -1;
    int loopEnd = -1;
    bool loopRepeats = false;
    int rootKey = 60;
    int sampleRate = 44100;
  };
  void setNativeSamples(std::vector<NativeSample> samples);
  // A SAMPLE IMPORTED FROM DISK (the user, 2026-11-21: "sample importation buttons"). The PCM arrives the
  // same way a source sample does, so it is drawn, auditioned and saved by the identical path; it joins this
  // pane's own list so a session with no model row for it still shows it.
  void addNativeSample(NativeSample sample);
  [[nodiscard]] const std::vector<NativeSample>& nativeSamples() const noexcept { return nativeSamples_; }
  // Save the sample currently on screen as a canonical mono 16-bit RIFF/WAVE file. Returns false with a
  // sentence in `error` when there is nothing to write or the file cannot be created.
  bool saveSelectedSample(const QString& path, QString* error = nullptr) const;

  // One row of the left column: the sample id and the text to show for it. The TEXT comes from the caller
  // because the names are the MODEL's documentation, not the bank's hardware — this pane holds the bank,
  // and a pane that went looking for a name would have to hold the model as well.
  struct Entry {
    int id = -1;
    QString label;
    // Reference data for the row — the SPU address, the loop, unity key and fine tune. It is a TOOLTIP
    // because docs/19 item 5 removed the block in the instrument pane that used to spell these out, and a
    // row cannot hold them: the facts are still worth having on hover, and a row carrying SPU addresses
    // would be unreadable.
    QString tip;
    // TRUE WHEN THE LOADED SONG PLAYS THIS SAMPLE. The row is marked in the
    // list's own visual vocabulary (asterisk + bold accent), not by selecting
    // it: selection belongs to the sample currently under the waveform.
    bool used = false;
  };
  void setSampleList(const std::vector<Entry>& entries);
  // Select a sample without emitting `sampleSelected`: the caller is usually the one TELLING this pane what
  // is selected (an instrument's own sample), and a signal back would make that a loop.
  void setSelectedSample(int id);
  [[nodiscard]] int selectedSample() const;
  [[nodiscard]] int listCount() const;
  [[nodiscard]] int usedSampleCount() const;
  [[nodiscard]] QString usedSampleSummary() const;

  // THE METADATA UNDER THE WAVEFORM (the user: "The waveform view should be showing any sample loop start
  // values. Please also put the sample meta data under it"). The pane composes the hardware cells itself
  // (addresses, sample count/rate, unity key, fine tune) and the caller supplies the model's GM patch/bank
  // documentation through this call, so the pane never has to hold the model to print a number the model owns.
  void setModelMetadata(int gmPatch, int gmBank);
  // The address a decoded sample INDEX sits at. One derivation, used by the metadata line under the waveform
  // and by the markers drawn on it, so a marker's address and its index cannot describe two different points.
  [[nodiscard]] std::uint32_t addressOfIndex(int sampleIndex) const;

  // Decode and show one articulation. -1 clears the pane rather than showing a stale waveform.
  void setArticulation(int id);
  void clear();

  [[nodiscard]] int sampleCount() const { return static_cast<int>(samples_.size()); }
  [[nodiscard]] bool hasWaveform() const { return !samples_.empty(); }
  [[nodiscard]] int loopStart() const { return loopStart_; }
  [[nodiscard]] int loopEnd() const { return loopEnd_; }
  [[nodiscard]] bool loopRepeats() const { return loopRepeats_; }
  [[nodiscard]] int articulationId() const { return articulationId_; }

  // ---- THE LOOP-START CONTROL -------------------------------------------------------------------
  //
  // The user, after several rounds of me measuring the loop instead of letting them hear it: *"okay this is a
  // bit assinine, you need to give me looping controls in the sample menu so I can fiddle with the sample
  // looping"* and then, narrowing it exactly: **"all I need is loop start."**
  //
  // So there is one control, and it is the loop START, in SPU blocks -- 16-byte block addresses are the only
  // granularity the hardware's repeat register has. Changing it emits `loopStartEdited` with the articulation
  // and the block index; the CALLER applies it, because this pane holds a const view of the bank and owning
  // the edit here would mean two writers to one bank.
  void setLoopStartBlock(int block, bool repeats);
  [[nodiscard]] int loopStartBlock() const;
  // Why there is no waveform, when there is none. "Empty graph" and "the decode refused" look identical,
  // and the guards here are the kind that are wrong silently — so the reason is carried, not inferred.
  [[nodiscard]] const QString& emptyReason() const { return emptyReason_; }
  // The addresses the decode worked with, for a check that can tell a wrong address from a wrong decode.
  [[nodiscard]] std::uint32_t sampleStartAddr() const { return sampleStartAddr_; }
  [[nodiscard]] std::uint32_t sampleEndAddr() const { return sampleEndAddr_; }
  // THE SHAPE, measured: the two columns the spec asks for, and the waveform's own reduced size. "Much
  // smaller" is otherwise an adjective — the previous version's waveform was the full pane width.
  [[nodiscard]] int listWidth() const;
  [[nodiscard]] int listHeight() const;
  [[nodiscard]] int waveWidth() const;
  [[nodiscard]] int waveHeight() const;

 signals:
  // The user clicked a sample in the left column. The keyboard then shows that sample's NUMBER on the keys
  // it serves (docs/19 item 4), which is the caller's job: this pane does not know about the keyboard.
  void sampleSelected(int id);
  // The user moved the loop-start control. `block` is an SPU 16-byte block index. The caller owns the bank,
  // so it applies this and re-keys playback; the pane only reports the intent.
  void loopStartEdited(int articulationId, int block);
  void pwmPulseSettingsEdited(double dutyMin, double dutyMax, double lfoHz, double updateHz);
  // The user pressed Import Sample: the shell owns the model and the session's sample table, so it opens the
  // picker, decodes the file and adds the row. The pane only reports the intent (the loop-start rule).
  void sampleImportRequested();

 private:
  void rebuild();
  // Hand the decoded samples to the waveform widget. Pushed rather than pulled so this pane stays the single
  // owner of the data and the widget cannot read a half-rebuilt vector.
  void pushWave();
  // Re-populate the model metadata cells (GM Patch / GM Bank) inside the card.
  void updateModelMetadataCells();
  // Mark the row for `id` without emitting, for the reason `setSelectedSample` records.
  void selectRowSilently(int id);

  Theme theme_ = Theme::dark();
  std::shared_ptr<const akseq::play::AkaoBank> bankOwner_;  // keeps the borrowed view alive
  const akseq::play::AkaoBank* bank_ = nullptr;
  std::vector<NativeSample> nativeSamples_;
  std::vector<Entry> entries_;
  int articulationId_ = -1;

  std::vector<std::int16_t> samples_;
  int loopStart_ = -1;
  int loopEnd_ = -1;
  bool loopRepeats_ = false;
  // The loop-start control. `loopStartSpin_` is null until the pane is built, and it is guarded rather than
  // assumed because `setLoopStartBlock` is called from `setArticulation` during construction.
  ValueSpin* loopStartSpin_ = nullptr;
  QLabel* loopStartLabel_ = nullptr;
  bool loopStartSyncing_ = false;  // true while the pane writes INTO the control, so it does not echo back
  std::uint32_t sampleStartAddr_ = 0;
  std::uint32_t sampleEndAddr_ = 0;
  // The record's own loop address, kept beside the decoded loop-START address so the waveform can mark both
  // and the metadata can name both: a disagreement between them is a fact about the file, not a bug to hide.
  std::uint32_t loopAddress_ = 0;
  QString emptyReason_;
  int gmPatch_ = -1;
  int gmBank_ = -1;
  QLabel* heading_ = nullptr;
  QLabel* title_ = nullptr;
  QWidget* metaCard_ = nullptr;
  QWidget* metaDivider_ = nullptr;
  QLabel* metaKeyStart_ = nullptr;
  QLabel* metaValStart_ = nullptr;
  QLabel* metaKeyLoopStart_ = nullptr;
  QLabel* metaValLoopStart_ = nullptr;
  QLabel* metaKeyLoopEnd_ = nullptr;
  QLabel* metaValLoopEnd_ = nullptr;
  QLabel* metaKeyCount_ = nullptr;
  QLabel* metaValCount_ = nullptr;
  QLabel* metaKeyUnity_ = nullptr;
  QLabel* metaValUnity_ = nullptr;
  QLabel* metaKeyFine_ = nullptr;
  QLabel* metaValFine_ = nullptr;
  QLabel* metaKeyGmPatch_ = nullptr;
  QLabel* metaValGmPatch_ = nullptr;
  QLabel* metaKeyGmBank_ = nullptr;
  QLabel* metaValGmBank_ = nullptr;

  // Chrono Trigger PWM Pulse controls (WP-I)
  QWidget* pwmBox_ = nullptr;
  QLabel* pwmTitle_ = nullptr;
  QLabel* pwmDutyMinLabel_ = nullptr;
  QSpinBox* pwmDutyMinSpin_ = nullptr;
  QLabel* pwmDutyMaxLabel_ = nullptr;
  QSpinBox* pwmDutyMaxSpin_ = nullptr;
  QLabel* pwmLfoLabel_ = nullptr;
  QSpinBox* pwmLfoSpin_ = nullptr;
  QLabel* pwmUpdateLabel_ = nullptr;
  QSpinBox* pwmUpdateSpin_ = nullptr;
  bool pwmSyncing_ = false;
  // The RIGHT-hand column, as of the user's request: "the sample list should be on the right". Its rows are
  // the samples the caller handed over, and the highlighted one is the sample the instrument uses.
  QListWidget* list_ = nullptr;
  QLabel* listHeading_ = nullptr;
  QPushButton* saveSampleBtn_ = nullptr;
  QPushButton* importSampleBtn_ = nullptr;
  // The rate of the sample on screen, for the WAV header. A source sample states its own; an AKAO bank's
  // plays at the SPU's 44.1 kHz.
  int currentSampleRate_ = 44100;
  // The waveform is a CHILD WIDGET, not a region of this widget's paint, for the reason the envelope pane
  // records: painting a sub-region by arithmetic is wrong the moment a font or a margin changes, and its
  // failure mode is drawing over a control. The layout cannot do that.
  QWidget* wave_ = nullptr;
  bool loading_ = false;
};

}  // namespace akseq::ui
