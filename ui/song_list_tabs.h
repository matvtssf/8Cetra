// The Music / Sound Effects tab strip, and the words around it, shared by both song lists.
//
// WHY A HELPER. docs/124 D1 gives every ROM/ISO collection TWO lists where there used to be one - the
// songs and the sound effects - and the user asked for them "in both of the song lists (the modal and
// the sidebar tab)" (docs/124 §124.0). Two surfaces with their own tab bar would drift the moment one
// of them changed a label, a count sentence or a fill colour, which is exactly the drift
// `song_list_filter.h` exists to prevent for the search row. So the strip, its two labels, the count
// sentence, the empty-tab message and the only stylesheet that draws it all live here.
//
// THE TAB ORDER IS THE CATALOGUE'S OWN (song_catalog.h): index 0 is `SongKind::Music`, index 1 is
// `SongKind::SoundEffect`. A row number means nothing without the tab that produced it - the two kinds
// are two vectors - so the two conversion helpers below are the only place that pairing is written.
//
// THE STRIP IS CREATED HIDDEN. The folder list (a directory of .psf/.minipsf files) has no
// sound-effect source, so it keeps its single list and no tabs; a surface shows this bar only when a
// catalogued ROM/ISO collection arrives (docs/124 D1).
//
// THE ONE-THEME RULE (AGENTS.md §8): every colour in `songListTabsStyleSheet` is a Theme token, and the
// tab labels come from the localisation catalog. No literal is spelled here.

#pragma once

#include "theme.h"

#include "akseq/collection/song_catalog.h"
#include "akseq/loc/loc.h"

#include <QString>
#include <QTabBar>
#include <QWidget>

#include <cstddef>
#include <string>

namespace akseq::ui {

// The tab bar's indexes, named because `QTabBar::currentIndex()` is an int and the model's kind is an
// enum: these constants are the one place the two are known to agree.
inline constexpr int kSongListTabMusic = 0;
inline constexpr int kSongListTabSoundEffect = 1;

[[nodiscard]] inline int songListTabIndex(akseq::collection::SongKind kind) noexcept {
  return kind == akseq::collection::SongKind::SoundEffect ? kSongListTabSoundEffect : kSongListTabMusic;
}

[[nodiscard]] inline akseq::collection::SongKind songListTabKind(int index) noexcept {
  return index == kSongListTabSoundEffect ? akseq::collection::SongKind::SoundEffect
                                          : akseq::collection::SongKind::Music;
}

// A tab's caption. Retranslation calls this again rather than caching the text, so the persistent
// sidebar pane cannot keep the previous locale's word for a tab.
[[nodiscard]] inline QString songListTabLabel(akseq::collection::SongKind kind) {
  return QString::fromStdString(akseq::loc::tr(
      kind == akseq::collection::SongKind::SoundEffect ? "songlist.tab.soundeffect"
                                                       : "songlist.tab.music"));
}

// THE COUNT LINE UNDER THE TABS. The active tab's own noun: a sound effect is not a song, so the
// sound-effect tab reads "N sound effects in collection" (`songlist.count.effects`) and the music tab
// keeps the existing `songlist.count` sentence.
[[nodiscard]] inline QString songListCountText(akseq::collection::SongKind kind, std::size_t count) {
  return QString::fromStdString(akseq::loc::tr(
      kind == akseq::collection::SongKind::SoundEffect ? "songlist.count.effects" : "songlist.count",
      {{"count", std::to_string(count)}}));
}

// WHAT AN EMPTY SOUND-EFFECT TAB SAYS. A ROM or disc whose effect scan found nothing must say so in
// words - an empty list beside blank info fields reads as a broken list, the defect docs/124 §124.1
// records for the FF5/FF6 Song List.
[[nodiscard]] inline QString songListEmptyTabMessage() {
  return QString::fromStdString(akseq::loc::tr("songlist.tab.empty"));
}

// A CHECK-ONLY TAB SEAM, the `AKSEQ_SONGLIST_SHOT` idiom in song_list_dialog.cpp. A headless capture
// cannot click a tab (the strip is deliberately not focusable), and the two tabs are this round's whole
// subject, so `AKSEQ_SONGLIST_TAB=soundeffect` opens the surface ON the effects tab for a screenshot.
// Inert unless the variable is set; a check that drives the SHIPPED widget this way is worth more than
// one that calls setCurrentIndex directly, because a mechanism that works when driven directly but is
// not wired in the shipped path is AGENTS.md section 5's third trap.
[[nodiscard]] inline bool songListTabOverrideForCheck(akseq::collection::SongKind& kind) {
  const QString wanted = qEnvironmentVariable("AKSEQ_SONGLIST_TAB").trimmed().toLower();
  if (wanted == QStringLiteral("soundeffect") || wanted == QStringLiteral("sfx")) {
    kind = akseq::collection::SongKind::SoundEffect;
    return true;
  }
  if (wanted == QStringLiteral("music")) {
    kind = akseq::collection::SongKind::Music;
    return true;
  }
  return false;
}

// THE STRIP ITSELF. Hidden on creation: the caller decides when a catalogued collection makes it
// meaningful. Both labels are installed here so a fresh dialog and a retranslated pane start from the
// same wording.
[[nodiscard]] inline QTabBar* makeSongListTabBar(QWidget* parent) {
  auto* bar = new QTabBar(parent);
  bar->setObjectName(QStringLiteral("songListTabs"));
  bar->setFocusPolicy(Qt::NoFocus);
  bar->setDrawBase(false);
  bar->setExpanding(true);
  bar->setUsesScrollButtons(false);
  bar->addTab(songListTabLabel(akseq::collection::SongKind::Music));
  bar->addTab(songListTabLabel(akseq::collection::SongKind::SoundEffect));
  bar->setVisible(false);
  return bar;
}

// RE-WORD THE TABS IN THE CURRENT LOCALE. Only the persistent pane needs this (the modal is built fresh
// for every opening and has no theme/locale-change path - see song_list_dialog.h), but the helper is
// here rather than there so both surfaces read the same catalog keys.
inline void retranslateSongListTabBar(QTabBar* bar) {
  if (bar == nullptr || bar->count() <= kSongListTabSoundEffect) return;
  bar->setTabText(kSongListTabMusic, songListTabLabel(akseq::collection::SongKind::Music));
  bar->setTabText(kSongListTabSoundEffect, songListTabLabel(akseq::collection::SongKind::SoundEffect));
}

// THE STRIP'S LOOK, DERIVED FROM THE THEME. QTabBar is styled by QSS or not at all, and the OS shape it
// otherwise draws belongs to no theme in this tree. Each colour below is a token: `panelBg` for an
// idle tab, `accent` for the selected one, `textOnAccent` for its caption, `textDim`/`textPrimary` for
// the two text states and `border` for the edge - so a theme change moves the tabs with everything
// else. The radius is the metric scale's, not a new pixel number.
[[nodiscard]] inline QString songListTabsStyleSheet(const Theme& theme) {
  QString sheet = QStringLiteral(
      "QTabBar { background: transparent; }"
      "QTabBar::tab { background: %1; color: %2; border: 1px solid %3; border-radius: %4px;"
      " padding: 4px 10px; margin-right: 3px; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; }"
      "QTabBar::tab:selected { background: %5; color: %6; border: 1px solid %5; }"
      "QTabBar::tab:hover:!selected { background: %7; color: %8; }");
  sheet = sheet.arg(theme.panelBg.name());       // %1  idle tab fill
  sheet = sheet.arg(theme.textDim.name());       // %2  idle tab caption
  sheet = sheet.arg(theme.border.name());        // %3  idle tab edge
  sheet = sheet.arg(QString::number(metrics::kRadius));  // %4  the metric scale's radius
  sheet = sheet.arg(theme.accent.name());        // %5  selected tab fill/edge
  sheet = sheet.arg(theme.textOnAccent.name());  // %6  caption on the accent fill
  sheet = sheet.arg(theme.panelAltBg.name());    // %7  hovered-but-not-selected fill
  sheet = sheet.arg(theme.textPrimary.name());   // %8  hovered-but-not-selected caption
  return sheet;
}

// A tab bar is themed by its OWN stylesheet, because the two surfaces also carry a stylesheet on the
// root widget and a selector for another surface's object name there would be the wrong fix. The pane's
// setTheme() calls this again; the dialog calls it once, in its constructor.
inline void applySongListTabsTheme(QTabBar* bar, const Theme& theme) {
  if (bar != nullptr) bar->setStyleSheet(songListTabsStyleSheet(theme));
}

}  // namespace akseq::ui
