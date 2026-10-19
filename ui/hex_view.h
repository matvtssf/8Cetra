// HexPane — the hex viewer that shares the MML tab, and the explanation of whatever byte was clicked.
//
// The user's request (2026-10-19): "someone told me that they would love to have a hex viewer to see the
// details of an SPC or PSF … include that in our MML tab in that extra space … show real time changes, as
// well as if possible, have the ability to click on hex numbers in the SPC/PSF/ROM and give an explanation
// of what effect/function/note/etc that the user is looking at when that hex number is clicked."
//
// This class is the single widget the shell inserts under the MML text. It owns three things and nothing
// else:
//
//   * a SOURCE selector — the sequence program image, the loaded PSF/SPC container, the open ROM. The shell
//     supplies the list (it knows which documents the current session has) and this pane never invents one;
//   * the GRID — offset column, 16 hex bytes per row, ASCII column, region colouring, the selected byte, and
//     the live spans of the events sounding now (`setLiveSpans`, called from the transport poll);
//   * the EXPLANATION pane — filled from `HexDocument::explain(offset)` on a click or a keyboard move.
//
// IT IS A VIEW, NOT AN EDITOR. Nothing in here writes bytes. The data model's comment explains why: the
// editor's writes go through the undo stack and the sequence model, and the hex view is a picture of the
// result, rebuilt by the shell after every model change.
//
// LIVE DATA. `setSources` and `setLiveSpans` are both cheap enough to call from a UI callback: the shell
// rebuilds the documents when the model changes (not per frame) and calls `setLiveSpans` at the transport
// poll's rate. A source with no timeline ignores the spans.

#pragma once

#include "theme.h"

#include "akseq/hexdoc/hex_document.h"

#include <QString>
#include <QWidget>

#include <cstdint>
#include <vector>

namespace akseq::ui {

class HexPane : public QWidget {
  Q_OBJECT

 public:
  // One selectable document. The label is the selector's row text, already resolved by the caller.
  struct Source {
    QString label;
    akseq::hexdoc::HexDocument document;
  };

  explicit HexPane(QWidget* parent = nullptr);
  ~HexPane() override;

  void setTheme(const Theme& theme);
  // Re-resolve every string this pane owns from the catalog (docs/21). Called on a language change; the
  // pane's own labels and the explanation's placeholder move, existing byte explanations are diagnostic text
  // and stay in English like the rest of the engine's reports.
  void retranslate();

  // Replace the selector's rows. The current row resets to 0 and that document is shown; an empty list shows
  // the "no data" state. The shell calls this after a load and after every model change (REAL TIME: an edit
  // makes a new document, and the grid shows the new bytes).
  void setSources(std::vector<Source> sources);
  void clearSources();
  [[nodiscard]] int sourceCount() const;
  [[nodiscard]] int currentSource() const;
  // Select a row programmatically (after a language change or a check). Clamps; does not emit
  // `sourceChanged` for its own programmatic change.
  void showSource(int index);

  // The events sounding at the playhead, in the CURRENT document's offsets. Highlighted and, when follow is
  // on, scrolled into view (forward only, like the MML pane: a reader looking at an earlier row must not be
  // dragged back by the music).
  void setLiveSpans(const std::vector<akseq::hexdoc::LiveSpan>& spans);
  [[nodiscard]] bool followPlayhead() const;
  void setFollowPlayhead(bool on);

  // The selected byte's offset in the current document, or -1. `selectOffset` is also the check seam: it
  // scrolls the byte into view, marks it, and fills the explanation exactly as a click does.
  [[nodiscard]] std::int64_t selectedOffset() const;
  void selectOffset(std::int64_t offset);

  // What the explanation pane currently says, for `--report` and `--selftest-hex`.
  [[nodiscard]] QString explanationTitle() const;
  [[nodiscard]] QString explanationDetail() const;
  // One line for the shell's `--report`: source, document kind/bytes, selection, follow state.
  [[nodiscard]] QString reportLine() const;

 signals:
  // A user click or keyboard move landed on `offset` (0-based within the current document). The shell uses
  // this to seek when the byte carries a tick.
  void byteSelected(std::int64_t offset);
  // The user picked another source row.
  void sourceChanged(int index);

 private:
  class Impl;
  Impl* impl_ = nullptr;
};

}  // namespace akseq::ui
