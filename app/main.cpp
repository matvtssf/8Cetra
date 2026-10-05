// Akao Sequencer — Win32 shell.
//
// A thin native window over `akseq_core`: pick a song on the left, see its piano roll on the
// right, and watch a playhead move over it. All the geometry comes from
// `akseq::view::buildPianoRollLayout`, the same code that produces the SVG, so the two views
// cannot drift apart.
//
// Scope note: this is deliberately the smallest thing that is a real application. It has no audio
// yet (the SPU engine is still being finished), no editing, and no toolkit framework. The dossier's
// Flutter-vs-JUCE decision (OQ-1) is about the *editing* UI and still needs the Japanese IME test,
// so it is not pre-empted here. The core stays portable; only this directory is Win32.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

// windows.h defines min/max as macros, which breaks std::min/std::max/std::clamp in this file.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/psf/psf_file.h"
#include "akseq/view/piano_roll.h"
#include "akseq/play/player.h"
#include "akseq/edit/song_edit.h"
#include "akseq/edit/undo.h"

// The WASAPI backend is another workstream's; it is compiled in only when its target exists, so
// this file links either way. Without it the app still runs and drives the same Player silently,
// which keeps the playhead honest rather than inventing a timer of its own.
#ifdef AKSEQ_HAS_AUDIO
#include "akseq/audio/audio_output.h"
#endif

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Sequence;
using akseq::view::PianoRollLayout;
using akseq::view::PianoRollOptions;

namespace {

constexpr int kSidebarWidth = 268;
constexpr int kHeaderHeight = 52;
constexpr int kTransportHeight = 34;
constexpr int kAxisWidth = 48;
// Where the roll's x=0 line lands on screen, and where the roll area starts. Drawing and hit
// testing both go through these, so a click cannot drift away from what was drawn.
constexpr int kNotesLeft = kSidebarWidth + 12 + kAxisWidth;
constexpr int kRollTop = kHeaderHeight;
constexpr unsigned kSampleRate = 44100;  // the SPU's native rate
constexpr UINT_PTR kPlayTimer = 1;
constexpr int kPlayTimerMs = 16;

struct AppState {
  fs::path folder;
  std::vector<fs::path> songs;
  int current = -1;

  Sequence seq;
  bool loaded = false;
  std::string loadError;

  PianoRollLayout layout;

  // Playback. The playhead and the transport both read the Player's own frame cursor, so what is
  // on screen is what is being rendered — not a parallel clock that drifts away from the audio.
  std::unique_ptr<akseq::play::Player> player;
  std::shared_ptr<const akseq::play::AkaoBank> bank;  // parsed once, reused across edits
  double ticksPerFrame = 0.0;
  bool audioRunning = false;
  // Neutral until the device is actually tried. Saying "silent (no device backend)" here was
  // misleading: it claimed the machine had no audio before anything had been attempted.
  std::string audioStatus = "not started (press space)";
  std::string bankName = "preview";
  std::vector<std::int16_t> scratch;
#ifdef AKSEQ_HAS_AUDIO
  std::unique_ptr<akseq::audio::AudioOutput> output;
#endif

  // Editing. `flattened` is the program the song was decoded from and is kept because the export
  // needs it: the encoder preserves the bytes the model does not determine from exactly this image,
  // so an edit can never silently lose them.
  std::vector<std::uint8_t> flattened;
  fs::path sourcePath;
  int selectedTrack = -1;
  std::size_t selectedEvent = 0;
  bool dirty = false;
  std::string statusMessage;
  RECT exportRect{};  // where the transport's Export button was drawn, so the click matches it
  RECT undoRect{};
  RECT redoRect{};
  akseq::edit::UndoStack undo;

  int scrollX = 0;
  int scrollY = 0;

  bool playing = false;
  double playTick = 0.0;

  HWND list = nullptr;
};

AppState g_app;

std::wstring toWide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

// "#RRGGBB" -> COLORREF (0x00BBGGRR). The palette is ours, so this cannot fail.
COLORREF parseColour(const char* hex) {
  auto hexDigit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
  };
  const int r = hexDigit(hex[1]) * 16 + hexDigit(hex[2]);
  const int g = hexDigit(hex[3]) * 16 + hexDigit(hex[4]);
  const int b = hexDigit(hex[5]) * 16 + hexDigit(hex[6]);
  return RGB(r, g, b);
}

// Screen position of a layout coordinate. One implementation, used by both drawing and hit
// testing, so a click can never disagree with what the user is looking at.
int noteScreenX(int layoutX) {
  return kNotesLeft + layoutX - g_app.layout.marginLeft - g_app.scrollX;
}
int noteScreenY(int layoutY) {
  return kRollTop + layoutY - g_app.layout.marginTop - g_app.scrollY;
}

void scanSongs() {
  g_app.songs.clear();
  std::error_code ec;
  if (!fs::is_directory(g_app.folder, ec)) return;
  for (const auto& entry : fs::directory_iterator(g_app.folder, ec)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() == ".minipsf") g_app.songs.push_back(entry.path());
  }
  std::sort(g_app.songs.begin(), g_app.songs.end());
}

#ifdef AKSEQ_HAS_AUDIO
// Called on the device thread. Must not allocate or lock — it only calls into the Player.
void audioRenderThunk(void* user, std::int16_t* out, std::size_t frames) {
  auto* player = static_cast<akseq::play::Player*>(user);
  if (player != nullptr) player->render(out, frames);
}
#endif

bool startAudio() {
#ifdef AKSEQ_HAS_AUDIO
  if (g_app.player == nullptr) return false;
  if (g_app.output == nullptr) g_app.output = akseq::audio::createAudioOutput();
  if (g_app.output == nullptr) {
    g_app.audioStatus = "silent (no device backend)";
    return false;
  }
  akseq::audio::AudioOutputDesc desc;
  if (!g_app.output->start(desc, &audioRenderThunk, g_app.player.get())) {
    g_app.audioStatus = "silent: " + g_app.output->lastError();
    g_app.audioRunning = false;
    return false;
  }
  g_app.audioRunning = true;
  g_app.audioStatus = "WASAPI 44100 Hz stereo";
  return true;
#else
  g_app.audioStatus = "silent (no device backend)";
  return false;
#endif
}

void stopAudio() {
#ifdef AKSEQ_HAS_AUDIO
  if (g_app.output != nullptr && g_app.audioRunning) g_app.output->stop();
#endif
  g_app.audioRunning = false;
}

bool loadSong(int index) {
  if (index < 0 || index >= static_cast<int>(g_app.songs.size())) return false;
  g_app.loaded = false;
  g_app.loadError.clear();
  g_app.seq = Sequence{};
  g_app.layout = PianoRollLayout{};

  const fs::path& file = g_app.songs[static_cast<std::size_t>(index)];
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    g_app.loadError = std::string("chain: ") + akseq::base::codeName(chain.error.code);
    return false;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    g_app.loadError = "flatten: " + program.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    g_app.loadError = std::string("decode: ") + akseq::base::codeName(decoded.error.code) + ": " +
                      decoded.error.detail;
    return false;
  }

  g_app.seq = std::move(decoded.value);
  PianoRollOptions options;
  options.title = file.filename().string();
  g_app.layout = akseq::view::buildPianoRollLayout(g_app.seq, options);

  // Stop the device before replacing the Player: the render callback holds a pointer to it.
  stopAudio();
  g_app.playing = false;
  akseq::play::PlayerOptions playOptions;
  // Parse the sample bank once and keep it: rebuilding it on every edit would rescan 1.9 MB.
  if (!g_app.bank) {
    if (auto found = akseq::play::AkaoBank::find(program.value.image)) {
      g_app.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*found));
    }
  }
  playOptions.bank = g_app.bank;
  g_app.player = std::make_unique<akseq::play::Player>(g_app.seq, playOptions);
  g_app.bankName = g_app.player->bankName();
  const double ppqn = g_app.seq.ppqn > 0 ? static_cast<double>(g_app.seq.ppqn) : 48.0;
  g_app.ticksPerFrame =
      (g_app.player->effectiveBpm() * ppqn / 60.0) / static_cast<double>(kSampleRate);
  g_app.scratch.assign(4096, 0);

  g_app.current = index;
  g_app.sourcePath = file;
  g_app.flattened = program.value.image;  // kept for the export's overlay
  g_app.selectedTrack = -1;
  g_app.dirty = false;
  g_app.statusMessage.clear();
  g_app.undo.reset(g_app.seq);  // the loaded song is the furthest back undo can go
  g_app.scrollX = 0;
  g_app.scrollY = 0;
  g_app.playTick = 0.0;
  g_app.loaded = true;
  return true;
}

int visibleRollWidth(HWND hwnd) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  return std::max<int>(static_cast<int>(rc.right) - kSidebarWidth - 24, 100);
}

int visibleRollHeight(HWND hwnd) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  return std::max<int>(static_cast<int>(rc.bottom) - kHeaderHeight - kTransportHeight, 80);
}

void clampScroll(HWND hwnd) {
  const int maxX = std::max(0, g_app.layout.rollWidth - visibleRollWidth(hwnd));
  const int maxY = std::max(0, g_app.layout.rollHeight - visibleRollHeight(hwnd));
  g_app.scrollX = std::clamp(g_app.scrollX, 0, maxX);
  g_app.scrollY = std::clamp(g_app.scrollY, 0, maxY);
}

void showStatus(std::string text) { g_app.statusMessage = std::move(text); }

// Rebuild everything that depends on the model. Split from the undo bookkeeping so undoing can
// reuse it without recording a new history entry (which would make undo itself undoable, forever).
void rebuildFromModel() {
  stopAudio();
  g_app.playing = false;
  akseq::play::PlayerOptions playOptions;
  playOptions.bank = g_app.bank;
  // The drum kits (0xEC) live in the sequence overlay, not the sample bank, so the player needs the
  // image it was decoded from as well.
  playOptions.image = g_app.flattened;
  g_app.player = std::make_unique<akseq::play::Player>(g_app.seq, playOptions);
  PianoRollOptions options;
  options.title = g_app.sourcePath.filename().string();
  g_app.layout = akseq::view::buildPianoRollLayout(g_app.seq, options);
  g_app.dirty = true;
}

void applyModelChange(const char* label) {
  rebuildFromModel();
  g_app.undo.commit(g_app.seq, label);
}

void undoEdit() {
  if (!g_app.loaded) return;
  const auto* state = g_app.undo.undo();
  if (state == nullptr) {
    showStatus("nothing left to undo");
    return;
  }
  g_app.seq = *state;
  rebuildFromModel();
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "undid %s  (%zu step(s) left)",
                g_app.undo.label().empty() ? "the edit" : g_app.undo.label().c_str(),
                g_app.undo.undoDepth());
  showStatus(buffer);
}

void redoEdit() {
  if (!g_app.loaded) return;
  const auto* state = g_app.undo.redo();
  if (state == nullptr) {
    showStatus("nothing to redo");
    return;
  }
  g_app.seq = *state;
  rebuildFromModel();
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "redid %s  (%zu step(s) forward)",
                g_app.undo.label().empty() ? "the edit" : g_app.undo.label().c_str(),
                g_app.undo.redoDepth());
  showStatus(buffer);
}

void pickNote(int screenX, int screenY) {
  if (!g_app.loaded) return;
  g_app.selectedTrack = -1;

  // A note is 2-14 pixels tall, so demanding the cursor be inside it makes selection feel broken.
  // Search backwards (later notes are drawn on top) for an exact hit, and otherwise take the
  // nearest note within a small radius — the snap an editor is expected to have.
  constexpr int kSnapX = 10;
  constexpr int kSnapY = 8;
  int bestDistance = 1 << 30;
  const akseq::view::NoteRect* best = nullptr;

  for (std::size_t i = g_app.layout.notes.size(); i-- > 0;) {
    const auto& n = g_app.layout.notes[i];
    const int x = noteScreenX(n.x);
    const int y = noteScreenY(n.y);
    const int w = std::max(n.w, 3);
    const int h = std::max(n.h, 3);

    if (screenX >= x && screenX < x + w && screenY >= y && screenY < y + h) {
      best = &n;
      bestDistance = 0;
      break;
    }
    const int dx = screenX < x ? x - screenX : (screenX >= x + w ? screenX - (x + w) : 0);
    const int dy = screenY < y ? y - screenY : (screenY >= y + h ? screenY - (y + h) : 0);
    if (dx <= kSnapX && dy <= kSnapY) {
      const int distance = dx * dx + dy * dy;
      if (distance < bestDistance) {
        bestDistance = distance;
        best = &n;
      }
    }
  }

  if (best == nullptr) {
    showStatus("no note near there");
    return;
  }
  g_app.selectedTrack = static_cast<int>(best->track);
  g_app.selectedEvent = best->eventIndex;
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "selected track %d, note %zu (key %d, tick %u)%s",
                g_app.selectedTrack, g_app.selectedEvent, best->key, best->tick,
                bestDistance == 0 ? "" : " [snapped]");
  showStatus(buffer);
}

void transposeSelection(int semitones, bool wholeSong) {
  if (!g_app.loaded) return;

  if (wholeSong) {
    std::size_t skipped = 0;
    const std::size_t moved = akseq::edit::transposeAll(g_app.seq, semitones, &skipped);
    if (moved == 0) {
      showStatus("nothing could move");
      return;
    }
    applyModelChange("transpose");
    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "song %+d: %zu note(s) moved, %zu skipped (would leave "
                                          "their octave)",
                  semitones, moved, skipped);
    showStatus(buffer);
    return;
  }

  if (g_app.selectedTrack < 0) {
    showStatus("click a note first (or use shift+[ / shift+] for the whole song)");
    return;
  }
  const auto track = static_cast<std::size_t>(g_app.selectedTrack);
  const int currentKey = g_app.seq.tracks[track].events[g_app.selectedEvent].key;
  auto changed = akseq::edit::setNoteKey(g_app.seq, track, g_app.selectedEvent,
                                         currentKey + semitones);
  if (!changed.ok()) {
    showStatus(std::string("cannot move: ") + changed.error.detail);
    return;
  }
  applyModelChange("note");
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer), "note %zu: key %d -> %d", g_app.selectedEvent,
                changed.value.keyBefore, changed.value.keyAfter);
  showStatus(buffer);
}

// Write the edited song out. Beside the source, because a MiniPSF's `_lib` tag names a file that
// must sit next to it — writing it elsewhere produces a file that looks fine and will not load.
void exportEdited() {
  if (!g_app.loaded) return;
  if (!g_app.dirty) {
    showStatus("nothing to export: no edits yet");
    return;
  }
  const fs::path out = g_app.sourcePath.parent_path() /
                       (g_app.sourcePath.stem().string() + "_edited.minipsf");
  auto report = akseq::edit::exportSong(g_app.sourcePath, g_app.seq, g_app.flattened, out);
  if (!report.ok()) {
    showStatus(std::string("export failed: ") + report.error.detail);
    return;
  }
  char buffer[256];
  std::snprintf(buffer, sizeof(buffer), "wrote %s (%zu bytes, %d%% from the model)",
                out.filename().string().c_str(), report.value.bytesWritten,
                report.value.eventCoveragePercent);
  showStatus(buffer);
  g_app.dirty = false;
}

void drawApp(HWND hwnd, HDC target) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  const int width = rc.right;
  const int height = rc.bottom;

  // --- sidebar ---------------------------------------------------------------
  RECT sidebar{0, 0, kSidebarWidth, height};
  HBRUSH sidebarBrush = CreateSolidBrush(RGB(22, 24, 30));
  FillRect(target, &sidebar, sidebarBrush);
  DeleteObject(sidebarBrush);

  RECT body{kSidebarWidth, 0, width, height};
  HBRUSH bodyBrush = CreateSolidBrush(RGB(18, 20, 26));
  FillRect(target, &body, bodyBrush);
  DeleteObject(bodyBrush);

  // --- header ---------------------------------------------------------------
  RECT header{kSidebarWidth, 0, width, kHeaderHeight};
  HBRUSH headerBrush = CreateSolidBrush(RGB(28, 32, 42));
  FillRect(target, &header, headerBrush);
  DeleteObject(headerBrush);

  SetBkMode(target, TRANSPARENT);
  SetTextColor(target, RGB(242, 244, 248));

  HFONT titleFont = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Segoe UI");
  HGDIOBJ oldFont = SelectObject(target, titleFont);

  const std::string title = g_app.current >= 0
                                ? g_app.songs[static_cast<std::size_t>(g_app.current)]
                                      .filename()
                                      .string()
                                : std::string("Akao Sequencer");
  const std::wstring wideTitle = toWide(title);
  RECT titleRect{kSidebarWidth + 16, 6, width - 12, 30};
  DrawTextW(target, wideTitle.c_str(), -1, &titleRect, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

  SelectObject(target, oldFont);
  DeleteObject(titleFont);

  SetTextColor(target, RGB(139, 147, 163));
  HFONT smallFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH, L"Segoe UI");
  oldFont = SelectObject(target, smallFont);

  char detail[256];
  if (g_app.loaded) {
    std::snprintf(detail, sizeof(detail),
                  "%zu note(s)  |  %zu track(s)  |  %llu ticks  |  ppqn %d  |  %.2f bpm  |  "
                  "loop %s  |  decoded model only",
                  g_app.layout.noteCount, g_app.layout.trackCount,
                  static_cast<unsigned long long>(g_app.layout.lastTick), g_app.seq.ppqn,
                  g_app.player ? g_app.player->effectiveBpm() : 0.0,
                  g_app.player && g_app.player->hasLoop()
                      ? (g_app.player->looping() ? "on" : "off")
                      : "none");
  } else if (!g_app.loadError.empty()) {
    std::snprintf(detail, sizeof(detail), "load failed: %s", g_app.loadError.c_str());
  } else {
    std::snprintf(detail, sizeof(detail), "%zu song(s) in %s", g_app.songs.size(),
                  g_app.folder.string().c_str());
  }
  const std::wstring wideDetail = toWide(detail);
  RECT detailRect{kSidebarWidth + 16, 30, width - 12, kHeaderHeight - 4};
  DrawTextW(target, wideDetail.c_str(), -1, &detailRect,
            DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

  // --- sidebar heading ------------------------------------------------------
  SetTextColor(target, RGB(120, 128, 145));
  RECT sideHead{16, 12, kSidebarWidth - 12, 32};
  DrawTextW(target, L"SONGS", -1, &sideHead, DT_LEFT | DT_SINGLELINE);
  SelectObject(target, oldFont);
  DeleteObject(smallFont);

  if (!g_app.loaded) return;

  // --- roll -----------------------------------------------------------------
  const int rollTop = kHeaderHeight;
  const int rollViewH = visibleRollHeight(hwnd);
  const int rollViewW = visibleRollWidth(hwnd);
  const int originX = kSidebarWidth + 12;

  // Pitch axis, drawn fixed on the left of the roll viewport.
  const int axisW = 48;
  RECT axisRect{originX, rollTop, originX + axisW, rollTop + rollViewH};
  HBRUSH axisBrush = CreateSolidBrush(RGB(24, 27, 34));
  FillRect(target, &axisRect, axisBrush);
  DeleteObject(axisBrush);

  HRGN clip = CreateRectRgn(originX, rollTop, originX + axisW + rollViewW, rollTop + rollViewH);
  SelectClipRgn(target, clip);

  HFONT tinyFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Segoe UI");
  oldFont = SelectObject(target, tinyFont);

  // Octave rows and labels.
  for (const auto& row : g_app.layout.rows) {
    if (!row.isOctave) continue;
    const int y = rollTop + row.y - g_app.layout.marginTop - g_app.scrollY;
    if (y < rollTop || y > rollTop + rollViewH) continue;
    RECT line{originX + axisW, y, originX + axisW + rollViewW, y + 1};
    HBRUSH b = CreateSolidBrush(RGB(42, 48, 64));
    FillRect(target, &line, b);
    DeleteObject(b);

    SetTextColor(target, RGB(111, 119, 136));
    char label[16];
    std::snprintf(label, sizeof(label), "C%d", row.key / 12 - 1);
    const std::wstring w = toWide(label);
    RECT lr{originX, y - 8, originX + axisW - 8, y + 8};
    DrawTextW(target, w.c_str(), -1, &lr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
  }

  // Bar grid.
  for (const auto& g : g_app.layout.grid) {
    const int x = originX + axisW + g.x - g_app.layout.marginLeft - g_app.scrollX;
    if (x < originX + axisW || x > originX + axisW + rollViewW) continue;
    RECT line{x, rollTop, x + 1, rollTop + rollViewH};
    HBRUSH b = CreateSolidBrush(RGB(30, 36, 49));
    FillRect(target, &line, b);
    DeleteObject(b);
  }

  // Notes, clipped to the viewport. Drawn through the same helpers hit testing uses.
  for (const auto& note : g_app.layout.notes) {
    const int x = noteScreenX(note.x);
    const int w = std::max(note.w, 2);
    if (x + w < kNotesLeft || x > kNotesLeft + rollViewW) continue;
    const int y = noteScreenY(note.y);
    const int h = std::max(note.h, 2);
    if (y + h < kRollTop || y > kRollTop + rollViewH) continue;
    RECT nr{x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(parseColour(akseq::view::trackColour(note.track)));
    FillRect(target, &nr, b);
    DeleteObject(b);

    // The selection, as an outline rather than a recolour, so the note's instrument colour stays
    // readable while it is selected.
    if (g_app.selectedTrack >= 0 &&
        static_cast<std::size_t>(g_app.selectedTrack) == note.track &&
        g_app.selectedEvent == note.eventIndex) {
      HBRUSH sel = CreateSolidBrush(RGB(255, 255, 255));
      RECT top{x, y, x + std::max(w, 3), y + 1};
      RECT bottom{x, y + h - 1, x + std::max(w, 3), y + h};
      RECT leftEdge{x, y, x + 1, y + h};
      RECT rightEdge{x + std::max(w, 3) - 1, y, x + std::max(w, 3), y + h};
      FillRect(target, &top, sel);
      FillRect(target, &bottom, sel);
      FillRect(target, &leftEdge, sel);
      FillRect(target, &rightEdge, sel);
      DeleteObject(sel);
    }
  }

  SelectObject(target, oldFont);
  DeleteObject(tinyFont);

  // --- playhead -------------------------------------------------------------
  // Positioned from the layout's own tick scale, so it lines up with the bar grid exactly.
  const double ticksToPixels =
      g_app.layout.lastTick > 0
          ? static_cast<double>(g_app.layout.rollWidth) / static_cast<double>(g_app.layout.lastTick)
          : 0.0;
  const int playX = kNotesLeft + static_cast<int>(g_app.playTick * ticksToPixels) - g_app.scrollX;
  if (playX >= kNotesLeft && playX <= kNotesLeft + rollViewW) {
    RECT ph{playX, kRollTop, playX + 2, kRollTop + rollViewH};
    HBRUSH b = CreateSolidBrush(RGB(255, 96, 96));
    FillRect(target, &ph, b);
    DeleteObject(b);
  }

  SelectClipRgn(target, nullptr);
  DeleteObject(clip);

  // --- transport ------------------------------------------------------------
  RECT transport{kSidebarWidth, height - kTransportHeight, width, height};
  HBRUSH tb = CreateSolidBrush(RGB(28, 32, 42));
  FillRect(target, &transport, tb);
  DeleteObject(tb);

  // ticks per output frame; ticksPerSecond is this times the sample rate, NOT its reciprocal —
  // getting that backwards made the time readout ~4.8x too fast at 120 bpm / ppqn 48.
  const double ticksPerSecond = g_app.ticksPerFrame * static_cast<double>(kSampleRate);
  const double seconds = ticksPerSecond > 0.0 ? g_app.playTick / ticksPerSecond : 0.0;
  char transportText[320];
  const std::string middle = !g_app.statusMessage.empty()
                                 ? g_app.statusMessage
                                 : ("bank: " + g_app.bankName + "   |   audio: " + g_app.audioStatus);
  std::snprintf(transportText, sizeof(transportText),
                "%s%s  tick %llu / %llu  |  %02d:%05.2f  |  %s  |  [ ] note   shift+[ ] song",
                g_app.playing ? "PLAYING  " : "paused  ", g_app.dirty ? "*edited  " : "",
                static_cast<unsigned long long>(g_app.playTick),
                static_cast<unsigned long long>(g_app.layout.lastTick),
                static_cast<int>(seconds) / 60, seconds - 60.0 * (static_cast<int>(seconds) / 60),
                middle.c_str());

  // Actual buttons, not hints: a keyboard-only path is undiscoverable and, as it turned out, hard
  // to exercise. Each rect is stored so the click handler uses exactly what was drawn.
  const int buttonH = kTransportHeight - 10;
  const int buttonTop = height - kTransportHeight + 5;
  auto drawButton = [&](int right, int w, const wchar_t* label, bool enabled, COLORREF bgOn,
                        COLORREF fgOn) -> RECT {
    RECT r{right - w, buttonTop, right, buttonTop + buttonH};
    HBRUSH brush = CreateSolidBrush(enabled ? bgOn : RGB(34, 37, 46));
    FillRect(target, &r, brush);
    DeleteObject(brush);
    SetTextColor(target, enabled ? fgOn : RGB(92, 98, 112));
    RECT text = r;
    DrawTextW(target, label, -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return r;
  };

  const int buttonGap = 6;
  int buttonRight = width - 14;
  g_app.exportRect = drawButton(buttonRight, 92, L"Export PSF", g_app.dirty, RGB(46, 96, 64),
                                RGB(220, 255, 230));
  buttonRight = g_app.exportRect.left - buttonGap;
  g_app.redoRect = drawButton(buttonRight, 62, L"Redo", g_app.undo.canRedo(), RGB(44, 48, 62),
                              RGB(205, 214, 232));
  buttonRight = g_app.redoRect.left - buttonGap;
  g_app.undoRect = drawButton(buttonRight, 62, L"Undo", g_app.undo.canUndo(), RGB(44, 48, 62),
                              RGB(205, 214, 232));

  // How much history is available, so a user can see the editor is remembering.
  if (g_app.loaded && (g_app.undo.canUndo() || g_app.undo.canRedo())) {
    SetTextColor(target, RGB(150, 158, 175));
    RECT history{g_app.undoRect.left - 190, buttonTop, g_app.undoRect.left - 10,
                 buttonTop + buttonH};
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "history %zu back / %zu fwd", g_app.undo.undoDepth(),
                  g_app.undo.redoDepth());
    DrawTextA(target, buffer, -1, &history, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
  }
  const std::wstring wideTransport = toWide(transportText);
  SetTextColor(target, g_app.playing ? RGB(140, 240, 170) : RGB(154, 163, 178));
  oldFont = SelectObject(target, GetStockObject(DEFAULT_GUI_FONT));
  RECT tr{kSidebarWidth + 14, height - kTransportHeight + 8, width - 12, height};
  DrawTextW(target, wideTransport.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
  SelectObject(target, oldFont);
}

void paintWindow(HWND hwnd) {
  PAINTSTRUCT ps{};
  HDC dc = BeginPaint(hwnd, &ps);

  RECT rc{};
  GetClientRect(hwnd, &rc);

  // Double buffer: the roll can carry thousands of rectangles.
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP bitmap = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
  HGDIOBJ oldBitmap = SelectObject(mem, bitmap);

  drawApp(hwnd, mem);

  BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);

  SelectObject(mem, oldBitmap);
  DeleteObject(bitmap);
  DeleteDC(mem);
  EndPaint(hwnd, &ps);
}

void togglePlay(HWND hwnd) {
  if (!g_app.loaded || g_app.player == nullptr) return;
  g_app.playing = !g_app.playing;
  if (g_app.playing) {
    startAudio();  // falls back to silent-but-real rendering when there is no device
    SetTimer(hwnd, kPlayTimer, kPlayTimerMs, nullptr);
  } else {
    stopAudio();
    KillTimer(hwnd, kPlayTimer);
  }
  InvalidateRect(hwnd, nullptr, FALSE);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_CREATE: {
      g_app.list = CreateWindowExW(
          0, L"LISTBOX", L"",
          WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
          12, 40, kSidebarWidth - 24, 600, hwnd, reinterpret_cast<HMENU>(1), nullptr, nullptr);
      HFONT listFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH, L"Segoe UI");
      SendMessageW(g_app.list, WM_SETFONT, reinterpret_cast<WPARAM>(listFont), TRUE);

      for (const fs::path& song : g_app.songs) {
        const std::wstring name = toWide(song.filename().string());
        SendMessageW(g_app.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
      }
      if (!g_app.songs.empty()) {
        SendMessageW(g_app.list, LB_SETCURSEL, 0, 0);
        loadSong(0);
      }
      // The list box is the only focusable child, so Windows gives it focus — which means the
      // transport shortcuts (space, arrows, home, PgUp/PgDn) went to the list and never reached the
      // window procedure. That read as "the shortcuts are broken". Focus belongs on the main window;
      // the list is driven by the mouse, and selection is handled in WM_COMMAND.
      SetFocus(hwnd);
      return 0;
    }

    case WM_SIZE: {
      if (g_app.list != nullptr) {
        MoveWindow(g_app.list, 12, 40, kSidebarWidth - 24,
                   std::max<int>(static_cast<int>(HIWORD(lParam)) - 52, 60), TRUE);
      }
      clampScroll(hwnd);
      return 0;
    }

    case WM_COMMAND: {
      if (LOWORD(wParam) == 1 && HIWORD(wParam) == LBN_SELCHANGE) {
        const int sel = static_cast<int>(SendMessageW(g_app.list, LB_GETCURSEL, 0, 0));
        loadSong(sel);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      // Clicking the list gives it focus; hand it back so the transport shortcuts keep working.
      SetFocus(hwnd);
      return 0;
    }

    case WM_TIMER: {
      if (wParam == kPlayTimer && g_app.playing && g_app.player != nullptr) {
        if (!g_app.audioRunning) {
          // No device: advance the real Player so the playhead follows the actual render instead of
          // an independent clock that would drift away from it. 16 ms of audio at 44.1 kHz.
          const std::size_t frames = kSampleRate / 60;
          if (g_app.scratch.size() < frames * 2) g_app.scratch.assign(frames * 2, 0);
          g_app.player->render(g_app.scratch.data(), frames);
        }
        if (g_app.player->finished()) g_app.player->rewind();
        g_app.playTick = static_cast<double>(g_app.player->positionFrames()) * g_app.ticksPerFrame;
        const double rel = g_app.playTick;
        if (rel < g_app.scrollX || rel > g_app.scrollX + visibleRollWidth(hwnd) - 40) {
          g_app.scrollX = static_cast<int>(rel) - visibleRollWidth(hwnd) / 3;
          clampScroll(hwnd);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }

    case WM_LBUTTONDOWN: {
      const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
      const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
      auto hit = [&](const RECT& r) {
        return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
      };
      if (hit(g_app.exportRect)) {
        exportEdited();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.undoRect)) {
        undoEdit();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (hit(g_app.redoRect)) {
        redoEdit();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (x >= kNotesLeft && y >= kRollTop && g_app.loaded) {
        pickNote(x, y);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      SetFocus(hwnd);
      return 0;
    }

    case WM_MOUSEWHEEL: {
      const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
      const int steps = delta / WHEEL_DELTA;
      if ((GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0) {
        g_app.scrollX -= steps * 90;
      } else {
        g_app.scrollY -= steps * 48;
      }
      clampScroll(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }

    case WM_KEYDOWN: {
      switch (wParam) {
        case 'L':  // toggle song looping - a per-song property, and a user choice
          if (g_app.player) {
            if (!g_app.player->hasLoop()) {
              showStatus("this song has no counted loop");
            } else {
              g_app.player->setLooping(!g_app.player->looping());
              showStatus(g_app.player->looping() ? "looping on" : "looping off");
            }
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case VK_SPACE: togglePlay(hwnd); return 0;
        case VK_OEM_4:  // [
          transposeSelection(-1, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_OEM_6:  // ]
          transposeSelection(+1, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case 'Z':
          if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) {
              redoEdit();
            } else {
              undoEdit();
            }
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case 'Y':
          if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            redoEdit();
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case 'S':
          if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            exportEdited();
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case VK_HOME:
          g_app.playTick = 0.0;
          g_app.scrollX = 0;
          InvalidateRect(hwnd, nullptr, FALSE);
          return 0;
        case VK_LEFT: g_app.scrollX -= 60; break;
        case VK_RIGHT: g_app.scrollX += 60; break;
        case VK_UP: g_app.scrollY -= 40; break;
        case VK_DOWN: g_app.scrollY += 40; break;
        case VK_PRIOR:
          if (g_app.current > 0) {
            SendMessageW(g_app.list, LB_SETCURSEL, g_app.current - 1, 0);
            loadSong(g_app.current - 1);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        case VK_NEXT:
          if (g_app.current + 1 < static_cast<int>(g_app.songs.size())) {
            SendMessageW(g_app.list, LB_SETCURSEL, g_app.current + 1, 0);
            loadSong(g_app.current + 1);
            InvalidateRect(hwnd, nullptr, FALSE);
          }
          return 0;
        default: return 0;
      }
      clampScroll(hwnd);
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;  // we paint every pixel ourselves

    case WM_PAINT:
      paintWindow(hwnd);
      return 0;

    case WM_DESTROY:
      KillTimer(hwnd, kPlayTimer);
      PostQuitMessage(0);
      return 0;

    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int) {
  // An optional folder argument, so the app can be pointed at any PSF collection — and so an edit
  // can be tested against a copy rather than the user's own files. A MiniPSF's export lands beside
  // its source (its `_lib` must be adjacent), so this also keeps test exports out of the fixtures.
  g_app.folder = fs::path(L"FF7PSF");
  if (commandLine != nullptr && commandLine[0] != L'\0') {
    std::wstring text(commandLine);
    const std::size_t first = text.find_first_not_of(L" \t\"");
    if (first != std::wstring::npos) {
      std::size_t last = text.find_last_not_of(L" \t\"");
      g_app.folder = fs::path(text.substr(first, last - first + 1));
    }
  }
  std::error_code ec;
  if (!fs::is_directory(g_app.folder, ec)) {
    // Fall back to a folder beside the executable, so the app is usable from any working dir.
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    g_app.folder = fs::path(exePath).parent_path() / L"FF7PSF";
  }
  scanSongs();

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = windowProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = nullptr;
  wc.lpszClassName = L"AkaoSequencerWindow";
  if (RegisterClassExW(&wc) == 0) return 1;

  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Akao Sequencer", WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, 1440, 900, nullptr, nullptr, instance,
                              nullptr);
  if (hwnd == nullptr) return 1;

  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}
