// Import / export for the Qt shell (docs/archive/17-qt-migration-plan.md, phase Q5).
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
#include "akseq/edit/song_edit.h"  // Shift, and the ImageRewrite a replaced bank travels through
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/sf2/sf2_import.h"  // Sf2ImportResult: the sound library the import modal/action returns
#include "theme.h"

#include <QCheckBox>  // the mapper's "noise" checkbox column
#include <QDialog>
#include <QString>

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QWidget;
class QComboBox;
class QLabel;
class QScrollArea;
class QShowEvent;
class QSpinBox;
class QTimer;
class QToolButton;

namespace akseq::edit {
class NoteVelocities;
struct Shift;
}  // namespace akseq::edit

namespace akseq::ui {

class TransportButton;

class LoadingProgressReporter;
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

// A native path as the `QString` the UI shows and stores. THE INVERSE OF `songPath()`, and the ONLY
// lossless way to turn a path into text on Windows: `std::filesystem::path::string()` narrows through
// the process ANSI code page, which THROWS `filesystem_error` for any name it cannot encode and silently
// mis-decodes the rest. An uncaught throw inside a Qt slot is `std::terminate` -> abort 0xC0000409, which
// is the measured "opening an SPC folder crashes the app" report (a Japanese filename or folder in the
// path); the same narrowing is why the developer's ASCII fixture paths never reproduced it. Never call
// `path::string()` for anything a user's file or folder name can reach.
[[nodiscard]] QString pathText(const std::filesystem::path& path);

// A native path as a UTF-8 `std::string`, for a core API that takes text (never `path::string()`).
[[nodiscard]] std::string pathUtf8(const std::filesystem::path& path);

// A UTF-8 `std::string` (a settings value, a UTF-8 log line) as a native path. The inverse of `pathUtf8()`.
[[nodiscard]] std::filesystem::path pathFromUtf8(const std::string& text);

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------

// Import a Standard MIDI File whose PATH IS ALREADY KNOWN — the Open card's picker chose it, and raising
// a second picker inside the modal would ask the user the same question twice. `seq` must be a sequence
// the CALLER owns: a failed import leaves it untouched, and a successful one replaces it, so the caller
// swaps it in only on `true`.
//
// The import needs NOTHING from the session's song image — `midi::importMidi` takes a path and a model,
// and the flattened program is only needed to play or re-export the result — which is why there is no
// image parameter: an import works on a bare launch, before any song exists.
//
// `initialTargetDriverId` seeds the modal's target picker: the session's output target when a song is
// loaded, the default driver otherwise. The picker is the user's "the driver that the user will want to
// use" (docs/153 §153.2): it may be changed before Import, and `chosenTargetDriverId` — which may be
// null — receives the selection the conversion actually ran for, so the caller can adopt the session
// with the same machine the model was converted for.
//
// `model` is the catalogue the caller already resolved for that target, and `catalogueLabel` names it
// for the modal's Sound library note and for the conversion's patch report ("the FF7 instrument
// catalogue (instruments/ff7.instruments.json)", "the session instrument list", ...). The user can
// change the catalogue INSIDE the modal (docs/160 §160.3), so after Accepted the conversion runs with
// `dialog.effectivePatchModel()` — NOT with `model` — and with `options.choices = dialog.choices()`.
// `report` receives the deterministic conversion lines; `applied` receives the per-policy lines
// ("levels: ramp detector", "markers: 3 kept"). Both may be null.
//
// `patchLibrary` optionally receives the SoundFont the user imported from inside the modal, so the
// shell can adopt it as the session's sound library exactly like File > Import SoundFont. It stays
// null when no SoundFont was imported in the modal; it may be null itself.
//
// Returns false on cancel, and on a decode failure with `*error` set to the core's own message.
//
// `velocities` optionally receives the per-note velocity table the Impulse Tracker target produces
// (audit finding: it was filled by the core but discarded here, so an IT import lost every velocity);
// it may be null too.
[[nodiscard]] bool importMidi(QWidget* parent,
                              const Theme& theme,
                              akseq::codec::akao::Sequence& seq,
                              const akseq::config::InstrumentModel& model,
                              const std::string& initialTargetDriverId,
                              const QString& catalogueLabel,
                              const QString& path,
                              std::string* chosenTargetDriverId,
                              akseq::edit::NoteVelocities* velocities,
                              std::vector<std::string>* report,
                              std::vector<std::string>* applied,
                              std::shared_ptr<const akseq::sf2::Sf2ImportResult>* patchLibrary,
                              QString* error);

// ASK FOR A SOUNDFONT FILE, with the one `.sf2` filter the sound-library pickers share (the MIDI import
// modal's "Import a SoundFont library..." row and File > Import SoundFont). An empty string means the
// user cancelled. `io.filter.soundfont` is the catalogued filter description, so the two pickers cannot
// drift and the text is translated in both locales.
[[nodiscard]] QString chooseSoundFontFile(QWidget* parent, const QString& title);

// Import a SoundFont as the session's SOUND LIBRARY (docs/153 §153.7): the parsed file keeps its PCM, and
// `model` is the editable catalog the MIDI import patch-matches against. `report` receives the deterministic
// English lines (sample/preset/instrument/drum counts, PCM size, every named approximation).
[[nodiscard]] bool importSoundFont(QWidget* parent,
                                   const Theme& theme,
                                   akseq::sf2::Sf2ImportResult& out,
                                   std::vector<std::string>* report,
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

// Export a SoundFont 2 file built from `bank` and `model` (with optional `sequence` to infer
// drum root keys when the bank omits explicit drum unity keys).
[[nodiscard]] bool exportSf2(QWidget* parent,
                             const akseq::play::AkaoBank& bank,
                             const akseq::config::InstrumentModel& model,
                             const QString& suggestedName,
                             QString* error,
                             const akseq::codec::akao::Sequence* sequence = nullptr);

// THE SAVE DIALOG WITHOUT THE WRITER (2026-11-16): the SF2 half's routing lives in the shell now
// (writeSf2Half — native PCM for hub-first families, the bank decode for the rest), so the dialog and
// the writer are separate steps. Asks where to save with the same title/filter exportSf2 uses and
// guarantees the .sf2 extension. False = the user cancelled (quiet, like every other cancel).
[[nodiscard]] bool chooseSf2SavePath(QWidget* parent, const QString& suggestedName, QString& path);

// THE MIDI HALF'S SAVE DIALOG, without the writer (docs/205). The hub-native export owns the file body (it is
// built from the central document, not from the sequence this function used to receive), so it needs the same
// picker and nothing else. False = the user cancelled.
[[nodiscard]] bool chooseMidiSavePath(QWidget* parent, const QString& suggestedName, QString& path);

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
  // THE RENDER QUALITY, so an exported file sounds like what the user was listening to. Faithful is
  // the default (the hardware-faithful render every pinned test uses); the caller passes the
  // preference's own choice, which is what makes a High-quality export the point of having the
  // switch at all - the exported file is the artefact that outlives the session.
  akseq::play::RenderQuality quality = akseq::play::RenderQuality::Faithful;
  // THE SOURCE SONG'S DRIVER AND THE SELECTED OUTPUT DRIVER, so an exported WAV gets the same pitch policy
  // the monitor uses (`applySourcePitchPolicy`): an S-DSP song wraps its 14-bit register and uses the S-DSP
  // PMON law; a PSX/PS2-only path keeps an octave-up copy instead. Empty means "not known" and keeps the
  // Player's own defaults.
  std::string sourceDriverId;
  std::string targetDriverId;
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
[[nodiscard]] bool chooseWavSavePath(QWidget* parent, const QString& suggestedName, QString& path);

// Worker-thread-safe WAV render + write to an already-chosen `path`, reporting chunked progress
// (0..95% rendering audio, 96% writing WAV, 100% complete) when `reporter` is non-null.
[[nodiscard]] bool exportWavToPath(const QString& path,
                                   const akseq::codec::akao::Sequence& seq,
                                   const std::vector<std::uint8_t>& image,
                                   const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                   double playbackSeconds,
                                   double fadeSeconds,
                                   const ExportRenderState& state,
                                   QString* error,
                                   LoadingProgressReporter* reporter = nullptr);

[[nodiscard]] bool exportWav(QWidget* parent,
                             const akseq::codec::akao::Sequence& seq,
                             const std::vector<std::uint8_t>& image,
                             const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                             double playbackSeconds,
                             double fadeSeconds,
                             const ExportRenderState& state,
                             const QString& suggestedName,
                             QString* error);

// ASK WHERE A PSF EXPORT GOES - the dialog only.
//
// THE EXPORT ITSELF IS `MainWindow::exportPsfTo`, WHICH BOTH PATHS CALL: the button and the headless
// check. Splitting the picker out is what stops one of them from skipping the container alignment the
// export needs (the defect of docs/17 17.9.66a: the dialog called the exporter directly and the sequence
// still had `vma = 0`, which `exportSong` refuses). Returns an empty string when the user cancels.
[[nodiscard]] QString choosePsfSavePath(QWidget* parent, const QString& sourcePath,
                                        const QString& suggestedName);

// ASK WHERE AN SPC EXPORT GOES (docs/87). The FF4/FF5/FF6 output drivers write a complete `.spc` snapshot,
// not a PSF, so it has its own title, filter and default extension. Answers the same check override as the
// PSF picker, so `--export-psf-dialog` can drive the button's path for this format too.
[[nodiscard]] QString chooseSpcSavePath(QWidget* parent, const QString& suggestedName);

// A CHECK RUN'S ANSWER TO THE SAVE PICKER, for every export that uses one. Empty is the normal state and
// restores the real dialog; `--export-psf-dialog` sets it so the button's OWN path can be driven by a
// script. It exists because a check that cannot take the user's path verifies a different program.
void setSavePathOverrideForCheck(QString path);

// ASK FOR THE UNEDITED SNAPSHOT AN SPC WRITER FOLLOWS (docs/87 Section 1) - the dialog only.
//
// The FF4/FF5/FF6 writers copy the driver, tables and sample bank out of the user's own `.spc`; that file is
// the export's DRIVER BASE. It is asked for BEFORE the save picker, because the user's report was the
// opposite order: "when I export to SPC, it doesn't save a file it then reopens another file dialogue box
// and then tries to open a file" - a save dialog followed by an OPEN dialog. `startDir` is the song's own
// folder, so a snapshot loaded from there is one click away. An empty string means the user cancelled.
[[nodiscard]] QString chooseSpcDriverBasePath(QWidget* parent, const QString& startDir);

// A CHECK RUN'S ANSWER TO THAT PICKER - the base-picker twin of `setSavePathOverrideForCheck`, so a check
// can drive the interactive route with BOTH pickers answered and see which one the route asked first.
void setDriverBaseOverrideForCheck(QString path);

// WHICH PICKERS THE INTERACTIVE EXPORT ASKED, IN THE ORDER IT ASKED THEM ("base" / "save"). This is the
// evidence for the fix rather than a claim about it: a build that asks for the save path first records
// `save, base` - the sequence the user reported - and a check fails on that order instead of passing on
// "a file was written".
[[nodiscard]] std::vector<std::string> exportPickerOrderForCheck();
void clearExportPickerOrderForCheck();

// The same export, to a path the caller already has, with no file dialog.
//
// The dialog is the only difference: this is what a headless check (and the export button, once the
// path is chosen) both end up in, so the two cannot diverge on the parts that matter - the container,
// the sequence patch and the bank rewrite.
[[nodiscard]] bool exportPsfToPath(const QString& sourcePath,
                                   const akseq::codec::akao::Sequence& edited,
                                   const std::vector<std::uint8_t>& flattened,
                                   const std::vector<akseq::edit::Shift>& shifts,
                                   const QString& outPath,
                                   QString* error,
                                   const akseq::edit::ImageRewrite& rewriteImage = {},
                                   const akseq::edit::ExportTagOverrides& tagOverrides = {});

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
// Open Choice Modal (File vs Folder) — two cards, 2026-10-21
// ---------------------------------------------------------------------------

// THE TWO WAYS IN, AS THE USER SPECIFIED THEM (2026-10-21): "change that to 2 options for now. First
// option will be called 'File' where the user can open multiple file types, single songs or image files
// like roms or ISOs (not yet supported) etc.. or 'Folder' where the collection loaded depends on which
// files are selectively in a specific folder."
//
// The four former cards (FC/NES, SFC/SNES, PSX, File) collapsed into these two. The platform-specific
// pickers are GONE from the modal but not from the application: the File card's picker lists every
// container the old cards did (`.nes`, `.sfc`/`.smc`, `.spc`, the PSF family, and later ROM/ISO images),
// and the extension decides which loader runs — the same dispatch the old SFC/SNES card already did for
// `.spc` vs a ROM. Keeping one picker is what lets a file type that has no card yet (an ISO, a future
// format) be opened the day its loader lands, without the modal growing a third time.
enum class OpenChoice {
  Cancel = 0,
  // ONE FILE, OF ANY TYPE THE BUILD CAN READ. The extension picks the loader: `.nes` to `openNesRom`,
  // `.sfc`/`.smc` to `openRom`, `.spc` to `openSpc`, everything else down the PSF route whose magic
  // check decides whether the file IS a PSF. This card absorbs all four of the old ones; its comment in
  // `shell.cpp` (`onFileOpenRequested`) records the per-extension dispatch in full.
  File = 1,
  // A FOLDER, WHOSE SELECTED FILES ARE THE COLLECTION. `folderSongPaths()` decides which files count
  // (`.minipsf`, `.psf`, `.spc`, `.mini2sf`, `.2sf` today), so the collection is exactly the set of
  // supported files sitting in that folder — the user's "the collection loaded depends on which files
  // are selectively in a specific folder".
  Folder = 2,
};

class OpenChoiceDialog : public QDialog {
  Q_OBJECT

 public:
  explicit OpenChoiceDialog(const Theme& theme, QWidget* parent = nullptr);
  [[nodiscard]] OpenChoice choice() const noexcept { return choice_; }

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  OpenChoice choice_ = OpenChoice::Cancel;
};

// Modal listing driver implementation and testing status, opened from the Open modal's info button.
class DriverStatusDialog : public QDialog {
  Q_OBJECT

 public:
  explicit DriverStatusDialog(const Theme& theme, QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;
};

// Prompt shown when opening a new song while the current song has unsaved edits.
class UnsavedChangesDialog : public QDialog {
  Q_OBJECT

 public:
  explicit UnsavedChangesDialog(const Theme& theme, QWidget* parent = nullptr);

 protected:
  void mousePressEvent(QMouseEvent* event) override;
};

// ---------------------------------------------------------------------------
// Instrument Mapping Modal (SNES -> FF7 Driver & Replace Soundbank)
// ---------------------------------------------------------------------------

// THE SOUND THE MODAL'S TWO PREVIEW BUTTONS PLAY.
//
// The modal owns no ROM and no sample bank, and it must not reach for one: it is built from the same data
// the search uses, so the caller hands in the two banks the previews need.
//
//   * `ff4Bank` is the FF4 BRR set the import would use - the INPUT column's sound. The input button plays
//     one of its samples by the FF4 SAMPLE ID, which is exactly how the source driver addresses it.
//   * `ff7Bank` is the bank the import will PLAY THROUGH - the OUTPUT column's sound. Null is honest: the
//     output preview then plays the source sample at the source program, moved by the row's transpose,
//     which is the difference that column exists to demonstrate when there is no target sample to hear.
//   * `image` is the FF7 image, for the drum kits (0xEC) that live in the sequence overlay rather than in
//     the bank.
//
// Every field may be empty. The preview then renders through the Player's own SYNTHETIC preview bank - the
// same degradation `Playback` has for a song whose bank was never located - so the buttons still start and
// stop sound rather than being dead controls. That is not the FF4 sample, and a caller that holds the bank
// should pass it.
struct ImportPreviewBanks {
  std::shared_ptr<const akseq::play::AkaoBank> sourceBank;  // the INPUT column's samples (source game: FF1-3, FF4, FF5...)
  std::shared_ptr<const akseq::play::AkaoBank> targetBank;  // what the import will play through (target project bank)
  std::vector<std::uint8_t> image;                          // target image, for the drum kits
};

struct InstrumentMappingResult {
  bool accepted = false;
  bool replaceSoundbank = false;
  // FF8 TRACK CONSOLIDATION: merge source tracks whose parts do not overlap in time onto one channel so a
  // song with more tracks than channels keeps every part. Default true; only an FF8 caller that offered the
  // checkbox can turn it off.
  bool mergeEmptyParts = true;
  // THE TARGET CHANNEL BUDGET THE USER ASKED TO CONSOLIDATE DOWN TO, or 0 for "leave the track count alone".
  // The user's 2026-10-19 report: opening an FF7 song (13 tracks) in an FF4/FF5/FF6 driver must offer the
  // same consolidation the FF8 path offers - "if any song over 8 tracks is opened, it should be giving an
  // option on the mapping modal to try and consolidate any tracks it can to 8 tracks then truncate the
  // rest. That option is missing." Only a caller that passed a budget shows the checkbox; `Tango of Tears`
  // and `999 Unused` need it because the S-DSP has eight voices.
  int consolidateToTracks = 0;
  std::map<int, int> mapping;
  // TARGET-BANK LISTING MODE (the user's 2026-10-18 report). When this is true the OUTPUT column listed the
  // SELECTED OUTPUT DRIVER's own samples and `mapping` values are TARGET ARTICULATION INDEXES (not FF7
  // programs); `targetBank` is that bank including every sample imported through "Import from input", so the
  // caller can play through it and/or build its program map. False for the legacy FF7-catalogue mapping,
  // where `mapping` values are FF7 programs and `targetBank` is null.
  bool targetBankMapping = false;
  std::shared_ptr<const akseq::play::AkaoBank> targetBank;
  // HOW MANY samples the user brought in through "Import from input" in this answer, so the import report can
  // say what the mapping did rather than only that it happened.
  int importedSamples = 0;
  // CONVERT OR ARRANGE, for a source that has its own LFO to give up.
  //
  // The user's description of the two buttons: Convert "translates over the music from the FF6 music system
  // into the current driver's (including LFO)", while Arrange "keeps the default FF7 vibrato, and re-maps
  // the entire song to FF7's samples (as if you were listening to the song in FF7 itself, it would take on
  // FF7's stylistic choices and it would be arranged)".
  //
  // FALSE IS CONVERT, and it is the default because it is the literal translation: a caller that offers
  // only one button gets the source's own performance rather than a restyling. Only FF6 has a second
  // meaning for this today -- `akao_snes_import_driver.h`'s `SnesImportOptions::arrange` says which drivers
  // read it, and which deliberately do not.
  bool arrange = false;
  // THE REVERB THE USER CHOSE, as a `Sequence::reverbType` value (2 is Studio Medium in `spu_reverb.h`'s
  // table); -1 means the caller asked for no reverb control at all and the import leaves the header alone.
  int reverbType = -1;
  // THE "NOISE" CHECKBOX ON THE SOURCE'S NOISE ROW(S), one flag for all of them: true (the default, and what
  // every import did before the checkbox existed) keeps the hardware's noise behaviour on that voice, false
  // drops it so the mapped instrument sounds as an ordinary tone.
  bool keepNoiseFlag = true;
  // FF4 SAMPLE ID -> THE SEMITONES THE NOTATION IS TRANSPOSED BY for the output driver.
  //
  // THE SOURCE IS NOT RETUNED. This says where the notes are named and placed for the target - the case
  // the user named, "a string sample from FF4 might be sampled at a higher octave than a string sample in
  // FF7" - and it never changes the pitch of the input preview, which is the FF4 driver's own sound.
  std::map<int, int> transpose;
};

// The modal's own audio preview engine, defined in io_dialogs.cpp. Forward-declared so this header does not
// pull <atomic>, <mutex> and the audio interface into every translation unit that includes it.
class ImportPreviewEngine;

// The shell's audio owner, borrowed by the mapping modal so its two audition buttons play through the
// device that is already open. Forward-declared: this header must not pull the audio layer into every
// translation unit that includes it.
class Playback;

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
      // THE KIND OF EACH INPUT PROGRAM, when the caller knows it. It is LAST but one, so that the existing
      // call site - which passes `this` as the sixth argument - keeps compiling and can adopt it one line
      // at a time. Without it the dialog infers the kind from the name and the patch through
      // `config::inferInstrumentKindFromName`, which is right for FF4's names but is still a guess: a
      // caller holding an `is_drum` flag should pass it.
      const std::map<int, akseq::config::InstrumentKind>& snesKinds = {},
      // THE PREVIEW BANKS, also defaulted, for the same reason. See `ImportPreviewBanks`.
      const ImportPreviewBanks& previewBanks = {},
      // A PROGRAM THE CALLER ALREADY KNOWS IS RIGHT, per input id, which WINS over the name scorer. The NES
      // importer has one: `nes_mapping.h`'s per-output-driver table says which program each 2A03 voice takes
      // ("pulse 12.5 -> moog", "triangle -> triS", ...), and that is a decision rather than a similarity
      // guess. Defaulted, so every existing call site is unchanged and keeps the scorer's suggestions.
      const std::map<int, int>& preferredPrograms = {},
      // THE ROWS THAT GET A "NOISE" CHECKBOX beside the instrument, checked. The NES noise channel's row is
      // the one caller today: the user's *"you can put a little noise checkbox beside the instrument they
      // choose and keep it enabled"*.
      const std::set<int>& noiseFlagRows = {},
      // THE TRANSPOSE EACH ROW STARTS ON, in semitones. Defaulted empty, so every existing caller — the FF4
      // import — keeps starting at 0: the user's *"default ONLY FOR FF123 PLEASE"*. The NES importer fills it
      // from its per-output-driver table (-12 on pulses 25/50/75, -24 on the triangle, 0 elsewhere).
      const std::map<int, int>& preferredTranspose = {},
      // WHICH PROGRAM THE INPUT AUDITION SHOULD ASK FOR, per input id, when the id is NOT the source bank's
      // program number. The NES mapper's rows are numbered 0..7 for the user's benefit, but the 2A03 bank's
      // program space is (voice, instrument) — so without this the input column asked for programs 0..7, which
      // all live inside voice 0, and every row auditioned the 12.5% pulse. That is the user's *"the preview
      // player for the input sounds are only playing the 12.5% pulse and nothing else"*. Defaulted empty, so
      // the FF4 path is unchanged: there the id IS the sample id the bank answers.
      const std::map<int, int>& inputPrograms = {},
      // THE REVERB PRESET TO OFFER, as a `Sequence::reverbType`. Defaults to 4 (Hall, the converter default
      // for SNES conversions); the NES mapper passes its per-driver default (2, Studio Medium).
      int reverbChoice = 4,
      // FF8 TRACK CONSOLIDATION. When `offerMergeTracks` is true the modal shows a checkbox - checked unless
      // `mergeTracksDefault` says otherwise - "Merge tracks with empty parts to fit all channels". A static
      // one-channel-per-track conversion needs it for songs with more tracks than the 24 PS1 voices; the
      // parts sharing a channel must not overlap in time, and every handoff resets the channel's sticky
      // volume/pan/pitch/ADSR/LFO/noise/slur/portamento state. Defaulted off so no other import changes.
      bool offerMergeTracks = false,
      bool mergeTracksDefault = true,
      // TARGET-BANK LISTING MODE (the user's 2026-10-18 report: "all music that's imported maps to FF7
      // samples only for the FF4 5 and 6 drivers ... I expect the FF4 samples to be playing as the output to
      // be mapped to"). When true, and `ImportPreviewBanks::targetBank` is set, the OUTPUT column lists THAT
      // bank's articulations (by their own names) instead of the FF7 catalogue, the header names the target
      // driver, and every row's list ends with "Import from input" - a source sample copied into the target
      // bank as a new articulation, after which the row can point at it. Mapping values are then target
      // ARTICULATION INDEXES (see `InstrumentMappingResult`). Defaulted false, so every existing caller keeps
      // the FF7-catalogue behaviour unchanged.
      bool targetBankOutput = false,
      // The target driver's catalogue TITLE (e.g. `driver.title.ff4`) for the column heading. Empty leaves
      // the heading as it was. This is a catalogue key, not literal text, so it is translated like the rest.
      const std::string& targetDriverTitle = std::string(),
      // THE CHANNEL BUDGET FOR A CONSOLIDATION CHECKBOX, or 0 to show none. A SNES output target has eight
      // voices; a song with more tracks gets the user's requested option here ("consolidate any tracks it
      // can to 8 tracks then truncate the rest"). Last so every existing call site is unchanged.
      int consolidateBudget = 0,
      // THE TARGET BANK'S OWN ROW LABELS, parallel to its articulations. The target-library resolver names
      // a bank's rows from its game's catalogue where the builder left them empty (the FF7 and FF5 joins are
      // the measured cases); a bank that names itself leaves this empty and the dialog uses its own
      // `nameForArticulation`. Defaulted, so every existing caller keeps compiling and behaving the same.
      const std::vector<std::string>& targetRowNames = {},
      // WHETHER THE "CONVERT ORIGINAL" BUTTON IS OFFERED. The target-library mapping is the general answer
      // for EVERY output driver except `it` (`targetCarriesConvertedSourceBank`), enabling live Convert
      // Original across all session output targets.
      bool offerConvertOriginal = true,
      // REFERENCE KEY THE MODAL'S AUDITION PREVIEW DEFAULTS TO BEFORE THE ROW'S OUTPUT TRANSPOSE SPINBOX
      // IS ADDED. Families anchored at N64 unity (39) vs MIDI middle C (60) share one pitch base so
      // comparing input vs transposed output auditions the same sounding pitch.
      int previewBaseKey = 60);

  // Stops any preview that is still sounding. The engine holds a device stream, so it must not outlive the
  // dialog, and a modal that is accepted with a button still playing would leave the sample running.
  ~InstrumentMappingDialog() override;

  [[nodiscard]] InstrumentMappingResult result() const noexcept { return result_; }

  // WHERE THE AUDITION PLAYS. Called by the shell right after construction; a null pointer leaves the two
  // columns' buttons present but inert rather than absent, so the layout a check measures is the real one.
  //
  // DEFINED IN io_dialogs.cpp, NOT INLINE. This is also where the gated AKSEQ_MAP_PREVIEW_DEMO check is
  // driven from: the demo must run after this method, because the constructor runs before the shell has
  // wired the engine (see the definition). Keeping it out of the header also keeps the playback layer's
  // definition out of every translation unit that includes this file.
  using PreviewSongFn = std::function<void(const InstrumentMappingResult& answer)>;
  using StopPreviewFn = std::function<void()>;

  void setPlayback(Playback* playback);
  void setPreviewSongCallback(PreviewSongFn callback);
  void setStopPreviewSongCallback(StopPreviewFn callback) { stopPreviewSongCallback_ = std::move(callback); }

  [[nodiscard]] QString tooltipFor(int snesId) const;

  // THE MAPPING THE ACCEPT BUTTONS WOULD RETURN, for the gated check. It runs the SAME collect pass the two
  // buttons run, so "the mapping result carries the dropdown's choice" is checked on the code path a user
  // takes rather than on a second derivation that could agree with a broken widget.
  [[nodiscard]] std::map<int, int> mappingForCheck();
  [[nodiscard]] std::map<int, int> transposeForCheck();

  // THE BANK THE INPUT COLUMN'S AUDITION PLAYS, for the headless check. The user's 2026-10-19 report:
  // "While it DOES show the correct imported samples in the list, when you play them they are absolutely not
  // the FF7 samples." For a PS1 -> SNES load the playback bank has already become the target game's derived
  // bank, so sharing it auditioned the WRONG library; the caller now passes the song's own source bank and
  // this accessor lets a check assert that identity rather than infer it.
  [[nodiscard]] const akseq::play::AkaoBank* previewSourceBankForCheck() const {
    return banks_.sourceBank.get();
  }

  // WHETHER THE SNES CONSOLIDATION CHECKBOX IS PRESENT. The user asked for it on the mapping modal ("any
  // song over 8 tracks ... consolidate any tracks it can to 8 tracks then truncate the rest"); a check
  // asserts it exists exactly when the caller passed a budget.
  [[nodiscard]] bool hasConsolidationControlForCheck() const { return consolidateBox_ != nullptr; }
  // Whether it is currently ticked (the default is on).
  [[nodiscard]] bool consolidationCheckedForCheck() const {
    return consolidateBox_ != nullptr && consolidateBox_->isChecked();
  }

  // ---- TARGET-BANK LISTING MODE, readable from a check (the user's 2026-10-18 report) -----------------
  //
  // These are the evidence surface for `--selftest-snes-modal` and `--shot-dialog map`: what the OUTPUT
  // column actually listed, whether the "Import from input" choice is there, and what one import did to the
  // bank and to the row. They read the WIDGETS and the bank the modal owns, not a re-derivation.
  [[nodiscard]] bool targetBankMode() const noexcept { return targetBankOutput_; }
  // WHETHER THE MODAL OFFERS "CONVERT ORIGINAL". False for an output driver with no source-sample conversion
  // path (every non-SNES target): the mapping is still offered, the second button is not. A check asserts the
  // presence matches the target, so "mapping for every drive" cannot hide a button that would only refuse.
  [[nodiscard]] bool convertOriginalOfferedForCheck() const noexcept { return offerConvertOriginal_; }
  // The number of articulation(s) in the modal's target bank RIGHT NOW (after any imports).
  [[nodiscard]] int targetBankArticulationCount() const;
  // One line per row: its input label, its selected output option and the mapping value the accept pass
  // would store. Then the bank's own list summary. Non-empty even when there are no rows (says so).
  [[nodiscard]] std::vector<std::string> targetBankListingForCheck() const;
  // PERFORM the "Import from input" choice on `snesId` through the SAME handler the dropdown runs, then report
  // the row's resulting mapping value and the bank's articulation count. Returns printable lines; a failure
  // says why rather than silently doing nothing.
  [[nodiscard]] std::vector<std::string> importFromInputForCheck(int snesId);

  // THE TRANSPOSE THE USER SET FOR A ROW, in semitones; 0 for a row that does not exist. Read back rather
  // than inferred, so a caller - or a check - can ask the dialog what it is about to return.
  [[nodiscard]] int transposeFor(int snesId) const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;

  // HOW MANY PREVIEWS HAVE BEEN STARTED, and the peak sample of the last slot. The count proves a press
  // reached the engine; the peak proves the slot was not silent. The same pair `Playback` exposes for the
  // keyboard's audition, and for the same reason: a button that starts nothing and a button that starts
  // silence are indistinguishable from outside.
  [[nodiscard]] int previewCount() const noexcept { return previewCount_; }
  [[nodiscard]] int lastPreviewPeak() const noexcept { return previewPeak_; }
  // WHETHER THE LAST PREVIEW HAD TO BORROW THE OTHER COLUMN'S BANK, because its own was absent. A peak
  // cannot say which bank produced it, and the two columns of this modal are two different banks, so the
  // gated dump reads this to name the bank that actually answered rather than the one that was asked for.
  [[nodiscard]] bool lastPreviewBorrowedBank() const noexcept { return lastPreviewBorrowed_; }

  // THE LAYOUT AS NUMBERS, so the things a screenshot is used for here - "the dropdowns line up", "the play
  // buttons are square", "nothing is clipped", "there is no darker panel" - are ASSERTED rather than
  // eyeballed, and a regression in any of them produces a FAIL line instead of a picture somebody has to
  // notice. An empty check is reported as FAIL rather than skipped: a report that passes because it found
  // nothing to measure is the shape of check this project has been burned by.
  [[nodiscard]] std::vector<std::string> layoutReportForCheck() const;

 protected:
  void showEvent(QShowEvent* event) override;
  // Both accept buttons and Escape land here, so it is the one place that can stop a preview before the
  // dialog closes. A rejected modal with a button still sounding would leave the sample playing.
  void done(int result) override;

 private:
  // THE CALLER'S OWN ANSWER, per input id, which the constructor takes and `collectResult` never touches: a
  // row that has one starts on it and is not marked as a name match, because it is not one.
  std::map<int, int> preferredPrograms_;
  // THE TRANSPOSE EACH ROW STARTS ON, by input id. Read when the row's box is built, and never written back.
  std::map<int, int> preferredTranspose_;
  int previewBaseKey_ = 60;
  // THE PROGRAM THE INPUT COLUMN ASKS ITS BANK FOR, by input id, when that is not simply the id. See the
  // constructor's comment: this is what makes a NES mapper row audition its own 2A03 voice.
  std::map<int, int> inputPrograms_;
  // THE REVERB ROW: the preset to start on (< 0 = no row), and the combo itself when one was built.
  int reverbChoice_ = -1;
  QComboBox* reverbBox_ = nullptr;
  // THE "NOISE" CHECKBOXES, by input id — only the rows the caller named in `noiseFlagRows`. Read back in the
  // same pass as the mapping and the transpose, so the three cannot disagree about one row.
  std::map<int, QCheckBox*> noiseBoxes_;
  // WHICH ROWS GET ONE, as the caller named them.
  std::set<int> noiseFlagRows_;
  // THE PROGRAM THE USER SELECTED FOR A ROW, read through the DATA KEY (`Qt::UserRole`) so the filter proxy -
  // which reshuffles the visible rows - cannot split the choice from the value it stands for.
  // `std::nullopt` = no valid data (a broken item model); -1 = the "no suggestion" placeholder.
  //
  // ONE IMPLEMENTATION, THREE READERS: the mapping readback (`collectResult`), the OUTPUT preview
  // (`startPreview`) and the gated demo's text/data/audio comparison. They disagreed once: after the filter
  // rebuild each item's program was stored with `QStandardItem::setData()`'s DEFAULT role, which is
  // `Qt::UserRole + 1`, while `QComboBox::currentData()` reads `Qt::UserRole` -- so the data read back invalid,
  // the OUTPUT preview fell back to the row's SOURCE program and the mapping stored every row's identity while
  // the dropdown showed the target's program. That is the user's "the play button for the output samples
  // doesn't play what's listed in the dropdown".
  [[nodiscard]] std::optional<int> chosenProgramFor(int snesId) const;
  // READ THE WIDGETS INTO THE RESULT: the one pass both accept buttons use, so the mapping and the transpose
  // they return cannot drift apart - and the same pass the Cancel check exercises.
  void collectResult();
  // STOP WHATEVER IS PLAYING and put its button back to PLAY. There is ONE slot, deliberately: a queue
  // would play the previous instrument before the one the user just asked for.
  void stopPreview();
  // Press a row's preview. `button` is the square button that was clicked, so the toggle and the visuals
  // cannot disagree. `output` chooses the column: Input plays the ORIGINAL sample at the FF4 driver's own
  // pitch and IGNORES the transpose; Output plays the transposed result.
  void startPreview(int snesId, bool output, QToolButton* button);
  void setPreviewButton(QToolButton* button, bool playing);
  void stopSongPreview();
  void toggleSongPreview();
  void scheduleSongPreviewRefresh();
  // The AKSEQ_MAP_PREVIEW_DEMO hook. Inert unless that variable is set; see the definition.
  void runPreviewDemo();
  // The AKSEQ_MAP_CANCEL_CHECK hook: exercise the accept path and the reject path on ONE dialog and print what
  // each hands back. Inert unless that variable is set.
  void runCancelCheck();
  // PROOF OF WHICH BANK THE OUTPUT BUTTON RENDERED: the same program and key are rendered through the target
  // bank and through the source bank, and the button's own slot checksum is compared with both. A peak cannot
  // tell two banks apart; a checksum can. Part of the gated dump, and const because it renders nothing else.
  void printOutputRenderProof() const;

  InstrumentMappingResult result_{};
  std::map<int, QComboBox*> combos_;
  // THE TWO COLUMNS' OWN SETS, so a check can print them side by side and show they are DIFFERENT: the
  // INPUT rows are the source bank's instruments (FF4) and the OUTPUT items are the target driver's (FF7).
  // A check that cannot print both cannot tell a correct direction from a reversed one.
  std::map<int, QString> rowLabels_;
  std::map<int, QSpinBox*> transpose_;
  // THE VERTICAL STEPPER IS OURS, not Qt's: the value box carries no buttons of its own and these two
  // arrows drive it, one above the other. Kept per row because the layout report has to prove they ARE
  // stacked rather than side by side, which is the whole point of the control.
  std::map<int, QToolButton*> stepUp_;
  std::map<int, QToolButton*> stepDown_;
  std::map<int, QToolButton*> inputPlay_;
  std::map<int, QToolButton*> outputPlay_;
  // HOW MANY FF7 INSTRUMENTS THE MODAL WAS HANDED. Zero is the state that makes every row fall back to "no
  // suggestion", which is a DIFFERENT situation from a name that matches nothing - so it is remembered and
  // reported rather than left to be inferred from the dropdowns.
  int modelSize_ = 0;
  // The scroller the rows live in, kept because the layout report has to ask the actual widget whether the
  // content fits and what surface it painted.
  QScrollArea* scroll_ = nullptr;
  // The FF7 programs the dropdowns carry, row 0 being "no suggestion" (-1). A member rather than a
  // captured local, because the collect pass and the press handlers both read it long after the
  // constructor's locals are gone.
  std::vector<int> ff7Programs_;
  ImportPreviewBanks banks_;
  // The FF8 consolidation checkbox, null unless the caller offered it.
  QCheckBox* mergeTracksBox_ = nullptr;
  // The SNES-target consolidation checkbox (the user's 2026-10-19 scenario-1 report). Null when the caller
  // did not pass a budget; `consolidateBudget_` is what a checked box returns as `consolidateToTracks`.
  QCheckBox* consolidateBox_ = nullptr;
  int consolidateBudget_ = 0;
  // THE TARGET DRIVER'S BANK - resolved in the constructor from the PROJECT's own image, never from the
  // source bank the input column is previewing. The OUTPUT column lists ITS instruments and the OUTPUT
  // button renders through IT, which is what makes the mapping go FF4 -> FF7 rather than FF4 -> FF4.
  std::shared_ptr<const akseq::play::AkaoBank> targetBank_;
  // Whether the target resolution had to fall back to the SOURCE bank (no project image and the loaded bank
  // is the source). Reported rather than hidden: it is the one state in which the output cannot be the
  // target driver's sound at all.
  bool targetIsSource_ = false;
  // Whether the model handed in was built for the TARGET bank (its articulation count matches) rather than
  // for the source. A model built for the source carries the source's shape and names, which must not be
  // used to label the output column.
  bool modelDescribesTarget_ = false;
  // ---- TARGET-BANK LISTING MODE (see the constructor's two new parameters) ------------------------------
  //
  // When on, the OUTPUT column lists the SELECTED OUTPUT DRIVER's own bank instead of the FF7 catalogue, its
  // heading names that driver, and each row's list ends with "Import from input". `editableTargetBank_` is the
  // modal's OWN copy of that bank: the import choice mutates it, `targetBank_` then points at it so the OUTPUT
  // preview after an import auditions the sample that was just brought in, and `result().targetBank` hands it
  // back to the caller for playback.
  bool targetBankOutput_ = false;
  std::string targetDriverTitle_;
  // The target bank's row labels from the caller's resolver, parallel to its articulations (empty = use the
  // bank's own names). See the constructor's `targetRowNames` parameter.
  std::vector<std::string> targetRowNames_;
  // Whether the "Convert Original" button exists. False for an output driver with no source-sample
  // conversion path, so the modal offers the mapping alone instead of a button that would only refuse.
  bool offerConvertOriginal_ = true;
  std::shared_ptr<akseq::play::AkaoBank> editableTargetBank_;
  int importedSampleCount_ = 0;
  // The last import's failure, when there was one: shown in the row's tooltip and reported by the check rather
  // than leaving the dropdown on a choice that did nothing.
  std::string lastImportError_;
  // APPEND ONE TARGET-BANK ARTICULATION to every row's list (before the "Import from input" item, which stays
  // last) and select it on the row that asked for the import.
  void appendTargetBankOption(int articulation, const QString& label);
  // Run the "Import from input" choice for one row: copy that row's INPUT articulation into the target bank,
  // then point the row at the new articulation. The same body the dropdown's activated handler runs.
  void performImportFromInput(int snesId);
  // The value under Qt::UserRole for the per-row "Import from input" item. Negative values are this dialog's
  // sentinels and -1 is already the "no suggestion" placeholder, so this one is -2.
  static constexpr int kImportFromInput = -2;
  // THE LAST OUTPUT PRESS, so the check can render the SAME program and key through both banks and compare.
  int lastOutputProgram_ = -1;
  int lastOutputKey_ = 0;
  // The checksum of the last slot the preview engine rendered, so a check can say WHICH bank produced the
  // sound rather than quoting a peak, which is the same number for any bank that answers.
  std::uint64_t lastSlotChecksum_ = 0;
  // WHICH BANK AND WHICH ARTICULATION THE LAST PREVIEW ACTUALLY RENDERED.
  //
  // A peak proves a slot was not silent but not WHICH of the two banks it came from, and this modal's two
  // columns are two different banks - so the gated dump prints these instead. The articulation is the one
  // the Player would resolve for the previewed program (`AkaoBank::articulationForProgram`), which is the
  // same derivation the audio uses; `name` is the bank's own name for it, empty for a bank that carries
  // none (the FF7 bank keeps its names in the user's instruments.json, so empty is correct there).
  const akseq::play::AkaoBank* lastPreviewBank_ = nullptr;
  bool lastPreviewBorrowed_ = false;
  int lastPreviewArticulation_ = -1;
  int lastPreviewArticulationCount_ = 0;
  int lastPreviewProgram_ = -1;
  int lastPreviewKey_ = 0;
  QString lastPreviewName_;
  // The theme's own panel surface, kept as a NAME because the layout report has to compare it with a
  // pixel: `Theme` is only forward-declared here, and the one thing the report needs from it is this
  // colour. It is also the only colour the dialog may paint its surfaces with.
  QString panelSurface_;
  // The palette's darkest surface - `windowBg` - kept for the same reason and used to PROVE the modal
  // contains none of it: that colour inside this dialog is the "darker panel" defect.
  QString windowSurface_;
  Theme theme_;
  std::unique_ptr<ImportPreviewEngine> preview_;
  // The shell's audio owner, or null. Not owned: it outlives this modal, which is a stack object.
  Playback* playback_ = nullptr;
  // The button currently showing STOP. Typed as QToolButton because the painted class is local to the
  // .cpp; that file casts it back where the type is complete.
  QToolButton* playingButton_ = nullptr;
  TransportButton* previewSongBtn_ = nullptr;
  QTimer* previewRefreshTimer_ = nullptr;
  PreviewSongFn previewSongCallback_;
  StopPreviewFn stopPreviewSongCallback_;
  bool songPreviewPlaying_ = false;
  int previewCount_ = 0;
  int previewPeak_ = 0;
};

}  // namespace akseq::ui

