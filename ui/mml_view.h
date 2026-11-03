// MmlView — the sequence as text (docs/14-mml-view.md, docs/17 Q5).
//
// The text and the token positions come from ONE pass: `akseq::mml::toMml(seq, &spans)` writes both,
// so there is no second source of truth for where a token is. That is what lets this view highlight
// exactly one token per track at the playhead tick without parsing the text again or keeping its own
// copy of the layout — and it is why a change to the wrapping or to a spelling cannot move the text
// without moving the span with it.
//
// EDITING. The view is now an editor, which the user asked for ("there's no Edit button anymore, and the
// text is not editable"). The split of responsibility is the same one `ModulationDialog` uses and the same
// one the Win32 shell's Edit/Apply/Cancel implied:
//
//   * the VIEW owns the text, the caret and the invalid-token highlighting;
//   * the VIEW NEVER TOUCHES THE SEQUENCE. `editedSequence()` parses into a copy and hands it back;
//   * the SHELL decides whether to commit it, and does so through `applyModelChange` so the edit lands in
//     the undo stack like every other edit.
//
// That boundary matters because `fromMml` can refuse — it rejects a token whose byte width or count
// disagrees with the event it would write — and a view that wrote to the sequence directly would leave a
// half-applied edit with no undo record.

#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/mml/mml.h"

#include <QPlainTextEdit>
#include <string>
#include <vector>

namespace akseq::ui {

class MmlView : public QPlainTextEdit {
  Q_OBJECT

 public:
  explicit MmlView(QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  // Rebuild the document. Called when the sequence changes — an edit invalidates the text, because the
  // text IS the sequence.
  void setSequence(const akseq::codec::akao::Sequence* seq);
  // Highlight the token under the playhead. Cheap: it walks the spans and touches nothing else, so it
  // is safe to call at frame rate.
  void setPlayheadTick(std::int32_t tick);

  // --- editing ---------------------------------------------------------------------------------
  // Apply = commit. Entering apply mode makes the document writable and shows the buttons the Win32 pane
  // had; the shell owns the buttons, so this is the state they act on.
  void setEditing(bool editing);
  [[nodiscard]] bool editing() const { return editing_; }
  // Parse the CURRENT text over the shape the document was generated from. `image` is the flattened
  // program the shape was decoded from — `fromMml` needs it because `shape.offset` indexes it. Returns
  // false with `error` set when the parser refuses, which is a normal outcome for text a user is part-way
  // through typing: the pane keeps the text and shows why rather than discarding the work.
  [[nodiscard]] bool editedSequence(akseq::codec::akao::Sequence* out,
                                    const std::vector<std::uint8_t>& image, std::string* error) const;
  // The text as it stands, for a status readout or a check.
  [[nodiscard]] QString currentText() const { return toPlainText(); }

  [[nodiscard]] bool hasDocument() const { return !documentText_.isEmpty(); }
  [[nodiscard]] int spanCount() const { return static_cast<int>(spans_.size()); }
  // Show that the pane is editable with a RED OUTLINE around it, rather than by replacing the layout.
  // "it's really not great when someone clicks Edit and the entire layout changes to a text file. If
  // possible, it would be best to keep the view exactly the same."
  void setInvalidFlash(bool invalid);
  // The tick under a document position, or -1 when the click was not on a token (a tag line, a comment,
  // whitespace). `spans_` records each token's byte range and its tick, which is what makes this a lookup
  // rather than a re-parse.
  [[nodiscard]] std::int32_t tickAtPosition(int position) const;
  // The `#track N` header a document position falls under, or -1. `#track` lines produce no spans by
  // construction (toMml's own comment says so), so a header hit is "a position before the first span of
  // that block" — resolved by walking the spans and taking the last track whose first token starts after
  // the position.
  [[nodiscard]] int trackHeaderAtPosition(int position) const;
  // TWO different numbers, and mixing them up is what made --report claim "soundingTracks=111" for a
  // 13-track song. `soundingCount_` is how many SPANS contain the playhead; this is how many distinct
  // TRACKS do, counted as a set. The accessor returned the span count, so the track figure was really the
  // token figure — plausible-looking, always wrong, and invisible because nothing compared it to the
  // track count.
  [[nodiscard]] int soundingSpanCount() const { return soundingCount_; }
  // How many distinct tracks have a token containing the playhead tick. Every track plays at once, so more
  // than one token is sounding at any moment — highlighting a single one would be a lie about the music.
  [[nodiscard]] int soundingTrackCount() const { return soundingTrackCount_; }
  // The text of every sounding token, joined. For a status readout and for a check.
  [[nodiscard]] QString soundingText() const;

 signals:
  // A click landed on a token: jump the music there. Emitted only in NON-edit mode, because in edit mode a
  // click places the caret.
  void seekRequested(std::int32_t tick);
  // A `#track` header was clicked, with the mouse button that did it: left toggles mute, middle solos,
  // right un-mutes everything. Sent as the button rather than three signals because the three actions are
  // one gesture family on one target, and the shell can decide what each means.
  void trackHeaderClicked(int track, Qt::MouseButton button);

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  void applyHighlight();
  // Sets the editing rim (or clears it). Called on entering/leaving edit mode and by the flash's restore.
  void applyOutline();
  // THE PANE'S WHOLE SHAPE IN ONE PLACE: background, text and selection from the Theme, plus the 2px
  // invalid-flash border when `invalidFlash` is set. `setTheme`, `applyOutline` and `setInvalidFlash` all
  // go through this, so the flash can never again replace the theme sheet instead of layering on it.
  [[nodiscard]] QString textStyleSheet(bool invalidFlash) const;

  Theme theme_ = Theme::dark();
  QString documentText_;
  std::vector<akseq::mml::MmlTokenSpan> spans_;
  // The sequence the document was generated from, kept whole: `fromMml` needs a SHAPE to parse against —
  // the byte frame, lengths and event targets — and regenerating that from the text is impossible by
  // construction, because the text is what is being checked against it.
  akseq::codec::akao::Sequence shape_;
  bool hasShape_ = false;
  bool editing_ = false;
  // The last-applied outline state, so a repaint does not re-set the stylesheet on every playhead tick.
  bool styledOutline_ = false;
  std::int32_t playheadTick_ = 0;
  int soundingCount_ = 0;
  int soundingTrackCount_ = 0;
  QString soundingText_;
};

}  // namespace akseq::ui
