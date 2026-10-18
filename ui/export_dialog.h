// ExportDialog — the one export modal (docs/17 §17.9.46).
//
// WHY ONE DIALOG. The user: "The Export entries under the File menu can be consolidated to just 'Export' and open
// the same modal." Four separate menu items meant the user had to know WHICH format answered their question
// before seeing what was available, and each opened a bare file picker with no say over the two things that
// actually change the output: how long to render and how long to fade. A tab per format makes the choice the
// first thing, and the metadata is asked once rather than not at all.
//
// THREE FORMATS, from the project's own existing exporters — nothing new is written here:
//
//   * PSF  — `exportPsf`, patches the edited song back into its container. Needs a source file, because a
//            MiniPSF's `_lib` tag names a companion that must sit beside it.
//   * MID/SF2 — `exportMidi` plus `exportSf2`. One tab because they are the two halves of "take this to another
//            sampler": the notes and the samples.
//   * WAV  — `exportWav`, which is where LENGTH and FADEOUT actually apply, since it renders audio.
//
// METADATA IS PREFILLED FROM THE SONG, as asked: "it should include metadata (prefilled with the song
// information of course) with song length, and fadeout time (automatically filled in based on song data
// again)". The length comes from the Player's own total, not from a count of ticks, so it is the same number the
// transport shows.

#pragma once

#include "theme.h"

#include <QDialog>

#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;
class QTabWidget;

namespace akseq::ui {

// Which exporter the modal chose.
enum class ExportFormat {
  Psf,
  MidiSf2,
  Wav,
};

class ExportDialog : public QDialog {
  Q_OBJECT

 public:
  // `songTitle` seeds the title field — the file's stem when a song is loaded, since that is what the file is
  // called and the best guess at what it IS. `lengthSeconds` seeds both the length and, halved and capped, the
  // fadeout: a song that loops wants a fade and one that ends does not, and starting at zero would mean every
  // user typing the same number.
  ExportDialog(const Theme& theme, const QString& songTitle, const QString& songSystem,
               double lengthSeconds, const QString& outputDriverId, QWidget* parent = nullptr);

  [[nodiscard]] ExportFormat format() const;
  [[nodiscard]] QString outputDriverId() const;
  [[nodiscard]] QString title() const;
  [[nodiscard]] QString artist() const;
  [[nodiscard]] QString comment() const;
  // Whether to write the sidecar/manifest halves where the format has them.
  [[nodiscard]] bool includeSf2() const;
  [[nodiscard]] double lengthSeconds() const;
  [[nodiscard]] double fadeSeconds() const;
  // WHICH OUTPUT DRIVER WRITES THE PSF (docs/83 §6). The list is `driver::outputDrivers()` - the plugin
  // registry - so it names exactly the encoders this build has. Meaningful only on the PSF tab; the
  // other formats ignore it (MIDI/WAV are not PSF containers).

  // One line for `--report` and the headless check: what this dialog would export.
  [[nodiscard]] QString summary() const;

  // The fadeout a song of this length should start with. A free function so the rule is one place and the
  // headless check can assert it without building a dialog.
  [[nodiscard]] static double defaultFadeFor(double lengthSeconds);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  QTabWidget* tabs_ = nullptr;
  QLineEdit* title_ = nullptr;
  QLineEdit* artist_ = nullptr;
  QLineEdit* comment_ = nullptr;
  QLabel* system_ = nullptr;
  QComboBox* outputDriver_ = nullptr;
  QCheckBox* includeSf2_ = nullptr;
  QSpinBox* length_ = nullptr;
  QSpinBox* fade_ = nullptr;
};

}  // namespace akseq::ui
