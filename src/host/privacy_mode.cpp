#include "privacy_mode.h"

#include <vector>

#include "../common/util.h"

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace td {

namespace {
std::wstring g_message;

LRESULT CALLBACK OverlayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      RECT r;
      GetClientRect(h, &r);
      FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(90, 90, 90));
      HFONT f = CreateFontW(-28, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                            L"Segoe UI");
      HGDIOBJ old = SelectObject(dc, f);
      DrawTextW(dc, g_message.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      SelectObject(dc, old);
      DeleteObject(f);
      EndPaint(h, &ps);
      return 0;
    }
    case WM_TIMER:
      // Stay above other topmost windows (start menu, toasts, etc).
      SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && !(((KBDLLHOOKSTRUCT*)lp)->flags & LLKHF_INJECTED)) return 1;
  return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && !(((MSLLHOOKSTRUCT*)lp)->flags & LLMHF_INJECTED)) return 1;
  return CallNextHookEx(nullptr, code, wp, lp);
}

BOOL CALLBACK CollectMonitor(HMONITOR, HDC, LPRECT r, LPARAM lp) {
  ((std::vector<RECT>*)lp)->push_back(*r);
  return TRUE;
}
}  // namespace

bool PrivacyMode::Enable(bool blockLocalInput, const std::wstring& message) {
  if (active_) return true;
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ok_ = false;
  th_ = std::thread([this, blockLocalInput, message, ready] { Run(blockLocalInput, message, ready); });
  WaitForSingleObject(ready, 5000);
  CloseHandle(ready);
  if (!ok_) {
    Disable();
    return false;
  }
  active_ = true;
  return true;
}

void PrivacyMode::Disable() {
  if (tid_) PostThreadMessageW(tid_, WM_QUIT, 0, 0);
  if (th_.joinable()) th_.join();
  tid_ = 0;
  active_ = false;
}

void PrivacyMode::Run(bool blockInput, std::wstring message, HANDLE ready) {
  // Create the message queue before anyone can post WM_QUIT to us.
  MSG msg;
  PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  tid_ = GetCurrentThreadId();
  g_message = message;

  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSW wc{};
  wc.lpfnWndProc = OverlayProc;
  wc.hInstance = inst;
  wc.lpszClassName = L"LuniRemoteDeskPrivacy";
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  RegisterClassW(&wc);

  std::vector<RECT> monitors;
  EnumDisplayMonitors(nullptr, nullptr, CollectMonitor, (LPARAM)&monitors);
  std::vector<HWND> windows;
  bool ok = !monitors.empty();
  for (const RECT& r : monitors) {
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED |
                                 WS_EX_TRANSPARENT,
                             wc.lpszClassName, L"LuniRemoteDesk Privacy", WS_POPUP, r.left, r.top,
                             r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!h) { ok = false; break; }
    SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
    // Critical: if exclusion fails the stream would show the black overlay.
    if (!SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE)) {
      Log("privacy: SetWindowDisplayAffinity failed (needs Windows 10 2004 or newer)");
      DestroyWindow(h);
      ok = false;
      break;
    }
    ShowWindow(h, SW_SHOWNOACTIVATE);
    SetTimer(h, 1, 500, nullptr);
    windows.push_back(h);
  }

  HHOOK kb = nullptr, ms = nullptr;
  if (ok && blockInput) {
    kb = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, inst, 0);
    ms = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, inst, 0);
    if (!kb || !ms) Log("privacy: could not install input hooks; local input stays active");
  }
  if (ok) Log("privacy: on (%zu monitor%s blacked out)", windows.size(), windows.size() == 1 ? "" : "s");
  ok_ = ok;
  SetEvent(ready);

  if (ok) {
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (kb) UnhookWindowsHookEx(kb);
  if (ms) UnhookWindowsHookEx(ms);
  for (HWND h : windows) DestroyWindow(h);
  UnregisterClassW(wc.lpszClassName, inst);
  if (ok) Log("privacy: off");
}

}  // namespace td
