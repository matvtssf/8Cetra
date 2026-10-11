// Import / export for the Qt shell — implementation. See io_dialogs.h for the contract and the two
// Win32 bugs this shape exists to prevent (the unmasked WAV render, and the missing path encoding).
//
// EVERY function in this file has the same three-part shape, deliberately:
//   1. ask for a path (and return QUIETLY on cancel — a cancel is a decision, not a failure);
//   2. hand that path to the core's own call;
//   3. report through `QString* error` and return a bool, never an exception.
//
// Returning early on cancel leaves `*error` empty rather than setting it: a caller that wants to say
// "export cancelled" in the status bar asks `error->isEmpty()`, and a caller that only reports failures
// needs no special case for the dialog being dismissed.

#include "io_dialogs.h"

#include "theme.h"

#include "akseq/base/error.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"
#include "akseq/midi/midi_io.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"
#include "akseq/sf2/sf2_export.h"

#include <QByteArray>
#include <QComboBox>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>  // startSystemMove: the frameless dialogs' own drag

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::ui {

// PLACEHOLDER: the modal preview engine was defined in this file; a git checkout destroyed it.
class ImportPreviewEngine {};



namespace {

// MAKES A QFrame BEHAVE AS A BUTTON, for the Open modal's two cards. A QPushButton with a layout inside it
// sizes from its own empty hint and squashes the layout (measured: the card's two lines overlapped into one
// unreadable band, and setting the height from the layout's hint did not fix it). A frame honours its layout
// properly, so the frame gets the layout and this gives it the click and keyboard behaviour a button has.
class CardClickFilter : public QObject {
 public:
  CardClickFilter(std::function<void()> onActivate, QObject* parent)
      : QObject(parent), onActivate_(std::move(onActivate)) {}

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    switch (event->type()) {
      case QEvent::MouseButtonPress: {
        // THE PRESS IS CONSUMED, so the release is guaranteed to arrive here even though the dialog's own
        // handler starts a system move on a left press. Without this the card's activation was decided by
        // whichever handler the platform delivered first, and a click on a card did nothing.
        auto* me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::LeftButton) {
          pressed_ = true;
          return true;
        }
        break;
      }
      case QEvent::MouseButtonRelease: {
        auto* me = static_cast<QMouseEvent*>(event);
        // Release inside the card, which is what a button does - a press that drags off must not fire.
        if (me->button() == Qt::LeftButton && pressed_) {
          pressed_ = false;
          if (watched->isWidgetType()) {
            auto* w = static_cast<QWidget*>(watched);
            if (w->rect().contains(me->position().toPoint())) {
              onActivate_();
              return true;
            }
          }
        }
        break;
      }
      case QEvent::KeyPress: {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Space) {
          onActivate_();
          return true;
        }
        break;
      }
      default:
        break;
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  std::function<void()> onActivate_;
  bool pressed_ = false;
};

// The SPU's native rate, the same constant the live path and the Win32 export used. Given to the Player
// and to `writeWav` from ONE place, so a WAV's header cannot claim a rate the render did not use.
constexpr unsigned kSampleRate = 44100;

// The core's `std::string` failure text as a `QString*` failure text.
void setError(QString* error, const std::string& message) {
  if (error != nullptr) *error = QString::fromStdString(message);
}

// A core error with no prose of its own (MIDI and SF2 set one; the edit path always does). The code name
// is the honest fallback — it is stable and machine-readable, which is more than an empty message is.
void setError(QString* error, const akseq::base::Error& failure) {
  if (error == nullptr) return;
  *error = failure.detail.empty() ? QString::fromStdString(akseq::base::codeName(failure.code))
                                  : QString::fromStdString(failure.detail);
}

// Ensure the chosen file carries `extension`. The dialog's own filter already suggests it and
// `DefaultSuffix` would apply it on close, but those are two separate mechanisms and a user who types a
// bare name into the filename box can bypass both — and the core writers key off the path they are
// given, not off a filter.
[[nodiscard]] QString withExtension(const QString& path, const QString& extension) {
  if (path.isEmpty()) return path;
  if (QFileInfo(path).suffix().compare(extension, Qt::CaseInsensitive) == 0) return path;
  return path + QLatin1Char('.') + extension;
}

// A short bridge over the catalog, so a dialog title reads like the title it is. Named `locText` rather than
// `text` because `exportManifest` already declares a local `std::string text`, and a helper that is shadowed
// in one function is the kind of thing that compiles quietly and then misleads the next reader.
[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

// One filter per dialog, built as a list rather than a literal so the wildcard and the description
// cannot drift apart. The "All files" tail is catalogued too: it is the second line of every one of these
// dialogs, and it was the last English word in an otherwise translated dialog (docs/21).
[[nodiscard]] QString fileFilter(const QString& description, const QString& wildcards) {
  return QStringLiteral("%1 (%2);;%3").arg(description, wildcards, locText("io.filter.allFiles"));
}

// ASK, then MODIFY IN PLACE. Built as an instance rather than through `QFileDialog::getSaveFileName`
// because the static helper has no way to PRESELECT the suggested filename while still using the native
// dialog. `selectFile` is what puts the name in the box, and `selectedFiles()` reads the result back as
// a local path.
//
// The native dialog is used because that is what the platform expects of a save sheet: the Win32 shell
// went to the trouble of `IFileSaveDialog` for exactly this reason, and a Qt-styled dialog here would be
// a visible regression in shell integration for no gain.
[[nodiscard]] bool chooseSaveFile(QWidget* parent, const QString& title, const QString& filter,
                                  const QString& targetedSuffix, const QString& suggestedName,
                                  QString& chosenPath) {
  QFileDialog dialog(parent, title);
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setFileMode(QFileDialog::AnyFile);
  dialog.setNameFilter(filter);
  dialog.setDefaultSuffix(targetedSuffix);
  dialog.selectFile(suggestedName);
  dialog.setOption(QFileDialog::DontConfirmOverwrite, false);
  if (dialog.exec() != QDialog::Accepted) return false;

  const QStringList selected = dialog.selectedFiles();
  if (selected.isEmpty()) return false;
  chosenPath = selected.first();
  return !chosenPath.isEmpty();
}

[[nodiscard]] bool chooseOpenFile(QWidget* parent, const QString& title, const QString& filter,
                                  QString& chosenPath) {
  chosenPath = QFileDialog::getOpenFileName(parent, title, QString(), filter);
  return !chosenPath.isEmpty();
}

// ---------------------------------------------------------------------------
// WAV rendering
// ---------------------------------------------------------------------------

// THE SAME RENDER THE MONITOR PATH MAKES, INCLUDING MUTE, SOLO AND THE MIXER.
//
// This does NOT call `play::renderPcm`. That convenience wrapper builds a fresh `Player` and hands it no
// mask, which is precisely how the Win32 shell's export came to be the full mix — solo a track, export,
// and get every track back. The state is pushed onto the Player exactly as `Playback::load` does it, so
// what lands in the file is what the user was listening to.
[[nodiscard]] std::vector<std::int16_t> renderForExportImpl(const akseq::codec::akao::Sequence& seq,
                                                           const akseq::play::PlayerOptions& options,
                                                           const ExportRenderState& state) {
  akseq::play::Player player(seq, options);
  player.setMutedTracks(state.muteMask);
  for (int track = 0; track < akseq::play::Player::kMixerTracks; ++track) {
    player.setTrackGain(track, state.gain[static_cast<std::size_t>(track)]);
    player.setTrackPan(track, state.pan[static_cast<std::size_t>(track)]);
  }
  player.setModulationScale(state.modulationScale);
  player.setReverbBypassed(state.reverbBypassed);

  // The frame count the Win32 export used, kept identical on purpose: the export must end where the song
  // says it ends, with the same tenth-of-a-second tail for the release.
  const double seconds = std::max(0.0, player.totalSeconds());
  const std::size_t frames = static_cast<std::size_t>(seconds * options.sampleRate) +
                             static_cast<std::size_t>(options.sampleRate) / 10;
  std::vector<std::int16_t> pcm(frames * 2, 0);
  if (frames > 0) player.render(pcm.data(), frames);
  return pcm;
}

}  // namespace

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

std::string songPathString(const QString& path) { return path.toUtf8().toStdString(); }

std::filesystem::path songPath(const QString& path) {
  // From QString's UTF-16, not from a UTF-8 `std::string`. On Windows `std::filesystem::path`'s native
  // encoding is UTF-16, so `toStdWString()` is exact and lossless; `toStdString()` here would turn a
  // non-ASCII song path into one the OS cannot open.
  return std::filesystem::path(path.toStdWString());
}

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------

bool importMidi(QWidget* parent, akseq::codec::akao::Sequence& seq,
                const akseq::config::InstrumentModel& model,
                const std::vector<std::uint8_t>& image, QString* error) {
  if (error != nullptr) error->clear();
  // Accepted for interface parity with the shell's own state, and deliberately unread: the core's import
  // takes a path and a model, and nothing about the flattened program changes how a MIDI decodes. It is
  // named rather than omitted so the signature says "this needs nothing from the song image" instead of
  // leaving a caller to wonder whether it was forgotten.
  (void)image;

  QString path;
  const QString filter = fileFilter(locText("io.filter.midi"), QStringLiteral("*.mid *.midi"));
  if (!chooseOpenFile(parent, locText("io.title.importMidi"), filter, path)) return false;

  // Into a LOCAL, then moved out on success only. A failed import must not leave the caller's song
  // half-replaced, and `midi::importMidi` writing straight into `seq` would do exactly that.
  akseq::codec::akao::Sequence imported;
  std::string failure;
  if (!akseq::midi::importMidi(songPathString(path), imported, model, &failure)) {
    setError(error, failure.empty() ? std::string("MIDI import failed") : failure);
    return false;
  }
  seq = std::move(imported);
  return true;
}

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------

bool exportMidi(QWidget* parent, const akseq::codec::akao::Sequence& seq,
                const akseq::config::InstrumentModel& model, const QString& suggestedName,
                const akseq::edit::NoteVelocities* velocities, QString* error) {
  if (error != nullptr) error->clear();

  // Matches the Win32 shell's own default, which fell back to "song" for a song with no source file.
  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.mid");

  QString path;
  const QString filter = fileFilter(locText("io.filter.midi"), QStringLiteral("*.mid"));
  if (!chooseSaveFile(parent, locText("io.title.exportMidi"), filter, QStringLiteral("mid"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("mid"));

  std::string failure;
  if (!akseq::midi::exportMidi(songPathString(path), seq, model, velocities, &failure)) {
    setError(error, failure.empty() ? std::string("MIDI export failed") : failure);
    return false;
  }
  return true;
}

bool exportSf2(QWidget* parent, const akseq::play::AkaoBank& bank,
               const akseq::config::InstrumentModel& model, const QString& suggestedName,
               QString* error) {
  if (error != nullptr) error->clear();

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.sf2");

  QString path;
  const QString filter = fileFilter(locText("io.filter.sf2"), QStringLiteral("*.sf2"));
  if (!chooseSaveFile(parent, locText("io.title.exportSf2"), filter, QStringLiteral("sf2"), name,
                      path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("sf2"));

  std::string failure;
  if (!akseq::sf2::exportSf2(songPathString(path), bank, model, &failure)) {
    setError(error, failure.empty() ? std::string("SF2 export failed") : failure);
    return false;
  }
  return true;
}

bool exportWav(QWidget* parent, const akseq::codec::akao::Sequence& seq,
               const std::vector<std::uint8_t>& image,
               const std::shared_ptr<const akseq::play::AkaoBank>& bank, double playbackSeconds,
               double fadeSeconds, const ExportRenderState& state, const QString& suggestedName,
               QString* error) {
  if (error != nullptr) error->clear();

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.wav");

  QString path;
  const QString filter = fileFilter(locText("io.filter.wav"), QStringLiteral("*.wav"));
  if (!chooseSaveFile(parent, locText("io.title.exportWav"), filter, QStringLiteral("wav"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("wav"));

  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = bank;
  // The image is handed to the Player as a NON-OWNING span, so it has to outlive the render below —
  // which it does, because it is the caller's vector. The bank may be null: the Player then falls back
  // to its synthetic preview bank rather than failing the export.
  options.image = image;
  options.playbackSeconds = playbackSeconds;
  options.fadeSeconds = fadeSeconds;
  options.reverbWetPercent = state.reverbWetPercent;

  const std::vector<std::int16_t> pcm = renderForExportImpl(seq, options, state);
  if (pcm.empty() || !akseq::play::writeWav(songPathString(path), pcm, kSampleRate)) {
    setError(error, "WAV export failed: " + path.toStdString());
    return false;
  }
  return true;
}

bool exportPsf(QWidget* parent, const QString& sourcePath, const akseq::codec::akao::Sequence& edited,
               const std::vector<std::uint8_t>& flattened, const std::vector<akseq::edit::Shift>& shifts,
               const QString& suggestedName, QString* error) {
  if (error != nullptr) error->clear();

  // The container cannot be invented: `edit::exportSong` patches the sequence into the SOURCE song's own
  // program, preserving the tags, reserved bytes and library references that make the file loadable.
  // Without a source there is nothing to build from, and writing a fresh container instead would produce
  // exactly the "looks fine and will not load" file the Win32 comment warns about.
  if (sourcePath.isEmpty()) {
    setError(error, "No source song to build the PSF container from");
    return false;
  }

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) {
    const QString stem = QFileInfo(sourcePath).completeBaseName();
    name = (stem.isEmpty() ? QStringLiteral("song") : stem) + QStringLiteral("_edited.minipsf");
  }

  QString path;
  const QString filter = fileFilter(locText("io.filter.psf"), QStringLiteral("*.minipsf *.psf"));
  if (!chooseSaveFile(parent, locText("io.title.exportPsf"), filter, QStringLiteral("minipsf"), name,
                      path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("minipsf"));

  const akseq::base::Result<akseq::edit::ExportReport> report =
      akseq::edit::exportSong(songPath(sourcePath), edited, flattened, songPath(path), shifts);
  if (!report.ok()) {
    setError(error, report.error.detail.empty() ? std::string("PSF export failed")
                                                : report.error.detail);
    return false;
  }
  return true;
}

bool exportManifest(QWidget* parent, const akseq::config::InstrumentModel& model,
                    const QString& suggestedName, QString* error) {
  if (error != nullptr) error->clear();

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("instruments.manifest");

  QString path;
  const QString filter =
      fileFilter(locText("io.filter.manifest"), QStringLiteral("*.manifest *.txt *.json"));
  if (!chooseSaveFile(parent, locText("io.title.exportManifest"), filter,
                      QStringLiteral("manifest"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("manifest"));

  // `writeManifest`/`parseManifest` are the pair. The plan calls this "formatManifest", but no such
  // symbol exists in the tree — see io_dialogs.h.
  const std::string text = akseq::config::writeManifest(model);

  // UTF-8 bytes, exactly what the core produced: the manifest's values are user text and the parser is
  // told nothing about an encoding, so a conversion here would be a second interpretation of the same
  // bytes.
  const QByteArray bytes = QByteArray::fromStdString(text);
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    setError(error, "Could not open the manifest for writing: " + path.toStdString());
    return false;
  }
  const qint64 written = file.write(bytes);
  if (written != bytes.size() || !file.flush()) {
    setError(error, "The manifest was not written in full: " + path.toStdString());
    file.close();
    // A short write leaves a file the parser would half-read, which is worse than none — `writeManifest`
    // is a plain string, not a container with its own atomic write, so this is the one place in the
    // module that has to clean up after itself.
    file.remove();
    return false;
  }
  file.close();
  return true;
}

// ---------------------------------------------------------------------------
// Open Choice Modal
// ---------------------------------------------------------------------------

OpenChoiceDialog::OpenChoiceDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent) {
  setWindowTitle(QString::fromStdString(akseq::loc::tr("open.title")));
  // NO OS CAPTION. The shell has no title bar and neither does this: the strip below is the dialog's own,
  // with the prompt on the left and a ✕ on the right, and a drag on that strip moves the window
  // (`mousePressEvent`). Putting the Win32 caption back is what made this modal look like a different
  // application from the window behind it.
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(500);
  setStyleSheet(theme.dialogStyleSheet());

  auto* col = new QVBoxLayout(this);
  col->setContentsMargins(20, 18, 20, 20);
  col->setSpacing(12);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("open.prompt")), this);
  prompt->setObjectName(QStringLiteral("openPrompt"));
  topRow->addWidget(prompt);
  topRow->addStretch(1);

  auto* closeBtn = new QPushButton(QStringLiteral("\u2715"), this);
  closeBtn->setObjectName(QStringLiteral("modalCloseButton"));
  closeBtn->setFixedSize(24, 24);
  closeBtn->setCursor(Qt::PointingHandCursor);
  closeBtn->setToolTip(QString::fromStdString(akseq::loc::tr("dialog.cancel")));
  connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
  topRow->addWidget(closeBtn);

  col->addLayout(topRow);
  col->addSpacing(2);

  // A CARD. The two lines are laid out inside the button, inset by the card's own margins so the text is
  // not flush against the border, and both labels are flat (the stylesheet makes every QLabel
  // transparent). Repeating this twice is deliberate: two cards that must look identical are easier to
  // keep identical than a factory that both call sites would have to agree on.
  // A CARD. A `QFrame`, not a `QPushButton` with a layout inside it.
  //
  // A button that has no text and no icon sizes itself from its own (empty) hint and CLAMPS any layout
  // inside it - measured: the two labels collapsed into one overlapping line and `setFixedHeight` on the
  // layout's hint did not help, because the button had already clamped it. A frame has no such notion and
  // simply honours its layout, which is what makes this readable.
  //
  // The card is still one click target: the frame takes the mouse, and the labels inside are transparent
  // to it so a click anywhere on the card reaches the card.
  // A CARD: the PLATFORM on the left as plain bold text (no plate, no box), then the two sentences, then
  // a chevron marking it as a way in. The platform word is the one thing on the card that is not a
  // sentence, so it is the thing the eye lands on when scanning three choices.
  const auto addCard = [&](const char* platform, const char* titleKey, const char* descKey,
                           OpenChoice choice) {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("openCard"));
    card->setCursor(Qt::PointingHandCursor);
    card->setFocusPolicy(Qt::StrongFocus);
    card->setAttribute(Qt::WA_Hover, true);

    auto* cardRow = new QHBoxLayout(card);
    cardRow->setContentsMargins(16, 12, 16, 12);
    cardRow->setSpacing(14);

    auto* badge = new QLabel(QString::fromLatin1(platform), card);
    badge->setObjectName(QStringLiteral("openCardPlatformLabel"));
    badge->setMinimumWidth(82);
    badge->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    badge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    cardRow->addWidget(badge);

    auto* textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(3);

    auto* cardTitle = new QLabel(QString::fromStdString(akseq::loc::tr(titleKey)), card);
    cardTitle->setObjectName(QStringLiteral("openCardTitle"));
    cardTitle->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    textCol->addWidget(cardTitle);

    auto* cardDesc = new QLabel(QString::fromStdString(akseq::loc::tr(descKey)), card);
    cardDesc->setObjectName(QStringLiteral("openCardDesc"));
    cardDesc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    textCol->addWidget(cardDesc);

    cardRow->addLayout(textCol, 1);

    auto* arrow = new QLabel(QStringLiteral("\u203a"), card);
    arrow->setObjectName(QStringLiteral("openCardArrow"));
    arrow->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    cardRow->addWidget(arrow, 0, Qt::AlignVCenter);

    auto onPick = [this, choice]() {
      choice_ = choice;
      accept();
    };
    card->installEventFilter(new CardClickFilter(std::move(onPick), card));
    col->addWidget(card);
  };

  // THE CARD ORDER THE USER SPECIFIED: FC/NES, then SFC/SNES, then PSX.
  addCard("FC/NES", "open.nes", "open.nes.desc", OpenChoice::NesRom);
  addCard("SFC/SNES", "open.rom", "open.rom.desc", OpenChoice::Rom);
  addCard("PSX", "open.folder", "open.folder.desc", OpenChoice::Folder);

  col->addSpacing(6);
  auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.cancel")), this);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  col->addWidget(cancelBtn, 0, Qt::AlignRight);
}

// ---------------------------------------------------------------------------
// Instrument Mapping Modal
// ---------------------------------------------------------------------------

InstrumentMappingDialog::InstrumentMappingDialog(
    const Theme& theme,
    const std::vector<int>& usedSnesPrograms,
    const std::map<int, std::string>& snesNames,
    const std::map<int, int>& snesGmPatches,
    const akseq::config::InstrumentModel& ff7Model,
    QWidget* parent,
    const std::map<int, akseq::config::InstrumentKind>& snesKinds,
    const ImportPreviewBanks& previewBanks)
    : QDialog(parent), banks_(previewBanks) {
  setWindowTitle(QString::fromStdString(akseq::loc::tr("map.title")));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(540);
  setMinimumHeight(400);
  // It took a Theme and discarded it, so this modal came out in Qt's default styling. Same shared sheet as
  // the other modals.
  setStyleSheet(theme.dialogStyleSheet());

  auto* col = new QVBoxLayout(this);
  col->setContentsMargins(18, 18, 18, 18);
  col->setSpacing(12);

  // THE HEADER IS A PASSIVE CARD (`dialogCard`, which has no hover state), not the clickable `openCard`.
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogCard"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("map.prompt")), headerFrame);
  prompt->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(prompt);
  titleRow->addStretch(1);

  auto* closeBtn = new QPushButton(QStringLiteral("\u2715"), headerFrame);
  closeBtn->setObjectName(QStringLiteral("modalCloseButton"));
  closeBtn->setFixedSize(24, 24);
  closeBtn->setCursor(Qt::PointingHandCursor);
  connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
  titleRow->addWidget(closeBtn);

  headerLayout->addLayout(titleRow);

  auto* subprompt =
      new QLabel(QString::fromStdString(akseq::loc::tr("map.replaceSoundbank.desc")), headerFrame);
  subprompt->setObjectName(QStringLiteral("openCardDesc"));
  subprompt->setWordWrap(true);
  headerLayout->addWidget(subprompt);

  col->addWidget(headerFrame);

  auto* scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  // THE VIEWPORT IS A PLAIN QWidget: with no rule it paints the palette's darkest colour, which is the
  // "near-black band behind the rows" this modal was reported for.
  scroll->setStyleSheet(QStringLiteral("QScrollArea, QScrollArea > QWidget, QScrollArea > QWidget > QWidget"
                                       " { background: %1; }")
                            .arg(theme.panelBg.name()));
  auto* scrollWidget = new QWidget(scroll);
  auto* form = new QFormLayout(scrollWidget);
  form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  // Collect all FF7 instruments for dropdown. ROW 0 IS NOT AN INSTRUMENT: it is the "no suggestion"
  // placeholder, and its program value is -1. The modal used to leave every row it could not match on
  // the FIRST instrument in this list, which reads as a deliberate choice and is not: with the
  // placeholder, "nothing matched" is a state the user can see and can leave alone.
  QStringList ff7Options;
  std::vector<int> ff7ProgValues;
  ff7Options.push_back(QString::fromStdString(akseq::loc::tr("map.noSuggestion")));
  ff7ProgValues.push_back(-1);
  for (const auto& inst : ff7Model.instruments) {
    QString label = QStringLiteral("%1: %2").arg(inst.program).arg(QString::fromStdString(inst.name));
    if (inst.generalMidiPatch >= 0) {
      label += QStringLiteral(" (GM %1)").arg(inst.generalMidiPatch);
    }
    ff7Options.push_back(label);
    ff7ProgValues.push_back(inst.program);
  }
  if (ff7ProgValues.size() == 1) {
    for (int p = 0; p < 128; ++p) {
      ff7Options.push_back(QString::fromStdString(
          akseq::loc::tr("map.program", {{"number", std::to_string(p)}})));
      ff7ProgValues.push_back(p);
    }
  }

  for (int snesId : usedSnesPrograms) {
    // The ROM often names a SNES program; when it does not, the fallback label is a catalog sentence rather
    // than an English "Instrument 12" built from a bare std::string (docs/21).
    std::string sName =
        akseq::loc::tr("map.unnamedInstrument", {{"id", std::to_string(snesId)}});
    auto itN = snesNames.find(snesId);
    if (itN != snesNames.end() && !itN->second.empty()) sName = itN->second;

    int gm = -1;
    auto itG = snesGmPatches.find(snesId);
    if (itG != snesGmPatches.end()) gm = itG->second;

    // THE KIND, which is a HARD FILTER in the search: a drum never answers a melodic name or the reverse.
    // A caller that knows the flag passes it; otherwise it is inferred from the name and the patch, and
    // FF4SNES/instruments.json marks its drums with patch 128, which is what makes that work.
    akseq::config::InstrumentKind kind = akseq::config::inferInstrumentKindFromName(sName, gm);
    const auto itK = snesKinds.find(snesId);
    if (itK != snesKinds.end()) kind = itK->second;

    QString label = QStringLiteral("#%1 %2").arg(snesId).arg(QString::fromStdString(sName));
    if (gm >= 0) label += QStringLiteral(" [GM %1]").arg(gm);

    auto* combo = new QComboBox(scrollWidget);
    combo->addItems(ff7Options);

    // THE CLOSEST FF7 SAMPLE, BY NAME. This replaced `instrumentForGm(0, gm)` followed by a substring
    // test: the GM lookup only searched bank 0 and the substring test only fired when the SNES name
    // happened to be contained in the FF7 name, so everything else landed on row 0.
    int bestIdx = 0;
    const akseq::config::InstrumentMatch match =
        akseq::config::matchInstrumentForName(ff7Model, sName, gm, 0, kind);
    if (match.instrument != nullptr) {
      for (std::size_t i = 0; i < ff7ProgValues.size(); ++i) {
        if (ff7ProgValues[i] == match.instrument->program) {
          bestIdx = static_cast<int>(i);
          break;
        }
      }
    }
    // `bestIdx == 0` after the search means the winning program is not in the list at all, which a model
    // built from the same instruments cannot produce; it is treated as "no suggestion" rather than as a
    // match, so a marking can never land on the placeholder row.
    if (match.instrument != nullptr && bestIdx > 0) {
      // MARKED, not just selected: the entry itself carries a suffix from the catalog, so a row that was
      // matched looks different from a row that was left alone. The score and the diagnostic reason go in
      // the tooltip - the sentence the user reads comes from `locales/*.txt`, the reason does not.
      const QString suffix = QString::fromStdString(
          akseq::loc::tr(match.approximate ? "map.matchApprox" : "map.matchBest"));
      QString marked = ff7Options[bestIdx];
      marked += QStringLiteral(" - ") + suffix;
      combo->setItemText(bestIdx, marked);
      // A MATCH WITH NO NAME EVIDENCE IS NOT "chosen by name": the tier says the name contributed
      // nothing and the GM patch alone decided, and the sentence the user reads has to say so or it is a
      // claim the search cannot support.
      QString tip = QString::fromStdString(akseq::loc::tr(
          match.nameTier > 0 ? "map.matchTooltip" : "map.matchGmTooltip",
          {{"score", std::to_string(match.score)}}));
      if (!match.reason.empty()) {
        tip += QStringLiteral("\n") + QString::fromStdString(match.reason);
      }
      if (match.drumFilterRejected) {
        tip += QStringLiteral("\n") + QString::fromStdString(akseq::loc::tr("map.matchKindRejected"));
      }
      combo->setItemData(bestIdx, tip, Qt::ToolTipRole);
      combo->setToolTip(tip);
    } else {
      combo->setToolTip(QString::fromStdString(akseq::loc::tr("map.noSuggestion.desc")));
    }
    combo->setCurrentIndex(bestIdx);
    combos_[snesId] = combo;
    // THE ROW'S SAMPLE IS WHAT THE CHOICE IS ABOUT, so changing it auditions the input side. The engine
    // owns its own stream and stops it on the next change, in done() and in its destructor.
    form->addRow(label, combo);
  }

  scrollWidget->setLayout(form);
  scroll->setWidget(scrollWidget);
  col->addWidget(scroll, 1);

  // ONE place that reads the rows into the result, so the two accept buttons cannot drift apart. A row
  // left on the "no suggestion" placeholder is OMITTED from the mapping rather than stored as a guess:
  // the converter then applies its own default for that program, which is the behaviour the mapping had
  // before for an unknown id, but here it is a state the user chose on purpose and can see.
  const auto collect = [this, ff7ProgValues]() {
    result_.mapping.clear();
    for (auto& [snesId, combo] : combos_) {
      const int idx = combo->currentIndex();
      if (idx < 0 || idx >= static_cast<int>(ff7ProgValues.size())) {
        result_.mapping[snesId] = snesId;
        continue;
      }
      if (ff7ProgValues[idx] < 0) continue;  // the placeholder: no suggestion
      result_.mapping[snesId] = ff7ProgValues[idx];
    }
  };

  // Bottom action bar
  auto* btnRow = new QHBoxLayout();

  auto* replaceBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.replaceSoundbank")), this);
  replaceBtn->setToolTip(QString::fromStdString(akseq::loc::tr("map.replaceSoundbank.desc")));
  replaceBtn->setStyleSheet(QStringLiteral("font-weight: bold;"));
  replaceBtn->setDefault(true);
  connect(replaceBtn, &QPushButton::clicked, this, [this, collect]() {
    result_.accepted = true;
    result_.replaceSoundbank = true;
    collect();
    accept();
  });
  btnRow->addWidget(replaceBtn);

  btnRow->addStretch(1);

  auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.cancel")), this);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  btnRow->addWidget(cancelBtn);

  auto* applyBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.apply")), this);
  applyBtn->setStyleSheet(QStringLiteral("font-weight: bold;"));
  connect(applyBtn, &QPushButton::clicked, this, [this, collect]() {
    result_.accepted = true;
    result_.replaceSoundbank = false;
    collect();
    accept();
  });
  btnRow->addWidget(applyBtn);

  col->addLayout(btnRow);
}

QString InstrumentMappingDialog::tooltipFor(int snesId) const {
  const auto it = combos_.find(snesId);
  if (it == combos_.end() || it->second == nullptr) return QString();
  return it->second->toolTip();
}

}  // namespace akseq::ui

// ---------------------------------------------------------------------------------------------
// RESTORED AFTER AN ACCIDENT: this file was reverted from git with `git checkout` while it held
// uncommitted work, which removed these three definitions (the header still declares them and
// shell.cpp still calls them, so the app would not link). They are reconstructed from the header's
// contract and from the call sites in shell.cpp; the ORIGINAL bodies should be re-applied by their
// author. The export path below is the one this file used (an image-less model is laid out first,
// then exportSong writes the container and runs the bank rewrite).
// ---------------------------------------------------------------------------------------------
#include <QDir>
#include <QFileDialog>
#include <akseq/codec/akao/akao_encode.h>
#include <QFileInfo>

namespace akseq::ui {


namespace {
QString& psfSavePathOverride() {
  static QString path;
  return path;
}
}  // namespace

void setSavePathOverrideForCheck(QString path) { psfSavePathOverride() = std::move(path); }

QString choosePsfSavePath(QWidget* parent, const QString& sourcePath, const QString& suggestedName) {
  if (!psfSavePathOverride().isEmpty()) return psfSavePathOverride();
  const QFileInfo info(sourcePath);
  const QString suggested = info.absolutePath() + QLatin1Char('/') + suggestedName;
  // Literal, not a catalog key, deliberately: a reconstruction must not invent a translation id.
  return QFileDialog::getSaveFileName(parent, QStringLiteral("Export PSF"), suggested,
                                      QStringLiteral("PSF files (*.minipsf *.psf)"));
}

bool exportPsfToPath(const QString& sourcePath, const akseq::codec::akao::Sequence& edited,
                     const std::vector<std::uint8_t>& flattened,
                     const std::vector<akseq::edit::Shift>& shifts, const QString& outPath,
                     QString* error,
                     const std::function<bool(std::vector<std::uint8_t>&, std::string*)>& rewriteImage) {
  const auto setError = [error](const std::string& why) {
    if (error != nullptr) *error = QString::fromStdString(why);
  };
  if (sourcePath.isEmpty()) {
    setError("No source song to build the PSF container from");
    return false;
  }
  const QFileInfo srcInfo(sourcePath);
  const QString absSourcePath =
      (srcInfo.isRelative() && srcInfo.exists()) ? srcInfo.absoluteFilePath() : sourcePath;

  // AN IMPORTED NES SONG IS A MODEL WITH NO BYTE IMAGE: give it one, or exportSong refuses it before it
  // writes a byte. Sequences that already carry an image are passed through untouched.
  akseq::codec::akao::Sequence laidOut;
  const akseq::codec::akao::Sequence* toExport = &edited;
  if (edited.length == 0) {
    laidOut = edited;
    akseq::codec::akao::layoutImageLessSequence(laidOut);
    toExport = &laidOut;
  }

  const akseq::base::Result<akseq::edit::ExportReport> report = akseq::edit::exportSong(
      std::filesystem::path(absSourcePath.toStdString()), *toExport,
      std::span<const std::uint8_t>(flattened), std::filesystem::path(outPath.toStdString()),
      std::span<const akseq::edit::Shift>(shifts), rewriteImage);
  if (!report.ok()) {
    setError(report.error.detail.empty() ? std::string("PSF export failed") : report.error.detail);
    return false;
  }
  return true;
}

}  // namespace akseq::ui

// ---------------------------------------------------------------------------------------------
// More of the same accident: these five bodies were in this file's reverted content. They are
// BASE-CLASS PASS-THROUGHS on purpose - restoring the build without inventing UI behaviour. The
// drag-to-move, centring and preview-stop niceties the originals carried have to be re-applied by
// their author; nothing else in the app depends on them linking.
// ---------------------------------------------------------------------------------------------
#include <QMouseEvent>
#include <QShowEvent>

namespace akseq::ui {


InstrumentMappingDialog::~InstrumentMappingDialog() = default;

// ONE PLACE THAT CANNOT BE SKIPPED. Accept, Cancel and Escape all arrive here, so a mapping the user
// REJECTED can never be left standing in `result_` for the shell to act on - that was the "Cancel still
// imports the song" report, and it is why this is an override rather than a guard at four call sites.
void InstrumentMappingDialog::done(int result) {
  if (result != QDialog::Accepted) {
    result_ = InstrumentMappingResult{};
  }
  QDialog::done(result);
}

// CENTRED OVER THE WINDOW, which is where a modal belongs. Shown without this it lands at the window
// manager's default offset - the corner of the screen, over the rail - which reads as a stray panel.
void InstrumentMappingDialog::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  if (QWidget* owner = parentWidget(); owner != nullptr) {
    move(owner->window()->geometry().center() - rect().center());
  }
}
void InstrumentMappingDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
      windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}
// A DRAG ON THE HEADER STRIP MOVES THE WINDOW. Bounded to the top 36px so a press that lands on a CARD
// cannot be swallowed by the window manager - the defect that made the three choices unclickable.
void OpenChoiceDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
      windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui

// ---------------------------------------------------------------------------------------------