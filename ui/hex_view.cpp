// HEX VIEWER WIDGET — the MML tab's second pane.
//
// This file is the whole of `HexPane`: the source selector's top bar, the custom-painted grid, and the
// explanation side panel. The header is the contract and `akseq/hexdoc/hex_document.h` is the model; neither is
// edited here. The shell owns the session's document list, the palette is the Theme, and the meaning of a byte is
// the core's — this file only draws and routes.
//
// WHY THE GRID IS CUSTOM-PAINTED, NOT A QTableView. A 64 KiB SPC is 4096 rows and a ROM is millions of bytes, so
// a per-byte item model is not affordable: the paint routine reads only the rows the vertical scrollbar exposes,
// and the scrollbar's unit is a ROW rather than a pixel. That is what keeps a 16 MiB ROM from producing a
// 16-million-pixel scroll range (Qt's `int` scrollbars would overflow it) and keeps the per-frame work
// proportional to the height of the pane instead of the length of the document.
//
// AUTOMOC NOTE. `HexGrid` and `HexPane::Impl` below are plain C++ classes, not QObjects: the build only
// guarantees moc for headers, so the helpers carry no `Q_OBJECT`. Child-to-pane communication is a
// `std::function` callback assigned by `Impl`; `HexPane` — the only QObject — emits the two signals itself.
//
// NO COLOUR LITERALS. Every QColor in this file comes from the `Theme` it was given; stylesheets interpolate
// `.name()` from the same object. This is the one-Theme rule the header of `theme.h` records.

#include "hex_view.h"

#include "akseq/loc/loc.h"

#include <QAbstractScrollArea>
#include <QComboBox>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace akseq::ui {

namespace {

// ---- the grid's layout, in one place ------------------------------------------------------------
//
// The grid is a fixed-pitch character grid: every position below is derived from one measured advance, so the
// byte columns, the ASCII column and the click hit-test cannot drift apart. The numbers are in CHARACTERS (or
// padding pixels where named so), not in font points.
constexpr int kLeftPad = 4;              // the spec's 4px left padding
constexpr int kRightPad = 4;
constexpr int kRowExtra = 4;             // rowHeight = fontMetrics().height() + 4
constexpr int kBytesPerRow = 16;
constexpr int kOffsetGapChars = 2;       // two spaces between the address column and the bytes
constexpr int kHexCharsPerByte = 2;
constexpr int kByteStrideChars = 3;      // two hex digits plus the separator after them
// 16 two-digit cells with 15 separators between them: the bytes column is 47 characters wide.
constexpr int kBytesSpanChars = kBytesPerRow * kHexCharsPerByte + (kBytesPerRow - 1);
constexpr int kBytesToAsciiGapChars = 2;  // two spaces between the last byte and the ASCII column
constexpr int kGridMinWidth = 460;
// The explanation sits BELOW the grid now (the shell puts this pane in the MML tab's right column), so its
// minimum is a HEIGHT: the panel can use the column's full width for a long note rule, which is exactly why
// the user asked for it below rather than beside the grid.
constexpr int kPanelMinHeight = 150;
constexpr int kSourceComboMinWidth = 200;
constexpr int kPaneMinWidth = 460;
constexpr int kPaneMinHeight = 240;
// How many rows of context the live-follow scroll leaves under the sounding event's row. Three is enough to
// read the event and the bytes after it without hiding most of the viewport behind context.
constexpr int kFollowContextRows = 3;

// A catalog lookup, in the two shapes the call sites need. Two overloads rather than one so a call reads like
// the sentence it produces and the named placeholders stay visible at the point of use (docs/07 §7.3).
QString text(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

QString text(const char* key, std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

// Uppercase, zero-padded hex with a caller-owned width. `addressDigits` comes from the document because the
// address column's width is a property of the format (6 digits for a PSX image, more for a ROM).
QString hexDigits(std::uint64_t value, int digits) {
  const int width = std::max(1, digits);
  QString out = QString::number(static_cast<qulonglong>(value), 16).toUpper();
  if (out.size() < width) out.prepend(QString(width - out.size(), QLatin1Char('0')));
  return out;
}

// "0x1C2A" — the status line's and the catalog's spelling of an address.
QString hexAddress(std::uint64_t value, int digits) {
  return QStringLiteral("0x") + hexDigits(value, digits);
}

// The 256 two-digit byte strings, built once. The paint routine asks for one per visible byte; a
// `QString::number` per byte would allocate hundreds of strings per frame while the transport is running.
QString hexByteText(std::uint8_t value) {
  static const std::array<QString, 256> table = [] {
    std::array<QString, 256> built{};
    for (int byte = 0; byte < 256; ++byte) {
      built[static_cast<std::size_t>(byte)] =
          QString::number(byte, 16).toUpper().rightJustified(2, QLatin1Char('0'));
    }
    return built;
  }();
  return table[static_cast<std::size_t>(value)];
}

// ONE role -> colour function. The theme's header says a colour key that is re-mapped in two places stops being
// a key, so the mapping lives here and both the paint routine and any future legend read it.
QColor roleColour(const Theme& theme, akseq::hexdoc::ByteRole role) {
  using Role = akseq::hexdoc::ByteRole;
  switch (role) {
    case Role::Unknown:
      return theme.hexRam;
    case Role::Header:
      return theme.hexHeader;
    case Role::PointerTable:
      return theme.hexHeader;
    case Role::Opcode:
      return theme.hexOpcode;
    case Role::Operand:
      return theme.hexOperand;
    case Role::Unmapped:
      return theme.hexUnmapped;
    case Role::Container:
      return theme.hexContainer;
    case Role::ContainerData:
      return theme.hexContainer;
    case Role::Ram:
      return theme.hexRam;
    case Role::Driver:
      return theme.hexDriver;
    case Role::Sample:
      return theme.hexSample;
    case Role::Dsp:
      return theme.hexDsp;
    case Role::RomHeader:
      return theme.hexRom;
    case Role::RomData:
      return theme.hexRomData;
  }
  return theme.hexRam;
}

// The explanation's plain text becomes the body label's rich text. Escaping keeps a literal '<' in a format's
// own sentence ("operand < 0x20") from being read as markup; the newlines become breaks because the label
// word-wraps and would otherwise run the fields together.
QString htmlFromPlain(const QString& plain) {
  QString html = plain.toHtmlEscaped();
  html.replace(QLatin1Char('\n'), QLatin1String("<br>"));
  return html;
}

// Nothing in the pane's report may leave a line: `--report` prints one line per pane, and a title or label
// carrying a newline would silently split it.
QString singleLine(QString value) {
  value.replace(QLatin1Char('\n'), QLatin1Char(' '));
  value.replace(QLatin1Char('\r'), QLatin1Char(' '));
  return value;
}

// The report is `key="value"` for its string fields, so a quote inside a value must be escaped rather than
// close the field early.
QString escapeDoubleQuotes(QString value) {
  value.replace(QLatin1Char('"'), QLatin1String("\\\""));
  return value;
}

// ---- the grid ----------------------------------------------------------------------------------
//
// A row is `offset  AA BB CC ...  ascii`. Painting is clipped to the visible rows by construction: firstRow is
// the vertical scrollbar's value and the loop runs from there for the height of the viewport. The widget is a
// QAbstractScrollArea so the two scrollbars are Qt's own and pick up the shell's global scrollbar styling.
class HexGrid : public QAbstractScrollArea {
 public:
  explicit HexGrid(QWidget* parent) : QAbstractScrollArea(parent) {
    setObjectName(QStringLiteral("hexGrid"));
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    // The grid is the keyboard surface: arrows, Home/End and PageUp/PageDown move the SELECTION, so the widget
    // must be able to take focus. A click gives it focus (see mousePressEvent).
    setFocusPolicy(Qt::StrongFocus);
    setMinimumWidth(kGridMinWidth);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
    viewport()->setMouseTracking(true);  // hover reports the byte under the pointer in the status line

    // Repaint on scroll. Every scroll path (wheel, the scrollbars, setValue) funnels through the bars, so
    // connecting their value changes is the one hook that covers all of them.
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) { viewport()->update(); });
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int) { viewport()->update(); });

    setTheme(Theme::dark());
  }

  // The font metrics are read ONCE per theme, as the other custom-painted panes do: reading them per paint would
  // re-measure the same font for every frame and leave the row height and the text baseline measured from
  // different objects.
  void setTheme(const Theme& theme) {
    theme_ = theme;
    font_ = Theme::monoFont();
    const QFontMetrics metrics(font_);
    advance_ = std::max(1, metrics.horizontalAdvance(QLatin1Char('0')));
    rowHeight_ = metrics.height() + kRowExtra;
    baseline_ = (rowHeight_ + metrics.ascent() - metrics.descent()) / 2;
    updateScrollBars();
    viewport()->update();
  }

  // A document pointer, not a copy: the pane owns the documents and this widget never outlives them. A
  // document change resets the selection and the scroll (the top of a new file is where a reader starts).
  void setDocument(const akseq::hexdoc::HexDocument* document) {
    document_ = document;
    selected_ = -1;
    hovered_ = -1;
    updateScrollBars();
    verticalScrollBar()->setValue(0);
    horizontalScrollBar()->setValue(0);
    viewport()->update();
  }

  // A pointer to the pane's stored spans, so the transport poll's `setLiveSpans` does not copy the vector into
  // the widget as well. The pane keeps the vector alive for the widget's lifetime.
  void setLiveSpans(const std::vector<akseq::hexdoc::LiveSpan>* spans) {
    spans_ = spans;
    viewport()->update();
  }

  void setSelected(std::int64_t offset) {
    selected_ = offset;
    viewport()->update();
  }

  void setActivateHandler(std::function<void(std::int64_t)> handler) { activate_ = std::move(handler); }
  void setHoverHandler(std::function<void(std::int64_t)> handler) { hover_ = std::move(handler); }

  [[nodiscard]] int visibleRowCount() const {
    return std::max(1, viewport()->height() / std::max(1, rowHeight_));
  }

  // Bring `offset` into the viewport. A near move (the keyboard's own stride) scrolls the minimum; a far one
  // centres the byte, so a programmatic selection or a jump across a ROM does not land on the last visible row
  // with the rest of its event out of sight.
  void ensureOffsetVisible(std::int64_t offset) {
    const int row = static_cast<int>(offset / kBytesPerRow);
    const int top = verticalScrollBar()->value();
    const int visible = visibleRowCount();
    if (row >= top && row < top + visible) return;
    const bool above = row < top;
    const int distance = above ? top - row : row - (top + visible - 1);
    const int target = distance > visible ? row - visible / 2 : (above ? row : row - visible + 1);
    verticalScrollBar()->setValue(std::clamp(target, 0, verticalScrollBar()->maximum()));
  }

  // The live-follow scroll: FORWARD ONLY. The MML pane records why this is a rule rather than a nicety — a
  // reader who scrolled up to look at an earlier event must not be dragged back down by the music. So a row
  // above the viewport is left alone, and a row below it is brought in with `contextRows` rows of context.
  void followRow(int row, int contextRows) {
    const int top = verticalScrollBar()->value();
    const int visible = visibleRowCount();
    if (row < top + visible) return;
    // Put `row` near the bottom with `contextRows` rows under it. A short grid cannot honour the context, and
    // keeping the row visible wins over the context rule.
    const int rowsAboveBottom = std::max(0, visible - 1 - contextRows);
    const int target = row - rowsAboveBottom;
    if (target <= top) return;
    verticalScrollBar()->setValue(std::min(target, verticalScrollBar()->maximum()));
  }

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;

 private:
  [[nodiscard]] int rowCount() const {
    if (document_ == nullptr) return 0;
    const std::size_t bytes = document_->bytes().size();
    return static_cast<int>((bytes + kBytesPerRow - 1) / kBytesPerRow);
  }

  [[nodiscard]] int contentWidth() const {
    if (document_ == nullptr || document_->bytes().empty()) return viewport()->width();
    const int digits = std::max(1, document_->info().addressDigits);
    return kLeftPad +
           (digits + kOffsetGapChars + kBytesSpanChars + kBytesToAsciiGapChars + kBytesPerRow) * advance_ +
           kRightPad;
  }

  void updateScrollBars() {
    // THE VERTICAL UNIT IS A ROW, not a pixel: a ROM's millions of bytes still fit Qt's int scrollbar because
    // the range is its row count.
    const int rows = rowCount();
    const int visible = visibleRowCount();
    verticalScrollBar()->setRange(0, std::max(0, rows - visible));
    verticalScrollBar()->setPageStep(visible);
    verticalScrollBar()->setSingleStep(1);

    const int viewWidth = std::max(1, viewport()->width());
    horizontalScrollBar()->setRange(0, std::max(0, contentWidth() - viewWidth));
    horizontalScrollBar()->setPageStep(viewWidth);
    horizontalScrollBar()->setSingleStep(std::max(1, advance_));
  }

  // The byte under a viewport position, or -1 for "no byte" (past the end of the document, or in the empty
  // space under the last row). The offset column and the left gutter map to the row's first byte.
  [[nodiscard]] std::int64_t offsetAtPosition(const QPoint& position) const {
    if (document_ == nullptr || document_->bytes().empty()) return -1;
    const int digits = std::max(1, document_->info().addressDigits);
    const int scrollX = horizontalScrollBar()->value();
    const int firstRow = verticalScrollBar()->value();
    const int row = firstRow + position.y() / std::max(1, rowHeight_);
    if (row < 0) return -1;

    const int offsetX = kLeftPad - scrollX;
    const int bytesX = offsetX + (digits + kOffsetGapChars) * advance_;
    const int asciiX = bytesX + (kBytesSpanChars + kBytesToAsciiGapChars) * advance_;
    int column = 0;
    if (position.x() >= asciiX) {
      column = (position.x() - asciiX) / std::max(1, advance_);
    } else if (position.x() >= bytesX) {
      column = (position.x() - bytesX) / std::max(1, kByteStrideChars * advance_);
    }
    column = std::clamp(column, 0, kBytesPerRow - 1);

    const std::int64_t offset = static_cast<std::int64_t>(row) * kBytesPerRow + column;
    if (offset < 0 || offset >= static_cast<std::int64_t>(document_->bytes().size())) return -1;
    return offset;
  }

  Theme theme_ = Theme::dark();
  QFont font_;
  int advance_ = 7;
  int rowHeight_ = 20;
  int baseline_ = 15;
  const akseq::hexdoc::HexDocument* document_ = nullptr;
  const std::vector<akseq::hexdoc::LiveSpan>* spans_ = nullptr;
  std::int64_t selected_ = -1;
  std::int64_t hovered_ = -1;
  std::function<void(std::int64_t)> activate_;
  std::function<void(std::int64_t)> hover_;
};

void HexGrid::paintEvent(QPaintEvent* event) {
  QPainter painter(viewport());
  painter.fillRect(event->rect(), theme_.paneBg);
  painter.setRenderHint(QPainter::TextAntialiasing, true);

  if (document_ == nullptr || document_->bytes().empty()) {
    // THE EMPTY STATE is the catalog's own sentence, centred. The explanation panel shows its placeholder
    // separately (the pane does that), so the two surfaces do not repeat the same words.
    painter.setFont(theme_.uiFont(0));
    painter.setPen(theme_.textDim);
    painter.drawText(viewport()->rect(), Qt::AlignCenter, text("hex.noDocument"));
    return;
  }

  const auto& bytes = document_->bytes();
  const auto& info = document_->info();
  const int digits = std::max(1, info.addressDigits);
  const int scrollX = horizontalScrollBar()->value();
  const int firstRow = verticalScrollBar()->value();
  const int visibleRows = visibleRowCount();
  const int finalRow = std::min(rowCount(), firstRow + visibleRows + 1);

  // Column origins, in pixels, from the one measured advance. The offset column is `digits` characters wide.
  const int offsetX = kLeftPad - scrollX;
  const int bytesX = offsetX + (digits + kOffsetGapChars) * advance_;
  const int asciiX = bytesX + (kBytesSpanChars + kBytesToAsciiGapChars) * advance_;

  const std::int64_t firstVisibleByte = static_cast<std::int64_t>(firstRow) * kBytesPerRow;
  const std::int64_t finalVisibleByte = std::min<std::int64_t>(
      static_cast<std::int64_t>(finalRow) * kBytesPerRow, static_cast<std::int64_t>(bytes.size()));

  // The rect of one byte's cell: the two hex digits, the full row height. The ASCII column is not part of the
  // cell, so a highlight reads as "this byte", not "this row".
  const auto cellRect = [&](std::int64_t offset) {
    const int row = static_cast<int>(offset / kBytesPerRow);
    const int column = static_cast<int>(offset % kBytesPerRow);
    return QRect(bytesX + column * kByteStrideChars * advance_, (row - firstRow) * rowHeight_,
                 kHexCharsPerByte * advance_, rowHeight_);
  };

  // HIGHLIGHTS UNDER THE TEXT, in this order: live spans first, the selected byte over them. Both Theme colours
  // carry alpha, so compositing keeps the byte legible through the fill — a highlight that hid its own bytes
  // would be a picture of where the playhead is rather than of what it is playing.
  if (spans_ != nullptr) {
    for (const auto& span : *spans_) {
      const std::int64_t begin =
          std::max<std::int64_t>(static_cast<std::int64_t>(span.begin), firstVisibleByte);
      const std::int64_t end = std::min<std::int64_t>(static_cast<std::int64_t>(span.end), finalVisibleByte);
      for (std::int64_t offset = begin; offset < end; ++offset) painter.fillRect(cellRect(offset), theme_.hexLive);
    }
  }
  if (selected_ >= firstVisibleByte && selected_ < finalVisibleByte) {
    painter.fillRect(cellRect(selected_), theme_.hexSelection);
  }

  painter.setFont(font_);
  for (int row = firstRow; row < finalRow; ++row) {
    const int y = (row - firstRow) * rowHeight_;
    const int baseline = y + baseline_;

    // The offset column: the address the row's first byte has. Formatted from the document's own base and
    // digit count, so a ROM's 0x7FC0 header starts where its file offset says it does.
    const std::uint64_t rowAddress =
        static_cast<std::uint64_t>(info.baseAddress) + static_cast<std::uint64_t>(row) * kBytesPerRow;
    painter.setPen(theme_.hexOffset);
    painter.drawText(offsetX, baseline, hexDigits(rowAddress, digits));

    // The ASCII column is built first, then drawn once, so the column is one text run rather than sixteen pen
    // changes: printable bytes are their character, everything else the honest dot.
    QString ascii(kBytesPerRow, QLatin1Char('.'));
    int drawn = 0;
    for (int column = 0; column < kBytesPerRow; ++column) {
      const std::int64_t offset = static_cast<std::int64_t>(row) * kBytesPerRow + column;
      if (offset >= static_cast<std::int64_t>(bytes.size())) break;
      const std::uint8_t byte = bytes[static_cast<std::size_t>(offset)];
      painter.setPen(roleColour(theme_, document_->roleAt(static_cast<std::uint64_t>(offset))));
      painter.drawText(bytesX + column * kByteStrideChars * advance_, baseline, hexByteText(byte));
      if (byte >= 0x20 && byte <= 0x7e) ascii[column] = QLatin1Char(static_cast<char>(byte));
      ++drawn;
    }
    painter.setPen(theme_.hexAscii);
    painter.drawText(asciiX, baseline, ascii.left(drawn));
  }
}

void HexGrid::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  // The viewport changed, so the page step, the visible row count and the content-width test did too.
  updateScrollBars();
  viewport()->update();
}

void HexGrid::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton || document_ == nullptr) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  setFocus(Qt::MouseFocusReason);
  const std::int64_t offset = offsetAtPosition(event->pos());
  if (offset < 0) {
    // Past the last byte: the click is ignored rather than clamped onto a byte the reader did not aim at.
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  event->accept();
  if (activate_ != nullptr) activate_(offset);
}

void HexGrid::mouseMoveEvent(QMouseEvent* event) {
  const std::int64_t offset = offsetAtPosition(event->pos());
  if (offset != hovered_) {
    hovered_ = offset;
    if (hover_ != nullptr) hover_(offset);
  }
  QAbstractScrollArea::mouseMoveEvent(event);
}

void HexGrid::leaveEvent(QEvent* event) {
  if (hovered_ != -1) {
    hovered_ = -1;
    if (hover_ != nullptr) hover_(-1);
  }
  QAbstractScrollArea::leaveEvent(event);
}

void HexGrid::keyPressEvent(QKeyEvent* event) {
  if (document_ == nullptr || document_->bytes().empty()) {
    QAbstractScrollArea::keyPressEvent(event);
    return;
  }
  const std::int64_t size = static_cast<std::int64_t>(document_->bytes().size());
  const std::int64_t current = selected_ >= 0 ? selected_ : 0;
  const int pageRows = visibleRowCount();
  const bool control = (event->modifiers() & Qt::ControlModifier) != 0;
  std::int64_t next = current;
  switch (event->key()) {
    case Qt::Key_Left:
      next = current - 1;
      break;
    case Qt::Key_Right:
      next = current + 1;
      break;
    case Qt::Key_Up:
      next = current - kBytesPerRow;
      break;
    case Qt::Key_Down:
      next = current + kBytesPerRow;
      break;
    case Qt::Key_PageUp:
      next = current - static_cast<std::int64_t>(pageRows) * kBytesPerRow;
      break;
    case Qt::Key_PageDown:
      next = current + static_cast<std::int64_t>(pageRows) * kBytesPerRow;
      break;
    case Qt::Key_Home:
      next = control ? 0 : current - (current % kBytesPerRow);
      break;
    case Qt::Key_End:
      if (control) {
        next = size - 1;
      } else {
        const std::int64_t rowStart = current - (current % kBytesPerRow);
        next = std::min(rowStart + kBytesPerRow - 1, size - 1);
      }
      break;
    default:
      QAbstractScrollArea::keyPressEvent(event);
      return;
  }
  next = std::clamp<std::int64_t>(next, 0, size - 1);
  event->accept();
  // A key pressed with nothing selected starts the selection at the document's first byte, so an arrow key is
  // never a no-op on a fresh grid.
  if (selected_ < 0 || next != current) {
    if (activate_ != nullptr) activate_(next);
  }
}

}  // namespace

// ---- the pane's implementation -----------------------------------------------------------------
//
// All widgets and state live here; the header deliberately shows only the raw pointer. `HexPane` itself is a
// thin forwarding layer so the header stays the contract and the implementation stays private.

class HexPane::Impl {
 public:
  explicit Impl(HexPane* owner);

  [[nodiscard]] const akseq::hexdoc::HexDocument* document() const;

  void applyTheme();
  void retranslate();
  void refreshStatus();
  void showPlaceholder();
  void showExplanation(std::int64_t offset);
  void activateFromUser(std::int64_t offset);
  void setHovered(std::int64_t offset);
  void setFollow(bool on);
  void followLiveSpans();

  HexPane* q = nullptr;
  Theme theme = Theme::dark();
  std::vector<Source> sources;
  std::vector<akseq::hexdoc::LiveSpan> liveSpans;
  int current = -1;
  std::int64_t selected = -1;
  std::int64_t hovered = -1;
  bool follow = true;

  // The PLAIN text the explanation panel currently shows, kept beside the labels because the check seam reads
  // plain text and a rich-text label's `text()` would return markup.
  QString plainTitle;
  QString plainDetail;

  QLabel* sourceLabel = nullptr;
  QComboBox* sourceCombo = nullptr;
  QToolButton* followButton = nullptr;
  QLabel* statusLabel = nullptr;
  HexGrid* grid = nullptr;
  QSplitter* splitter = nullptr;
  QWidget* explanationPanel = nullptr;
  QLabel* titleLabel = nullptr;
  QLabel* detailLabel = nullptr;
};

HexPane::Impl::Impl(HexPane* owner) : q(owner) {
  q->setObjectName(QStringLiteral("hexPane"));
  // A plain QWidget's stylesheet background is only painted when the widget asks for it; without this the
  // pane's top bar would fall through to the global `QWidget { background: @window }` rule.
  q->setAttribute(Qt::WA_StyledBackground, true);
  q->setMinimumWidth(kPaneMinWidth);
  q->setMinimumHeight(kPaneMinHeight);
  q->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

  auto* column = new QVBoxLayout(q);
  column->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPadSmall);
  column->setSpacing(metrics::kPadSmall);

  // THE TOP BAR. Label, source selector, follow toggle, stretch, status. The spacing and margins are the theme's
  // metric tokens rather than literals, so the bar lines up with the shell's other strips.
  auto* topBar = new QHBoxLayout();
  topBar->setContentsMargins(0, 0, 0, 0);
  topBar->setSpacing(metrics::kPadSmall);

  sourceLabel = new QLabel(q);
  sourceLabel->setObjectName(QStringLiteral("hexSourceLabel"));
  topBar->addWidget(sourceLabel);

  sourceCombo = new QComboBox(q);
  sourceCombo->setObjectName(QStringLiteral("hexSourceCombo"));
  sourceCombo->setMinimumWidth(kSourceComboMinWidth);
  // The rows are document titles supplied by the shell and can be long; AdjustToContents lets the combo ask for
  // the width it needs rather than eliding the very label that says which document is shown.
  sourceCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  topBar->addWidget(sourceCombo);

  followButton = new QToolButton(q);
  followButton->setObjectName(QStringLiteral("hexFollow"));
  followButton->setCheckable(true);
  followButton->setChecked(true);
  topBar->addWidget(followButton);
  topBar->addStretch(1);

  statusLabel = new QLabel(q);
  statusLabel->setObjectName(QStringLiteral("hexStatus"));
  statusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  topBar->addWidget(statusLabel);

  column->addLayout(topBar);

  // THE BODY: GRID ABOVE, EXPLANATION BELOW. The user, 2026-10-19: "put the hex viewer in the right column.
  // The byte explanation section can go BELOW." The shell places this pane in the MML tab's right column, so
  // the explanation uses that column's width beneath the grid instead of taking a third column of its own —
  // the layout the user rejected as "two thin views of text vertically ... too much open space on the right".
  splitter = new QSplitter(Qt::Vertical, q);
  splitter->setObjectName(QStringLiteral("hexSplitter"));
  splitter->setChildrenCollapsible(false);
  splitter->setHandleWidth(metrics::kPadSmall);

  grid = new HexGrid(splitter);
  splitter->addWidget(grid);

  explanationPanel = new QWidget(splitter);
  explanationPanel->setObjectName(QStringLiteral("hexExplanationPanel"));
  explanationPanel->setAttribute(Qt::WA_StyledBackground, true);
  explanationPanel->setMinimumHeight(kPanelMinHeight);
  auto* explanationColumn = new QVBoxLayout(explanationPanel);
  // The panel's inset is a layout margin rather than stylesheet padding: a layout margin is what insets a
  // layout's children, and the stylesheet below supplies the surface and the rim.
  explanationColumn->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPadSmall);
  explanationColumn->setSpacing(metrics::kPadSmall);

  titleLabel = new QLabel(explanationPanel);
  titleLabel->setObjectName(QStringLiteral("hexExplanationTitle"));
  titleLabel->setWordWrap(true);
  titleLabel->setTextFormat(Qt::PlainText);
  titleLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  titleLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
  explanationColumn->addWidget(titleLabel);

  detailLabel = new QLabel(explanationPanel);
  detailLabel->setObjectName(QStringLiteral("hexExplanation"));
  detailLabel->setWordWrap(true);
  detailLabel->setTextFormat(Qt::RichText);
  detailLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  detailLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  detailLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
  explanationColumn->addWidget(detailLabel, 1);

  splitter->addWidget(explanationPanel);
  // The grid keeps the larger share of the column's height; the explanation is a reading panel, not a second
  // viewport, and three rows of context are already reserved under the sounding event by the follow scroll.
  splitter->setStretchFactor(0, 3);
  splitter->setStretchFactor(1, 2);
  splitter->setSizes({520, 300});
  column->addWidget(splitter, 1);

  // ---- wiring ---------------------------------------------------------------------------------
  //
  // A user row change goes through `showSource` and then emits. The programmatic path (showSource from the
  // shell, or from a language change) blocks the combo's signals, so the two directions cannot loop.
  QObject::connect(sourceCombo, qOverload<int>(&QComboBox::currentIndexChanged), q, [this](int index) {
    if (index < 0 || index >= static_cast<int>(sources.size())) return;
    const bool changed = index != current;
    q->showSource(index);
    if (changed) q->sourceChanged(index);
  });
  QObject::connect(followButton, &QToolButton::toggled, q, [this](bool on) { setFollow(on); });

  grid->setActivateHandler([this](std::int64_t offset) { activateFromUser(offset); });
  grid->setHoverHandler([this](std::int64_t offset) { setHovered(offset); });
  grid->setLiveSpans(&liveSpans);

  applyTheme();
  retranslate();
}

const akseq::hexdoc::HexDocument* HexPane::Impl::document() const {
  if (current < 0 || current >= static_cast<int>(sources.size())) return nullptr;
  return &sources[static_cast<std::size_t>(current)].document;
}

void HexPane::Impl::applyTheme() {
  grid->setTheme(theme);

  q->setStyleSheet(QStringLiteral("QWidget#hexPane { background: %1; }").arg(theme.paneBg.name()));

  const QFont uiFont = theme.uiFont(0);
  sourceLabel->setFont(uiFont);
  sourceLabel->setStyleSheet(QStringLiteral("QLabel#hexSourceLabel { color: %1; }").arg(theme.textDim.name()));
  sourceCombo->setFont(uiFont);

  followButton->setFont(uiFont);
  followButton->setToolTip(text("hex.follow.hint"));
  // The global sheet paints a plain QToolButton; the checked state is this pane's own because the follow
  // toggle is a mode, and a mode with no visible on-state reads as broken. Accent-on-accent is the shell's
  // convention for engaged toggles (the transport's Loop/Snap), so this is the same idea in the same palette.
  followButton->setStyleSheet(
      QStringLiteral("QToolButton#hexFollow { color: %1; border: 1px solid %2; border-radius: %3px; "
                     "padding: 2px 8px; }"
                     "QToolButton#hexFollow:checked { color: %4; background: %5; border: 1px solid %6; }"
                     "QToolButton#hexFollow:checked:hover { background: %6; }")
          .arg(theme.textDim.name(), theme.border.name())
          .arg(metrics::kRadius)
          .arg(theme.textOnAccent.name(), theme.accent.name(), theme.accentHover.name()));

  statusLabel->setFont(uiFont);
  statusLabel->setStyleSheet(QStringLiteral("QLabel#hexStatus { color: %1; }").arg(theme.textDim.name()));

  explanationPanel->setStyleSheet(QStringLiteral(
                                      "QWidget#hexExplanationPanel { background: %1; border: 1px solid %2; "
                                      "border-radius: %3px; }")
                                      .arg(theme.hexPanelBg.name(), theme.border.name())
                                      .arg(metrics::kRadius));
  titleLabel->setFont(theme.uiFont(1, true));
  titleLabel->setStyleSheet(
      QStringLiteral("QLabel#hexExplanationTitle { color: %1; }").arg(theme.textPrimary.name()));
  detailLabel->setFont(uiFont);
  detailLabel->setStyleSheet(
      QStringLiteral("QLabel#hexExplanation { color: %1; selection-background-color: %2; selection-color: %3; }")
          .arg(theme.textDim.name(), theme.accent.name(), theme.textOnAccent.name()));

  grid->viewport()->update();
}

void HexPane::Impl::retranslate() {
  sourceLabel->setText(text("hex.source"));
  sourceCombo->setToolTip(text("hex.source.hint"));
  followButton->setText(text("hex.follow"));
  followButton->setToolTip(text("hex.follow.hint"));
  // The SELECTED byte's explanation is not re-worded here: the core builds it from the catalog (`hexdoc.*`)
  // in the language current when the document was built, and the shell rebuilds the documents on a language
  // change (`refreshHexView`). What this re-words is the pane's OWN words: the placeholder and the status
  // sentence.
  if (selected < 0) showPlaceholder();
  refreshStatus();
}

void HexPane::Impl::refreshStatus() {
  const auto* doc = document();
  if (doc == nullptr) {
    statusLabel->clear();
    return;
  }
  const auto& bytes = doc->bytes();
  const int digits = doc->info().addressDigits;
  // THE STATUS LINE DESCRIBES ONE BYTE. Hovering reports the byte under the pointer (that is what a hex viewer
  // is for), and once the pointer leaves, the selected byte's line comes back. Both are the same catalog
  // sentence with the same placeholders, so the two states cannot drift.
  std::int64_t shown = hovered >= 0 ? hovered : selected;
  std::uint64_t address = doc->info().baseAddress;
  long long offset = 0;
  if (shown >= 0 && static_cast<std::uint64_t>(shown) < bytes.size()) {
    offset = static_cast<long long>(shown) + 1;
    address = doc->addressAt(static_cast<std::uint64_t>(shown));
  }
  statusLabel->setText(text("hex.status", {{"offset", std::to_string(offset)},
                                           {"total", std::to_string(static_cast<long long>(bytes.size()))},
                                           {"address", hexAddress(address, digits).toStdString()}}));
}

void HexPane::Impl::showPlaceholder() {
  plainTitle = text("hex.explanation");
  plainDetail = text("hex.explanation.empty");
  titleLabel->setText(plainTitle);
  detailLabel->setText(htmlFromPlain(plainDetail));
}

void HexPane::Impl::showExplanation(std::int64_t offset) {
  const auto* doc = document();
  if (doc == nullptr) {
    showPlaceholder();
    return;
  }
  if (offset < 0 || static_cast<std::uint64_t>(offset) >= doc->bytes().size()) {
    // Defensive: the pane's selection routine validates first, so this is only reachable if a caller drives
    // the explanation with a stale offset. Say so instead of showing a byte's text for the wrong address.
    plainTitle = text("hex.outOfRange");
    plainDetail.clear();
  } else {
    const akseq::hexdoc::ByteExplanation explanation = doc->explain(static_cast<std::uint64_t>(offset));
    plainTitle = QString::fromStdString(explanation.title);
    // THE TITLE IS THE ONE-LINE ANSWER; the detail is the sentence, then one line per named field. A byte
    // with no decoded meaning still gets the catalog's honest sentence rather than an empty panel.
    QStringList lines;
    lines << (explanation.detail.empty() ? text("hex.noMeaning") : QString::fromStdString(explanation.detail));
    for (const auto& field : explanation.fields) {
      QString line = QStringLiteral("%1: %2").arg(QString::fromStdString(field.name),
                                                  QString::fromStdString(field.value));
      if (!field.detail.empty()) line += QStringLiteral(" - ") + QString::fromStdString(field.detail);
      lines << line;
    }
    plainDetail = lines.join(QLatin1Char('\n'));
  }
  titleLabel->setText(plainTitle);
  detailLabel->setText(htmlFromPlain(plainDetail));
}

void HexPane::Impl::activateFromUser(std::int64_t offset) {
  // The click and the keyboard go through the pane's PUBLIC selection seam, so the grid, a `--selftest-hex`
  // call and a shell seek all take one path. The signal comes after the state has moved, so a handler that
  // reads `selectedOffset()` sees the new byte.
  q->selectOffset(offset);
  emit q->byteSelected(offset);
}

void HexPane::Impl::setHovered(std::int64_t offset) {
  if (hovered == offset) return;
  hovered = offset;
  refreshStatus();
}

void HexPane::Impl::setFollow(bool on) {
  follow = on;
  {
    // The button is the VIEW of the state, not its owner: setting it here must not re-enter `setFollow` through
    // its own `toggled` signal.
    const QSignalBlocker blocker(followButton);
    followButton->setChecked(on);
  }
  if (on) followLiveSpans();
  grid->viewport()->update();
}

void HexPane::Impl::followLiveSpans() {
  if (!follow || liveSpans.empty()) return;
  if (document() == nullptr || document()->bytes().empty()) return;
  // The FIRST span is the row that matters: the shell passes the sounding events in track order, and following
  // the earliest byte is what a reader reading top-down expects.
  grid->followRow(static_cast<int>(liveSpans.front().begin / kBytesPerRow), kFollowContextRows);
}

// ---- the HexPane's forwarding layer ------------------------------------------------------------

HexPane::HexPane(QWidget* parent) : QWidget(parent), impl_(new Impl(this)) {}

HexPane::~HexPane() { delete impl_; }

void HexPane::setTheme(const Theme& theme) {
  impl_->theme = theme;
  impl_->applyTheme();
}

void HexPane::retranslate() { impl_->retranslate(); }

void HexPane::setSources(std::vector<Source> sources) {
  impl_->sources = std::move(sources);
  {
    // The rows are replaced in one go; a `currentIndexChanged` from `clear()` or the first `addItem` would
    // otherwise read a half-built list and select a document that is not there yet.
    const QSignalBlocker blocker(impl_->sourceCombo);
    impl_->sourceCombo->clear();
    for (const auto& source : impl_->sources) impl_->sourceCombo->addItem(source.label);
  }
  impl_->current = -1;
  impl_->selected = -1;
  impl_->hovered = -1;
  // Live spans are offsets in the document they were built from; a new list makes them meaningless. The shell's
  // next transport poll supplies the ones for the document now on screen.
  impl_->liveSpans.clear();
  if (impl_->sources.empty()) {
    impl_->grid->setDocument(nullptr);
    impl_->grid->setSelected(-1);
    impl_->showPlaceholder();
    impl_->refreshStatus();
    impl_->grid->viewport()->update();
    return;
  }
  showSource(0);
}

void HexPane::clearSources() {
  std::vector<Source> none;
  setSources(std::move(none));
}

int HexPane::sourceCount() const { return static_cast<int>(impl_->sources.size()); }

int HexPane::currentSource() const { return impl_->current; }

void HexPane::showSource(int index) {
  const int count = static_cast<int>(impl_->sources.size());
  if (count == 0) {
    impl_->current = -1;
    impl_->selected = -1;
    impl_->hovered = -1;
    impl_->liveSpans.clear();
    {
      const QSignalBlocker blocker(impl_->sourceCombo);
      impl_->sourceCombo->setCurrentIndex(-1);
    }
    impl_->grid->setDocument(nullptr);
    impl_->grid->setSelected(-1);
    impl_->showPlaceholder();
    impl_->refreshStatus();
    impl_->grid->viewport()->update();
    return;
  }
  const int clamped = std::clamp(index, 0, count - 1);
  {
    // Programmatic selection: blocked so the combo's own handler cannot echo a `sourceChanged` the shell did
    // not ask for. Only the user's pick emits it (see the connection in Impl's constructor).
    const QSignalBlocker blocker(impl_->sourceCombo);
    impl_->sourceCombo->setCurrentIndex(clamped);
  }
  impl_->current = clamped;
  impl_->selected = -1;
  impl_->hovered = -1;
  impl_->liveSpans.clear();
  impl_->grid->setDocument(impl_->document());  // resets the scroll to the top of the new document
  impl_->grid->setSelected(-1);
  impl_->showPlaceholder();
  impl_->refreshStatus();
  impl_->grid->viewport()->update();
}

void HexPane::setLiveSpans(const std::vector<akseq::hexdoc::LiveSpan>& spans) {
  // The transport poll calls this whenever the tick changes; most ticks carry the same sounding events (a
  // long note spans many ticks), and a write/clear of the whole 64 KiB grid per tick was invisible work on
  // the Hex tab. Compare first so the grid repaints only when the highlighted bytes actually change.
  const bool same = impl_->liveSpans.size() == spans.size() &&
                    std::equal(spans.begin(), spans.end(), impl_->liveSpans.begin(),
                               [](const akseq::hexdoc::LiveSpan& a, const akseq::hexdoc::LiveSpan& b) {
                                 return a.begin == b.begin && a.end == b.end && a.track == b.track;
                               });
  if (same) return;
  impl_->liveSpans = spans;
  // Follow BEFORE the repaint so the frame that shows the new spans is already scrolled to them; the grid's
  // forward-only rule lives in `HexGrid::followRow`.
  impl_->followLiveSpans();
  impl_->grid->viewport()->update();
}

bool HexPane::followPlayhead() const { return impl_->follow; }

void HexPane::setFollowPlayhead(bool on) { impl_->setFollow(on); }

std::int64_t HexPane::selectedOffset() const { return impl_->selected; }

void HexPane::selectOffset(std::int64_t offset) {
  const auto* doc = impl_->document();
  if (doc == nullptr || offset < 0 || static_cast<std::uint64_t>(offset) >= doc->bytes().size()) {
    // OUT OF RANGE CLEARS. A selection that points past the end of a document the model just shrank would make
    // the explanation and the status line describe a byte that no longer exists.
    if (impl_->selected >= 0) {
      impl_->selected = -1;
      impl_->grid->setSelected(-1);
      impl_->showPlaceholder();
      impl_->refreshStatus();
      impl_->grid->viewport()->update();
    }
    return;
  }
  impl_->selected = offset;
  impl_->grid->setSelected(offset);
  impl_->grid->ensureOffsetVisible(offset);
  impl_->showExplanation(offset);
  impl_->refreshStatus();
  impl_->grid->viewport()->update();
}

QString HexPane::explanationTitle() const { return impl_->plainTitle; }

QString HexPane::explanationDetail() const { return impl_->plainDetail; }

QString HexPane::reportLine() const {
  const auto* doc = impl_->document();
  QString label;
  if (impl_->current >= 0 && impl_->current < static_cast<int>(impl_->sources.size())) {
    label = impl_->sources[static_cast<std::size_t>(impl_->current)].label;
  }
  const QString kind = doc != nullptr && !doc->info().kind.empty()
                           ? QString::fromStdString(doc->info().kind)
                           : QStringLiteral("-");
  const qlonglong bytes = doc != nullptr ? static_cast<qlonglong>(doc->bytes().size()) : 0;
  const qlonglong notes = doc != nullptr ? static_cast<qlonglong>(doc->noteCount()) : 0;
  // The title is the explanation's own one-line answer, so it is present exactly when a byte is selected; a
  // no-selection report prints an empty title rather than the panel's "Byte explanation" heading.
  const QString title =
      impl_->selected >= 0 ? escapeDoubleQuotes(singleLine(impl_->plainTitle)) : QString();
  return QStringLiteral("hex: source=\"%1\" kind=%2 bytes=%3 notes=%4 selected=%5 follow=%6 title=\"%7\"")
      .arg(escapeDoubleQuotes(singleLine(label)), kind)
      .arg(bytes)
      .arg(notes)
      .arg(static_cast<qlonglong>(impl_->selected))
      .arg(impl_->follow ? 1 : 0)
      .arg(title);
}

}  // namespace akseq::ui
