#include "mml_view.h"

#include <QFontDatabase>
#include <QTextBlock>
#include <QTimer>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextEdit>

#include <algorithm>

namespace akseq::ui {

MmlView::MmlView(QWidget* parent) : QPlainTextEdit(parent) {
  setReadOnly(true);
  setLineWrapMode(QPlainTextEdit::NoWrap);
  setFrameShape(QFrame::NoFrame);
  // A monospaced face, because the document is a column of aligned tokens and a proportional face
  // would destroy the alignment the format depends on being readable. Face and size come from Theme
  // (audit UI-25), not from a literal here.
  QFont mono = Theme::monoFont();
  setFont(mono);
  setTabStopDistance(4 * QFontMetricsF(mono).horizontalAdvance(QLatin1Char(' ')));
}

QString MmlView::textStyleSheet(bool invalidFlash) const {
  QString sheet = QStringLiteral("QPlainTextEdit { background: %1; color: %2; selection-background-color: %3;")
                      .arg(theme_.paneBg.name(), theme_.textPrimary.name(), theme_.accent.name());
  if (invalidFlash) {
    // The flash ADDS the border to the theme sheet. It used to replace the whole sheet with just the
    // border, which is how the pane lost its background, text and selection colours until the next theme
    // change (2026-11-03 audit).
    sheet += QStringLiteral(" border: 2px solid %1;").arg(theme_.playhead.name());
  }
  sheet += QLatin1Char('}');
  return sheet;
}

void MmlView::setTheme(const Theme& theme) {
  theme_ = theme;
  setStyleSheet(textStyleSheet(false));
  applyHighlight();
}

void MmlView::setSequence(const akseq::codec::akao::Sequence* seq) {
  if (seq == nullptr) {
    documentText_.clear();
    spans_.clear();
    clear();
    soundingCount_ = 0;
    soundingText_.clear();
    return;
  }

  // The SHAPE, kept whole. `fromMml` parses the text against the byte frame the document came from —
  // lengths, event targets, the container's own layout — so the sequence has to be retained, not just the
  // text. Regenerating the shape from the text is impossible by construction: the text is what is being
  // checked against it.
  shape_ = *seq;
  hasShape_ = true;

  // ONE call produces the text and the offsets. Asking for the spans is the whole point: the
  // alternative — parse the text afterwards to find the token — would be a second implementation of
  // the layout, and the two would drift.
  spans_.clear();
  std::string text = akseq::mml::toMml(*seq, &spans_);
  documentText_ = QString::fromStdString(text);

  // `setPlainText` resets the scroll position, so it is restored around the write. Losing the scroll
  // on every edit would make the pane unusable during editing.
  const int scroll = verticalScrollBar()->value();
  setPlainText(documentText_);
  verticalScrollBar()->setValue(scroll);

  soundingCount_ = 0;
  soundingText_.clear();
  applyHighlight();
}

void MmlView::setEditing(bool editing) {
  if (editing_ == editing) return;
  editing_ = editing;
  // Read-only by default is the safe state: a pane that accepts a keystroke while a song plays, and has
  // no Apply, would be a text box whose contents mean nothing. Editing is entered deliberately.
  setReadOnly(!editing);
  if (editing) setFocus(Qt::OtherFocusReason);
  // LEAVING EDIT MODE DISCARDS NOTHING AND REVERTS NOTHING. The caller has either applied the text to the
  // sequence (which rebuilds this document through `setSequence`) or cancelled. Restoring the original text
  // here as well would silently undo an apply that had already succeeded.
  //
  // THE VIEW DOES NOT CHANGE SHAPE. The complaint was that clicking Edit turned the pane into something that
  // looked like a different program — "it's really not great when someone clicks Edit and the entire layout
  // changes to a text file". So edit mode is signalled by an OUTLINE and nothing else: same font, same
  // colours, same wrapping, same scroll position.
  applyOutline();
}

void MmlView::applyOutline() {
  // THE RIM LIVES ON THE TAB NOW, NOT ON THE TEXT. The user: "When clicking Edit we were supposed to have a red
  // outline around the tab to show that the text is in edit mode. That's not here." This drew a 2px border on
  // the QPlainTextEdit, which is INSIDE the pane's button strip: what the user saw was a box around the text,
  // not around the tab, and the strip above it broke the frame. The shell owns the page and frames it (see
  // `setMmlRim` in `MainWindow::buildUi`), so this view keeps the STATE and no longer paints a rim of its own —
  // one rim, one owner.
  //
  // `styledOutline_` is kept because it is what says whether a rim is currently applied, which the playhead and
  // the highlight passes ask about; it is now set by whoever applies the rim.
  styledOutline_ = editing_;
  // RESTORE THE PANE'S THEME SHEET. The invalid flash used to overwrite the whole stylesheet with a 2px
  // border and then call this to clear it; when the rim moved to the tab this became a no-op, so the red
  // border never cleared AND the theme background/text/selection rules were lost until the next theme
  // change (2026-11-03 audit). Clearing the flash means re-applying `setTheme`'s sheet.
  setStyleSheet(textStyleSheet(false));
}

void MmlView::setInvalidFlash(bool invalid) {
  // "maybe make the outline of the pane flash and a status message at the bottom state 'invalid MML'."
  //
  // The FLASH is the outline changing colour and then restoring: a full animation would need a repeating
  // timer and a repaint budget for a signal whose whole job is to be noticed once. The status message is the
  // caller's, because the status bar belongs to the shell.
  if (!invalid) {
    applyOutline();
    return;
  }
  // The flash ADDS its border to the theme's own sheet, so the restore below has a base to come back to
  // (see `textStyleSheet`). Replacing the sheet with the border alone was the 2026-11-03 audit's bug.
  setStyleSheet(textStyleSheet(true));
  // Restore after a beat. `this` as the context object, so a destroyed view cannot be touched by a queued
  // restore.
  QTimer::singleShot(180, this, [this]() { applyOutline(); });
}

std::int32_t MmlView::tickAtPosition(int position) const {
  // Linear over the spans, which is what the highlight already does per tick. The alternative — a second
  // index — is one more thing that can disagree with the first.
  for (const akseq::mml::MmlTokenSpan& span : spans_) {
    if (position >= static_cast<int>(span.begin) && position < static_cast<int>(span.end)) {
      return span.startTick;
    }
  }
  return -1;
}

int MmlView::trackHeaderAtPosition(int position) const {
  // `#track N` lines carry NO spans ("passages with no tokens … produce no spans" — mml.h), so a header hit
  // is a position in the gap before a block's first token: the track whose first token begins after the
  // click is the block the click is heading into.
  int best = -1;
  std::size_t bestBegin = std::string::npos;
  for (const akseq::mml::MmlTokenSpan& span : spans_) {
    if (static_cast<int>(span.begin) > position && span.begin < bestBegin) {
      bestBegin = span.begin;
      best = span.track;
    }
  }
  return best;
}

void MmlView::mousePressEvent(QMouseEvent* event) {
  // EDIT MODE: a click places the caret, which is the base behaviour.
  if (editing_) {
    QPlainTextEdit::mousePressEvent(event);
    return;
  }

  // NON-EDIT MODE: the pane is a map of the song. "a user should be able to click on any part of the MML,
  // and the music should be able to jump to that point in the song. The #track headers can be treated like
  // channels…"
  const QTextCursor cursor = cursorForPosition(event->pos());
  const int position = cursor.position();

  // The header is checked first, and only claimed when the click is genuinely on a `#track` line, so a token
  // sharing that row still seeks.
  if (cursor.block().text().startsWith(QLatin1String("#track"))) {
    // THE 1-BASED TRACK NUMBER COMES OFF THE LINE ITSELF (2026-11-03 audit).
    //
    // `trackHeaderAtPosition` resolves a header by finding the first token AFTER the position, which is
    // right for a non-empty block and wrong for an EMPTY one: a `#track N` with no tokens produced no
    // spans, so clicking its header returned the NEXT non-empty track's index (or -1 when it was the
    // last track). The header line states its own number, so read that first and only fall back to the
    // span walk when the line is not parseable.
    const QString line = cursor.block().text();
    int headerTrack = -1;
    int index = QStringLiteral("#track").size();
    while (index < line.size() && !line.at(index).isDigit()) ++index;
    if (index < line.size()) {
      int number = 0;
      while (index < line.size() && line.at(index).isDigit()) {
        number = number * 10 + line.at(index).digitValue();
        ++index;
      }
      if (number >= 1) headerTrack = number - 1;
    }
    if (headerTrack < 0) headerTrack = trackHeaderAtPosition(position);
    if (headerTrack >= 0) {
      emit trackHeaderClicked(headerTrack, event->button());
      event->accept();
      return;
    }
  }

  const std::int32_t tick = tickAtPosition(position);
  if (tick >= 0) {
    emit seekRequested(tick);
    event->accept();
    return;
  }
  // The tag line, a comment, or the whitespace between blocks: there is simply nothing there to jump to. The
  // base class still gets the event so selection behaves.
  QPlainTextEdit::mousePressEvent(event);
}

bool MmlView::editedSequence(akseq::codec::akao::Sequence* out, const std::vector<std::uint8_t>& image,
                            std::string* errorOut) const {
  if (out == nullptr) return false;
  if (!hasShape_) {
    if (errorOut != nullptr) *errorOut = "no sequence to parse against";
    return false;
  }
  // Against the SHAPE and the flattened program image, in a copy. Both are needed: `fromMml` parses over
  // the byte frame the document was generated from, and `shape.offset` indexes the image — the same frame
  // `edit::exportSong` takes, which is what keeps an MML edit expressible in the container the song came
  // from.
  //
  // `Result<T>` has an `error` MEMBER, so the out-parameter is named `errorOut`: calling it `error` shadowed
  // the member and made `parsed.error()` a call on a std::string (C2064).
  auto parsed = akseq::mml::fromMml(toPlainText().toStdString(), shape_, image);
  if (!parsed.ok()) {
    if (errorOut != nullptr) {
      *errorOut = akseq::base::codeName(parsed.error.code);
      if (!parsed.error.detail.empty()) *errorOut += ": " + parsed.error.detail;
    }
    // A REFUSAL IS A NORMAL OUTCOME, not a crash: the user is likely mid-token. The text is kept and the
    // caller reports why, rather than the pane clearing work the user typed.
    return false;
  }
  *out = std::move(parsed.value);
  return true;
}

void MmlView::setPlayheadTick(std::int32_t tick) {
  if (playheadTick_ == tick) return;
  playheadTick_ = tick;
  applyHighlight();
}

void MmlView::applyHighlight() {
  // ONE SELECTION PER SOUNDING TRACK. Every track plays at once, so at any playhead tick several tokens
  // are sounding — the span ranges tile each track's timeline, so each track contributes at most one.
  // Highlighting only the first would show one line of a thirteen-part piece and imply the rest were
  // silent, which is a lie about the music and is exactly the kind of quiet wrong this project keeps
  // finding. So the whole set is highlighted and the count is reported.
  QList<QTextEdit::ExtraSelection> selections;
  QString joined;
  int count = 0;
  std::vector<int> tracks;

  for (const auto& span : spans_) {
    if (playheadTick_ < span.startTick || playheadTick_ >= span.endTick) continue;
    if (span.end <= span.begin) continue;
    if (static_cast<int>(span.end) > documentText_.size()) continue;

    QTextEdit::ExtraSelection sel;
    sel.format.setBackground(theme_.accent);
    sel.format.setForeground(theme_.windowBg);
    QTextCursor cursor(document());
    cursor.setPosition(static_cast<int>(span.begin));
    cursor.setPosition(static_cast<int>(span.end), QTextCursor::KeepAnchor);
    sel.cursor = cursor;
    selections.append(sel);

    // Distinct TRACKS, counted as a set. The action count is what is highlighted; the number that means
    // "how many parts are sounding" is the track count. If spans ever overlapped within one track the two
    // would differ, and counting the set is correct either way rather than assuming the tiling.
    if (std::find(tracks.begin(), tracks.end(), span.track) == tracks.end()) {
      tracks.push_back(span.track);
    }
    if (count > 0) joined += QLatin1Char(' ');
    joined += documentText_.mid(static_cast<int>(span.begin),
                                static_cast<int>(span.end - span.begin));
    ++count;
  }
  const int distinctTracks = static_cast<int>(tracks.size());

  // Nothing changed: skip the repaint. This runs at frame rate.
  if (count == soundingCount_ && distinctTracks == soundingTrackCount_ && joined == soundingText_) {
    return;
  }
  soundingCount_ = count;
  soundingTrackCount_ = distinctTracks;
  soundingText_ = joined;

  setExtraSelections(selections);

  // KEEP THE SOUNDING TOKENS VISIBLE, WITHOUT EVER MOVING THE VIEW BACKWARD.
  //
  // The reported bug was "the scroll bar keeps jumping back to the top every time something plays". The
  // old nudge did this:
  //
  //     const QRect r = cursorRect(selections.first().cursor);
  //     if (r.top() < 0 || r.bottom() > viewport()->height()) bar->setValue(bar->value() + r.top() - h/3);
  //
  // Three things were wrong with it, and only the third is about arithmetic:
  //   1. it fired the moment a token was off-screen in EITHER direction, so a token above the view pulled
  //      the view up — and during playback the sounding set changes every tick, so a token above the view
  //      appears constantly and the pane is dragged back to the earliest sounding line;
  //   2. `selections.first()` is the FIRST token in document order, which for a multi-track song is very
  //      often the earliest line in the whole document — so "first selection" and "the line the user is
  //      watching" are not the same thing at all;
  //   3. `bar->value() + r.top() - h/3` uses `r.top()` as a delta when it is an absolute viewport
  //      coordinate, so the correction is unrelated to the distance that needed correcting.
  //
  // The rule now: follow the playhead forward, never backward. Scrolling up is the user's business, and a
  // view that re-centres itself on someone reading an earlier track is worse than one that does not follow
  // at all. `ensureCursorVisible`-style movement is deliberately NOT used, because it also moves backward.
  if (selections.isEmpty()) return;
  QScrollBar* bar = verticalScrollBar();
  const QRect r = cursorRect(selections.first().cursor);
  if (r.bottom() > viewport()->height()) {
    // Only forward, and only far enough to bring the line into view with a third of a screen of context.
    const int target = bar->value() + (r.bottom() - viewport()->height()) + viewport()->height() / 3;
    if (target > bar->value()) bar->setValue(target);
  }
}

QString MmlView::soundingText() const { return soundingText_; }
}  // namespace akseq::ui
