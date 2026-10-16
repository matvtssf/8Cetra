// render_pane.cpp — render the REAL PianoRollView offscreen, at a zoom and scroll of the caller's
// choosing, and write it out as a PNG.
//
// WHY THIS EXISTS (and why --screenshot is not enough).
//
// `--screenshot` captures the whole window, and the notation pane is ~300px tall against a FIXED 88-key
// range (keys 21..108). A note anywhere in the middle of the keyboard therefore sits below the pane's
// bottom edge and no amount of cropping the screenshot finds it — the vertical scroll is not reachable from
// the command line, and several rounds of cropping windows were spent discovering that. This drives the
// pane itself: same class, same paint path, same layout function, but the scale and the scroll are the
// caller's.
//
// It is the reason the pitch-slide bend could be verified at all. See AGENTS.md section 5: a green test
// suite cannot stand in for looking at the rendered result, and for this pane looking requires this tool.
//
// USAGE: tools/render_pane.ps1 -Song <path> -Track <1-based> -Ppt <pixels per tick> -ScrollX <px>
//                              -ScrollY <px> -Out <png> [-SelectEvent <index>] [-VZoom <factor>]
//
// It links against the application's own object files (everything except main.cpp.obj), so the code under
// test is the shipped paint code rather than a copy of it. If the application is mid-edit and does not
// compile, this does not compile either — which is honest: it is measuring the tree, not a snapshot of it.
#include <cstdio>
#include <cstdlib>
#include <string>

#include <QApplication>
#include <QMouseEvent>
#include <QPixmap>
#include <QScrollBar>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/psf/psf_file.h"
#include "piano_roll_view.h"
#include "theme.h"
#include "timeline_scale.h"

using namespace akseq::codec::akao;

int main(int argc, char** argv) {
  QApplication app(argc, argv);

  // The argument order is deliberately positional AND all-optional, so a one-line invocation works:
  //   render_pane <song> <track> <ppt> <vzoom> <scrollY> <out> <selectEvent> <scrollX>
  const char* song = argc > 1 ? argv[1] : "FF7PSF/101 The Prelude.minipsf";
  const int trackNo = argc > 2 ? std::atoi(argv[2]) : 1;   // 1-based, as the UI numbers tracks
  const double ppt = argc > 3 ? std::atof(argv[3]) : 2.0;  // pixels per tick; 0 means fit
  const double vzoom = argc > 4 ? std::atof(argv[4]) : 1.0;
  const int scrollY = argc > 5 ? std::atoi(argv[5]) : 0;
  const char* out = argc > 6 ? argv[6] : "scratch/pane.png";
  const long selectEvent = argc > 7 ? std::atol(argv[7]) : -1;  // -1 = nothing selected
  const int scrollX = argc > 8 ? std::atoi(argv[8]) : 0;
  // An optional PRESS, in viewport coordinates. A press on a note arms a note drag, and an armed drag is
  // what draws the dashed preview rim — so this is how "click a note and its outline is a rectangle" is
  // checked without a mouse.
  const int pressX = argc > 9 ? std::atoi(argv[9]) : -1;
  const int pressY = argc > 10 ? std::atoi(argv[10]) : -1;

  constexpr int kPaneW = 1200;
  constexpr int kPaneH = 320;

  auto chain = akseq::psf::loadChain(song);
  if (!chain.ok()) { std::fprintf(stderr, "render_pane: chain failed for %s\n", song); return 2; }
  auto prog = akseq::psf::flatten(chain.value);
  if (!prog.ok()) { std::fprintf(stderr, "render_pane: flatten failed\n"); return 2; }
  auto dec = akseq::codec::akao::decode(prog.value.image, prog.value.loadVma);
  if (!dec.ok()) { std::fprintf(stderr, "render_pane: decode failed\n"); return 2; }
  const Sequence& seq = dec.value;

  akseq::ui::PianoRollView view;
  view.setTheme(akseq::ui::Theme::dark());
  view.resize(kPaneW, kPaneH);
  view.setSequence(&seq, QString::fromUtf8(song));
  view.setVerticalZoom(vzoom);
  view.setSelectedTrack(trackNo - 1);
  if (selectEvent >= 0) view.setSelectedEvent(trackNo - 1, static_cast<std::size_t>(selectEvent));
  view.show();
  app.processEvents();

  // THE X AXIS IS THE SHARED ONE. Driving the view's own `setZoom` changes nothing the painter reads —
  // the pane asks the scale for both its origin and its pixels-per-tick — so the zoom and the scroll are
  // set here. The first version of this tool set them on the view and rendered at the fit scale, which
  // looked like "the note is not drawn" rather than "the zoom was ignored".
  akseq::ui::TimelineScale scale;
  scale.setOriginX(236);
  scale.fit(kPaneW - 236 - 15, static_cast<std::int32_t>(view.layoutTickSpan()));
  if (ppt > 0.0) scale.setPixelsPerTick(ppt);
  scale.setScrollX(scrollX);
  view.setScale(&scale);
  view.applyScale();
  app.processEvents();
  view.verticalScrollBar()->setValue(scrollY);
  app.processEvents();

  if (pressX >= 0 && pressY >= 0) {
    const QPointF at(pressX, pressY);
    QMouseEvent press(QEvent::MouseButtonPress, at, view.viewport()->mapToGlobal(at),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    app.processEvents();
    std::printf("pressed at (%d,%d): selected track=%d event=%zd (a hit means the drag is armed)\n",
                pressX, pressY, view.selectedEventTrack(),
                static_cast<ptrdiff_t>(view.selectedEventIndex()));
  }

  // A SWEEP FOR THE NOTE. `-PressY -2` walks a vertical line of presses and reports the first one that
  // lands on a note, so the caller does not have to guess where the hit test thinks the note is. It is how
  // the press coordinate was found when an estimate derived from the row arithmetic missed.
  if (pressX >= 0 && pressY == -2) {
    for (int y = 20; y < view.viewport()->height(); y += 2) {
      const QPointF at(pressX, y);
      QMouseEvent press(QEvent::MouseButtonPress, at, view.viewport()->mapToGlobal(at),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(view.viewport(), &press);
      app.processEvents();
      if (view.selectedEventTrack() >= 0) {
        std::printf("sweep: the first hit at x=%d is y=%d (track %d, event %zd)\n", pressX, y,
                    view.selectedEventTrack(),
                    static_cast<ptrdiff_t>(view.selectedEventIndex()));
        break;
      }
    }
  }

  const QPixmap shot = view.grab();
  std::printf("rowHeight=%d ppt=%.4f span=%u vscroll=%d hscroll=%d notesPainted=%d\n",
              view.axisRowHeight(), view.effectivePixelsPerTick(), view.layoutTickSpan(),
              view.verticalScrollBar()->value(), view.horizontalScrollBar()->value(),
              view.lastNotesPainted());
  std::printf("%s\n", view.noteOrderReport().c_str());

  if (!shot.save(QString::fromUtf8(out))) {
    std::fprintf(stderr, "render_pane: could not write %s\n", out);
    return 1;
  }
  std::printf("saved %s (%dx%d)\n", out, shot.width(), shot.height());
  // A pane that painted NO notes is reported as a failure: an empty picture is the one result that looks
  // like evidence while proving nothing, and it is what a wrong scroll or a wrong zoom produces.
  return view.lastNotesPainted() > 0 ? 0 : 3;
}
