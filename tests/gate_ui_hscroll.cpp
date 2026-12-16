// gate_ui_hscroll — regression gate for shared horizontal scroll & right-edge range.
//
// PINS FOUR FIXED BUGS:
//   1. Repeated `PianoRollView::setScale()` / `ArrangementView::setScale()` calls (every
//      `MainWindow::refreshTimelineScale()`) must NOT stack duplicate `QScrollBar::valueChanged`
//      connections that cascade into an exponential hang when scrolling to the right edge.
//   2. Scrolling past `maxScrollX()` must clamp cleanly without re-emitting `scaleChanged()`.
//   3. `TimelineScale::maxScrollX()` accounts for widened gutters (`originX_ - kTimelineOrigin`)
//      and a zoomed right-edge margin so scrolling to 100% reveals the true end of the song.
//   4. Pure horizontal scrolling preserves `PianoRollView` layout caches without rebuilding on
//      every pixel, and `ArrangementView`, `PianoRollView`, and `EffectRackView` scrollbars agree.

#include "arrangement_view.h"
#include "effect_rack_view.h"
#include "piano_roll_view.h"
#include "theme.h"
#include "timeline_scale.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/timeline_expand.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QWidget>

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

bool fail(const char* msg) {
  std::fprintf(stderr, "gate_ui_hscroll FAIL: %s\n", msg);
  return false;
}

akseq::codec::akao::Sequence buildTestSequence(std::int32_t lastTick) {
  using namespace akseq::codec::akao;
  Sequence seq;
  seq.ppqn = kPpqn;
  seq.trackBits = 0x1;

  Track tr;
  tr.endTick = lastTick;
  tr.reachedEnd = true;

  for (std::int32_t t = 0; t < lastTick; t += 192) {
    Event ev;
    ev.offset = static_cast<std::uint32_t>(tr.events.size());
    ev.opcode = 0x00;
    ev.category = Category::Note;
    ev.mnemonic = "Note";
    ev.tick = t;
    ev.duration = std::min<std::int32_t>(192, lastTick - t);
    ev.key = 60 + (t / 192) % 12;
    ev.velocity = 100;
    tr.events.push_back(ev);
  }
  Event endEv;
  endEv.offset = static_cast<std::uint32_t>(tr.events.size());
  endEv.opcode = 0xC0;
  endEv.category = Category::End;
  endEv.mnemonic = "End";
  endEv.tick = lastTick;
  tr.events.push_back(endEv);

  seq.noteCount = tr.events.size() - 1;
  seq.tracks.push_back(std::move(tr));
  return seq;
}

bool runTests() {
  using namespace akseq::ui;

  constexpr std::int32_t kLastTick = 10048;
  constexpr int kBodyW = 1087;
  constexpr int kWidenedOriginX = 236;

  const auto seq = buildTestSequence(kLastTick);
  const auto timeline = akseq::play::buildExpandedTimeline(seq);

  QWidget host;
  host.resize(1360, 820);
  auto* layout = new QVBoxLayout(&host);
  layout->setContentsMargins(0, 0, 0, 0);

  auto* arrangement = new ArrangementView(&host);
  auto* roll = new PianoRollView(&host);
  auto* rack = new EffectRackView(&host);
  layout->addWidget(arrangement, 1);
  layout->addWidget(roll, 2);
  layout->addWidget(rack, 1);

  const Theme theme = Theme::dark();
  arrangement->setTheme(theme);
  roll->setTheme(theme);
  rack->setTheme(theme);

  arrangement->setSequence(&seq);
  arrangement->setTimeline(&timeline);
  roll->setSequence(&seq, QStringLiteral("Test Prelude"));
  rack->setSequence(&seq);
  rack->setTrack(0);

  host.setAttribute(Qt::WA_DontShowOnScreen, true);
  host.show();
  QApplication::processEvents();

  TimelineScale scale;
  scale.setOriginX(kWidenedOriginX);
  scale.fit(kBodyW, kLastTick);
  scale.setPixelsPerTick(scale.pixelsPerTick() * 4.0);

  int scaleChangedCount = 0;
  auto refreshTimelineScale = [&]() {
    arrangement->setScale(&scale);
    arrangement->applyScale();
    roll->setScale(&scale);
    roll->applyScale();
    rack->setTimeline(scale.originX(), scale.pixelsPerTick(), scale.scrollX());
  };

  QObject::connect(arrangement, &ArrangementView::scaleChanged, &host, [&]() {
    ++scaleChangedCount;
    refreshTimelineScale();
  });
  QObject::connect(roll, &PianoRollView::scaleChanged, &host, [&]() {
    ++scaleChangedCount;
    refreshTimelineScale();
  });

  // 1. Trigger 200 refresh passes (what repeated zooms/scrolls do in live use) before scrolling.
  for (int i = 0; i < 200; ++i) {
    refreshTimelineScale();
  }
  QApplication::processEvents();

  auto* effectBar = rack->findChild<QScrollBar*>(QStringLiteral("effectRackHScrollBar"));
  if (effectBar == nullptr) return fail("effectRackHScrollBar child not found");

  const std::int32_t expectedMaxScroll = scale.maxScrollX();
  if (expectedMaxScroll <= 3000) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: maxScrollX=%d expected > 3000\n", expectedMaxScroll);
    return false;
  }
  if (roll->horizontalScrollBar()->maximum() != expectedMaxScroll) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: roll maximum=%d != maxScrollX=%d\n",
                 roll->horizontalScrollBar()->maximum(), expectedMaxScroll);
    return false;
  }
  if (arrangement->horizontalScrollBar()->maximum() != expectedMaxScroll) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: arrangement maximum=%d != maxScrollX=%d\n",
                 arrangement->horizontalScrollBar()->maximum(), expectedMaxScroll);
    return false;
  }
  if (effectBar->maximum() != expectedMaxScroll || !effectBar->isEnabled() ||
      !arrangement->horizontalScrollBar()->isEnabled()) {
    return fail("effectRackHScrollBar / arrangement scrollbar range or enablement out of sync");
  }

  // Force PianoRollView layout build once at the current zoom so we can prove scrolling keeps it.
  if (roll->layoutNoteCount() == 0) return fail("PianoRollView layout has no notes");
  const double builtPpt = roll->layoutPixelsPerTick();
  if (builtPpt <= 0.0) return fail("PianoRollView layoutPixelsPerTick <= 0 after rebuild");

  // 2. Sweep horizontal scroll across 100 positions via the bottom EffectRackView scrollbar, then
  // drive right to maximum() and deliberately overshoot past maximum().
  scaleChangedCount = 0;
  QElapsedTimer timer;
  timer.start();

  for (int step = 1; step <= 100; ++step) {
    const int target = static_cast<int>(
        (static_cast<long long>(expectedMaxScroll) * step) / 100);
    effectBar->setValue(target);
  }
  QApplication::processEvents();

  const qint64 sweepMs = timer.elapsed();
  if (sweepMs > 1500) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: 100-step sweep took %lld ms (expected <= 1500 ms)\n",
                 static_cast<long long>(sweepMs));
    return false;
  }
  if (scaleChangedCount > 105) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: scaleChanged storm detected (%d emissions for 100 steps)\n",
                 scaleChangedCount);
    return false;
  }

  // Layout scale must stay cached across pure horizontal scroll.
  if (std::abs(roll->layoutPixelsPerTick() - builtPpt) > 1e-12) {
    return fail("PianoRollView layoutPixelsPerTick changed during pure horizontal scroll");
  }

  // Deliberately drive roll scrollbar past maxScrollX() to verify clamping does not cascade.
  const int beforeOvershootSignals = scaleChangedCount;
  roll->horizontalScrollBar()->setValue(expectedMaxScroll + 500);
  QApplication::processEvents();
  if (scaleChangedCount != beforeOvershootSignals) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: overshoot triggered extra scaleChanged (%d -> %d)\n",
                 beforeOvershootSignals, scaleChangedCount);
    return false;
  }

  // 3. Assert all panes landed at the true right end and the song's final tick is visible.
  if (scale.scrollX() != expectedMaxScroll ||
      roll->horizontalScrollBar()->value() != expectedMaxScroll ||
      arrangement->horizontalScrollBar()->value() != expectedMaxScroll ||
      effectBar->value() != expectedMaxScroll) {
    std::fprintf(stderr,
                 "gate_ui_hscroll FAIL: right-end mismatch scale=%d roll=%d arr=%d rack=%d expected=%d\n",
                 scale.scrollX(), roll->horizontalScrollBar()->value(),
                 arrangement->horizontalScrollBar()->value(), effectBar->value(), expectedMaxScroll);
    return false;
  }

  const int rightEdgeX = kWidenedOriginX + kBodyW - (kWidenedOriginX - kTimelineOrigin);
  const int finalTickX = scale.xForTick(kLastTick);
  if (finalTickX > rightEdgeX) {
    std::fprintf(stderr, "gate_ui_hscroll FAIL: final tick x=%d exceeds visible right edge=%d\n",
                 finalTickX, rightEdgeX);
    return false;
  }

  std::printf("gate_ui_hscroll PASS: maxScrollX=%d finalTickX=%d<=%d sweepMs=%lld emissions=%d\n",
              expectedMaxScroll, finalTickX, rightEdgeX, static_cast<long long>(sweepMs),
              scaleChangedCount);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  return runTests() ? 0 : 1;
}
