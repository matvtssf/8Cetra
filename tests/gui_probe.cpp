// Screenshot and responsiveness probe for a RUNNING Cetra window.
//
// It draws nothing and owns nothing: it finds the window by class name, clicks the sidebar tabs, asks
// Windows whether the window still answers (`SendMessageTimeout` with SMTO_ABORTIFHUNG - which is exactly
// the property the user's freeze report is about), and writes one BMP per tab.
//
// Not registered with CTest. Diagnostic only.

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

constexpr int kSidebarWidth = 268;
constexpr int kSidebarTabHeight = 26;
const wchar_t* kClassName = L"AkaoSequencerWindow";

long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

HWND FindAppWindow() {
  for (int attempt = 0; attempt < 40; ++attempt) {
    HWND found = FindWindowW(kClassName, nullptr);
    if (found != nullptr) return found;
    Sleep(250);
  }
  return nullptr;
}

void ClickClient(HWND hwnd, int x, int y) {
  const LPARAM lp = static_cast<LPARAM>((y << 16) | (x & 0xFFFF));
  PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp);
  Sleep(70);
  PostMessageW(hwnd, WM_LBUTTONUP, 0, lp);
  Sleep(350);
}

void MiddleClickClient(HWND hwnd, int x, int y) {
  const LPARAM lp = static_cast<LPARAM>((y << 16) | (x & 0xFFFF));
  PostMessageW(hwnd, WM_MBUTTONDOWN, MK_MBUTTON, lp);
  Sleep(70);
  PostMessageW(hwnd, WM_MBUTTONUP, 0, lp);
  Sleep(350);
}

bool Responding(HWND hwnd, unsigned timeoutMs, long long* elapsedMs) {
  DWORD_PTR result = 0;
  const long long t0 = NowMs();
  const LRESULT ok = SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                         timeoutMs, &result);
  *elapsedMs = NowMs() - t0;
  return ok != 0;
}

bool SaveClientBmp(HWND hwnd, const wchar_t* path) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  const int w = rc.right;
  const int h = rc.bottom;
  if (w <= 0 || h <= 0) return false;
  HDC screen = GetDC(hwnd);
  HDC mem = CreateCompatibleDC(screen);
  HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
  HGDIOBJ old = SelectObject(mem, bmp);
  PrintWindow(hwnd, mem, PW_CLIENTONLY);
  SelectObject(mem, old);
  ReleaseDC(hwnd, screen);

  BITMAPINFOHEADER bi{};
  bi.biSize = sizeof(bi);
  bi.biWidth = w;
  bi.biHeight = -h;  // top-down
  bi.biPlanes = 1;
  bi.biBitCount = 24;
  bi.biCompression = BI_RGB;
  const int stride = ((w * 3 + 3) / 4) * 4;
  const DWORD imageSize = static_cast<DWORD>(stride) * static_cast<DWORD>(h);
  BITMAPFILEHEADER fh{};
  fh.bfType = 0x4D42;
  fh.bfOffBits = sizeof(fh) + sizeof(bi);
  fh.bfSize = fh.bfOffBits + imageSize;
  std::vector<unsigned char> pixels(imageSize);
  GetDIBits(mem, bmp, 0, static_cast<UINT>(h), pixels.data(),
            reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS);
  FILE* f = nullptr;
  if (_wfopen_s(&f, path, L"wb") != 0 || f == nullptr) {
    DeleteObject(bmp);
    DeleteDC(mem);
    return false;
  }
  std::fwrite(&fh, sizeof(fh), 1, f);
  std::fwrite(&bi, sizeof(bi), 1, f);
  std::fwrite(pixels.data(), imageSize, 1, f);
  std::fclose(f);
  DeleteObject(bmp);
  DeleteDC(mem);
  return true;
}

int TabY(int index) { return 8 + index * kSidebarTabHeight + kSidebarTabHeight / 2; }

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) {
    std::printf("usage: gui_probe <out-prefix> [more scripted clicks: x,y ...]\n");
    return 2;
  }
  const std::wstring prefix = argv[1];
  HWND hwnd = FindAppWindow();
  if (hwnd == nullptr) {
    std::printf("window not found\n");
    return 1;
  }
  RECT rc{};
  GetClientRect(hwnd, &rc);
  std::printf("window %p client %ldx%ld\n", reinterpret_cast<void*>(hwnd), rc.right, rc.bottom);

  const auto shot = [&](const wchar_t* suffix) {
    wchar_t path[512]{};
    swprintf_s(path, L"%ls_%ls.bmp", prefix.c_str(), suffix);
    const bool ok = SaveClientBmp(hwnd, path);
    long long ms = 0;
    const bool alive = Responding(hwnd, 3000, &ms);
    std::printf("  %-14ls shot=%d responding=%d (%lld ms)\n", suffix, ok ? 1 : 0, alive ? 1 : 0, ms);
  };

  // Tab 0 SONGS, 1 INSTRUMENTS, 2 SEQUENCER, 3 MML, 4 SAMPLES.
  for (const int tab : {0, 1, 4, 3, 2}) {
    ClickClient(hwnd, 130, TabY(tab));
    wchar_t name[32]{};
    swprintf_s(name, L"tab%d", tab);
    shot(name);
  }

  // The driver drop-down on the Song tab: open it, photograph it, close it.
  ClickClient(hwnd, 130, TabY(0));
  ClickClient(hwnd, kSidebarWidth + 120, 200);  // roughly the Driver Mode value button
  shot(L"song_dropdown");

  // The MML tab's Edit button, and the pane it turns red. The button is at the pane's top right.
  ClickClient(hwnd, 130, TabY(3));
  ClickClient(hwnd, static_cast<int>(rc.right) - 24 - 50, 34 + 24 + 12);
  shot(L"mml_edit");

  // A middle click on the first `#track` header, which should solo track 1.
  MiddleClickClient(hwnd, kSidebarWidth + 40, 34 + 24 + 50);
  shot(L"mml_solo");

  for (int i = 2; i < argc; ++i) {
    int x = 0;
    int y = 0;
    if (swscanf_s(argv[i], L"%d,%d", &x, &y) == 2) {
      ClickClient(hwnd, x, y);
      shot(L"extra");
    }
  }
  return 0;
}
