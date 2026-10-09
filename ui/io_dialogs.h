// Import / export for the Qt shell (docs/17-qt-migration-plan.md, phase Q5).
//
// WHAT THIS REPLACES. The Win32 shell reached these six operations through three private helpers —
// `pickOpenMidi` / `pickSaveMidi` (hand-rolled `IFileOpenDialog` COM, ~55 lines for a file picker) and
// `renderForExport` — plus five free functions that each did dialog-then-core-call inline. The toolkit
// removes the picker entirely (`QFileDialog`), so what is left here is one function per operation whose
// whole job is: ask for a path, hand it to the core's own call, report through `QString* error`.
//
// DESIGN POINTS CARRIED OVER FROM THE WIN32 SHELL, each of which was a bug there first:
//
//   * THE EXPORT MUST BE THE RENDER THE USER HEARD. `akseq::play::renderPcm` builds a fresh Player and
//     hands it no mask, so a WAV exported through it was ALWAYS the full mix: soloing a track and
//     exporting gave every track back, and muting one gave it back too. `exportWav` therefore takes an
//     `ExportRenderState` and pushes it onto the Player the same way the live path does, rather than
//     calling the convenience renderer. An export that differs from playback is worse than no export,
//     because it is a second, silently divergent interpretation of the same song.
//
//   * NO HALF-WRITTEN FILE. Every path here writes through the core's own serializer — `midi::exportMidi`,
//     `sf2::exportSf2`, `edit::exportSong`, `play::writeWav` — which owns the durability question. Nothing
//     in this module opens a file in a way that could leave a truncated one behind for a format the core
//     knows how to write.
//
//   * THE SONG IS READ-ONLY. Import decodes into a NEW `Sequence` that the caller swaps in; no export
//     takes a mutable reference to the sequence it writes. Nothing here touches the undo stack, the
//     playhead, or the loaded song in place.
//
// THERE IS NO `Q_OBJECT` HERE, on purpose: these are free functions with no signals and no slots, so a
// moc pass would generate an empty `moc_io_dialogs.cpp` that CMake would then have to compile and link.
// AUTOMOC in ui/CMakeLists.txt is harmless with nothing to find.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <QDialog>
#include <QString>

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

class QWidget;
class QComboBox;

namespace akseq::edit {
class NoteVelocities;
struct Shift;
}  // namespace akseq::edit

namespace akseq::ui {

struct Theme;

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

// A `QString` path as the `std::string` the core's APIs take, encoded as UTF-8.
//
// One function rather than a `toStdString()` at sixteen call sites, because the encoding is not
// incidental: it is the difference between opening `C:\曲\song.minipsf` and failing with "the file could
// not be read". A core entry point that wants a `std::filesystem::path` should be handed `songPath()`
// instead, which keeps the path in the wide form Windows actually uses.
[[nodiscard]] std::string songPathString(const QString& path);

// A `QString` path as a native `std::filesystem::path`. Used for `edit::exportSong`, whose source
// argument is a path rather than a string.
[[nodiscard]] std::filesystem::path songPath(const QString& path);

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------

// Import a Standard MIDI File into `seq`, which must be a sequence the CALLER owns: a failed import
// leaves it untouched, and a successful one replaces it, so the caller swaps it in only on `true`.
//
// `model` supplies the GM bank/patch -> instrument mapping the decode needs (a MIDI file carries
// programs, not articulation indices). `image` is accepted for interface parity with the shell's own
// state and is NOT read by the core import — `midi::importMidi` takes a path and a model, and the
// flattened program is only needed to play or re-export the result.
//
// Returns false on cancel, and on a decode failure with `*error` set to the core's own message.
[[nodiscard]] bool importMidi(QWidget* parent,
                              akseq::codec::akao::Sequence& seq,
                              const akseq::config::InstrumentModel& model,
                              const std::vector<std::uint8_t>& image,
                              QString* error);

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------

// Export a Standard MIDI File. `velocities` is optional and forwarded to the core unchanged — velocity
// drags live outside the `Sequence`, so omitting it exports the decode-time velocities, not the edited
// ones.
[[nodiscard]] bool exportMidi(QWidget* parent,
                              const akseq::codec::akao::Sequence& seq,
                              const akseq::config::InstrumentModel& model,
                              const QString& suggestedName,
                              const akseq::edit::NoteVelocities* velocities,
                              QString* error);

// Export a SoundFont 2 file built from `bank` and `model`.
[[nodiscard]] bool exportSf2(QWidget* parent,
                             const akseq::play::AkaoBank& bank,
                             const akseq::config::InstrumentModel& model,
                             const QString& suggestedName,
                             QString* error);

// The live render state a WAV export has to match.
//
// DEFAULT-CONSTRUCTED == THE FULL MIX WITH NOTHING OVERRIDDEN, which is exactly what the Win32 shell's
// `g_app` held before the user touched a control. Every field is the value the corresponding
// `Player` setter would be called with; there is deliberately no separate "mute" and "solo" mode,
// because the shell expresses solo as "mute everything else" and one mask cannot disagree with itself.
struct ExportRenderState {
  std::uint64_t muteMask = 0;   // the EFFECTIVE mask: mute and solo already folded together
  std::array<int, 64> gain{};   // per-track gain, -1 meaning "the song decides"
  std::array<int, 64> pan{};    // per-track pan, -1 meaning "the song decides"
  int modulationScale = 100;    // percent, 0 disables modulation
  bool reverbBypassed = false;
  int reverbWetPercent = 100;   // what the driver's own 0xEA depth is scaled to
};

// Render the song to a canonical RIFF/WAVE file.
//
// `playbackSeconds` and `fadeSeconds` are the PSF's own window (0.0 meaning "no window": play to the
// sequence's end), and `bank` is the sample bank the song was loaded with — the core falls back to its
// synthetic preview bank when it is null, so a WAV is still produced for a song whose bank was never
// located rather than failing.
//
// The frame count is the one `renderForExport` used: the Player's declared length plus a tenth of a
// second of tail for the release, so the file ends where the song says it ends.
[[nodiscard]] bool exportWav(QWidget* parent,
                             const akseq::codec::akao::Sequence& seq,
                             const std::vector<std::uint8_t>& image,
                             const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                             double playbackSeconds,
                             double fadeSeconds,
                             const ExportRenderState& state,
                             const QString& suggestedName,
                             QString* error);

// Export the edited song as a PSF.
//
// `sourcePath` is the container to build from and it is NOT optional: a MiniPSF's `_lib` tag names a
// file that must sit beside it, so writing the song somewhere else produces a file that looks fine and
// will not load. `flattened` must be the program the edited sequence was decoded from, because the
// overlay supplies the bytes the model does not determine. `shifts` must be the length-changing edits
// made since the decode (`edit::UndoStack::shifts()`); pass an empty list for a length-preserving edit.
[[nodiscard]] bool exportPsf(QWidget* parent,
                             const QString& sourcePath,
                             const akseq::codec::akao::Sequence& edited,
                             const std::vector<std::uint8_t>& flattened,
                             const std::vector<akseq::edit::Shift>& shifts,
                             const QString& suggestedName,
                             QString* error);

// Export the instrument / sample model as a manifest, via `config::writeManifest`.
//
// NOTE ON THE NAME. The plan calls this "formatManifest"; the function in
// core/include/akseq/config/instrument_model.h is `writeManifest` and there is no `formatManifest`
// anywhere in the tree. This writes through `writeManifest`, which produces the text.
//
// The core owns the text and this only chooses where it lands: the manifest is one non-atomic
// `std::string`, so `QFile` writes it and a short write is reported rather than ignored.
[[nodiscard]] bool exportManifest(QWidget* parent,
                                  const akseq::config::InstrumentModel& model,
                                  const QString& suggestedName,
                                  QString* error);

// ---------------------------------------------------------------------------
// Open Choice Modal (Folder PSF vs ROM SFC/SMC)
// ---------------------------------------------------------------------------

enum class OpenChoice {
  Cancel = 0,
  Folder = 1,
  Rom = 2,
};

class OpenChoiceDialog : public QDialog {
  Q_OBJECT

 public:
  explicit OpenChoiceDialog(const Theme& theme, QWidget* parent = nullptr);
  [[nodiscard]] OpenChoice choice() const noexcept { return choice_; }

 private:
  OpenChoice choice_ = OpenChoice::Cancel;
};

// ---------------------------------------------------------------------------
// Instrument Mapping Modal (SNES -> FF7 Driver & Replace Soundbank)
// ---------------------------------------------------------------------------

struct InstrumentMappingResult {
  bool accepted = false;
  bool replaceSoundbank = false;
  std::map<int, int> mapping;
};

class InstrumentMappingDialog : public QDialog {
  Q_OBJECT

 public:
  explicit InstrumentMappingDialog(
      const Theme& theme,
      const std::vector<int>& usedSnesPrograms,
      const std::map<int, std::string>& snesNames,
      const std::map<int, int>& snesGmPatches,
      const akseq::config::InstrumentModel& ff7Model,
      QWidget* parent = nullptr,
      // THE KIND OF EACH INPUT PROGRAM, when the caller knows it. It is LAST, after `parent`, so that the
      // existing call site - which passes `this` as the sixth argument - keeps compiling and can adopt it
      // one line at a time. Without it the dialog infers the kind from the name and the patch through
      // `config::inferInstrumentKindFromName`, which is right for FF4's names but is still a guess: a
      // caller holding an `is_drum` flag should pass it.
      const std::map<int, akseq::config::InstrumentKind>& snesKinds = {});

  [[nodiscard]] InstrumentMappingResult result() const noexcept { return result_; }

  // THE TOOLTIP A ROW WOULD SHOW ON HOVER, for a diagnostic build to print. A screenshot cannot capture a
  // hover, and the tooltip carries the two things a screenshot cannot prove: the catalog sentence with the
  // score, and the one-line diagnostic reason underneath it. Empty when the row does not exist.
  [[nodiscard]] QString tooltipFor(int snesId) const;

 private:
  InstrumentMappingResult result_{};
  std::map<int, QComboBox*> combos_;
};

}  // namespace akseq::ui
