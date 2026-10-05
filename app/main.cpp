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
  double ticksPerFrame = 0.0;
  bool audioRunning = false;
  std::string audioStatus = "silent (no device backend)";
  std::string bankName = "preview";
  std::vector<std::int16_t> scratch;
#ifdef AKSEQ_HAS_AUDIO
  std::unique_ptr<akseq::audio::AudioOutput> output;
#endif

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
  // Use the real FF7 sample bank when one is present in the psflib. Falling back to the synthetic
  // preview bank is not a failure: the timing is identical either way, and only the samples differ.
  if (auto bank = akseq::play::AkaoBank::find(program.value.image)) {
    playOptions.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*bank));
  }
  g_app.player = std::make_unique<akseq::play::Player>(g_app.seq, playOptions);
  g_app.bankName = g_app.player->bankName();
  const double ppqn = g_app.seq.ppqn > 0 ? static_cast<double>(g_app.seq.ppqn) : 48.0;
  g_app.ticksPerFrame =
      (g_app.player->effectiveBpm() * ppqn / 60.0) / static_cast<double>(kSampleRate);
  g_app.scratch.assign(4096, 0);

  g_app.current = index;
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
                  "%zu note(s)  |  %zu track(s)  |  %llu ticks  |  ppqn %d  |  decoded model only",
                  g_app.layout.noteCount, g_app.layout.trackCount,
                  static_cast<unsigned long long>(g_app.layout.lastTick), g_app.seq.ppqn);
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

  // Notes, clipped to the viewport.
  const int notesLeft = originX + axisW;
  for (const auto& note : g_app.layout.notes) {
    const int x = notesLeft + note.x - g_app.layout.marginLeft - g_app.scrollX;
    if (x + note.w < notesLeft || x > notesLeft + rollViewW) continue;
    const int y = rollTop + note.y - g_app.layout.marginTop - g_app.scrollY;
    if (y + note.h < rollTop || y > rollTop + rollViewH) continue;
    RECT nr{x, y, x + note.w, y + note.h};
    HBRUSH b = CreateSolidBrush(parseColour(akseq::view::trackColour(note.track)));
    FillRect(target, &nr, b);
    DeleteObject(b);
  }

  SelectObject(target, oldFont);
  DeleteObject(tinyFont);

  // --- playhead -------------------------------------------------------------
  // Positioned from the layout's own tick scale, so it lines up with the bar grid exactly.
  const double ticksToPixels =
      g_app.layout.lastTick > 0
          ? static_cast<double>(g_app.layout.rollWidth) / static_cast<double>(g_app.layout.lastTick)
          : 0.0;
  const int playX = notesLeft + static_cast<int>(g_app.playTick * ticksToPixels) - g_app.scrollX;
  if (playX >= notesLeft && playX <= notesLeft + rollViewW) {
    RECT ph{playX, rollTop, playX + 2, rollTop + rollViewH};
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
  char transportText[288];
  std::snprintf(transportText, sizeof(transportText),
                "%s   tick %llu / %llu   |   %02d:%05.2f   |   bank: %s   |   audio: %s   |   "
                "space: play/pause   wheel: scroll   home: rewind",
                g_app.playing ? "PLAYING" : "paused",
                static_cast<unsigned long long>(g_app.playTick),
                static_cast<unsigned long long>(g_app.layout.lastTick),
                static_cast<int>(seconds) / 60, seconds - 60.0 * (static_cast<int>(seconds) / 60),
                g_app.bankName.c_str(), g_app.audioStatus.c_str());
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
        case VK_SPACE: togglePlay(hwnd); return 0;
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

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
  g_app.folder = fs::path(L"FF7PSF");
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
