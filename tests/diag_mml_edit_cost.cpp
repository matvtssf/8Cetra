// Diagnostic: what does the MML pane's own EDIT control cost when it is filled?
//
// The hypothesis under test is that `enterMmlEdit`'s SetWindowTextW on a WS_HSCROLL|ES_MULTILINE EDIT
// with a 14-250 KB document is slow enough to look like a freeze. A measurement, not a guess.
//
// Not registered with CTest.

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <string>

namespace {
long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}  // namespace

int main() {
  const wchar_t* cls = L"MmlEditCostProbe";
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = cls;
  RegisterClassExW(&wc);
  HWND parent = CreateWindowExW(0, cls, L"probe", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600, nullptr,
                                nullptr, wc.hInstance, nullptr);

  HWND edit = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"",
      WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
          ES_AUTOHSCROLL | ES_WANTRETURN | ES_NOHIDESEL,
      0, 0, 780, 560, parent, nullptr, wc.hInstance, nullptr);
  HFONT mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH,
                           L"Consolas");
  SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(mono), TRUE);
  SendMessageW(edit, EM_SETLIMITTEXT, 0, 0);

  for (const int lines : {64, 256, 1024, 4096, 16384}) {
    std::string text = "#MML 1\n#track 1\n";
    for (int i = 0; i < lines; ++i) {
      text += "c4 d4 e8 f8 g4 a4 b4 ^4 r4 $A2 48 $EC 12 00 v100 %x64 p64 @0x2A\n";
    }
    std::wstring wide(text.begin(), text.end());
    const long long t0 = NowMs();
    SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(wide.c_str()));
    const long long t1 = NowMs();
    // A repaint after the text is in, which is what the user sees.
    RedrawWindow(edit, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    const long long t2 = NowMs();
    std::printf("lines %6d  bytes %8zu  SetWindowText %5lld ms  repaint %5lld ms\n", lines,
                text.size(), t1 - t0, t2 - t1);
  }

  DestroyWindow(parent);
  return 0;
}
