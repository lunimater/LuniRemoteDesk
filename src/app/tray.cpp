#include "tray.h"

#include <cwchar>

namespace td {

namespace {
const wchar_t* kClass = L"LuniRemoteDeskTray";
constexpr UINT kTrayMsg = WM_APP + 1;  // mouse activity on the icon
constexpr UINT kOpenMsg = WM_APP + 2;  // a second copy was started: show the window
constexpr UINT kQuitMsg = WM_APP + 3;  // the installer or uninstaller needs this copy to close
constexpr UINT kCmdOpen = 1, kCmdQuit = 2;
UINT g_taskbarCreated = 0;
}  // namespace

bool TrayIcon::AskRunningCopyToQuit() {
  HWND w = FindWindowW(kClass, nullptr);
  if (!w) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid == GetCurrentProcessId()) return false;
  HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
  PostMessageW(w, kQuitMsg, 0, 0);
  if (p) {
    WaitForSingleObject(p, 8000);
    CloseHandle(p);
  }
  return true;
}

bool TrayIcon::AskRunningCopyToOpen() {
  HWND w = FindWindowW(kClass, nullptr);
  if (!w) return false;
  // Let the other copy take the foreground when it shows its window.
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  AllowSetForegroundWindow(pid);
  return PostMessageW(w, kOpenMsg, 0, 0) != 0;
}

LRESULT CALLBACK TrayIcon::WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = (TrayIcon*)GetWindowLongPtrW(h, GWLP_USERDATA);
  if (self) {
    if (msg == kOpenMsg) {
      self->pending_ = Action::Open;
      return 0;
    }
    if (msg == kQuitMsg) {
      self->pending_ = Action::Quit;
      return 0;
    }
    if (msg == kTrayMsg) {
      switch (LOWORD(lp)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case NIN_BALLOONUSERCLICK:
          self->pending_ = Action::Open;
          break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU: {
          HMENU menu = CreatePopupMenu();
          AppendMenuW(menu, MF_STRING, kCmdOpen, L"Open LuniRemoteDesk");
          AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
          AppendMenuW(menu, MF_STRING, kCmdQuit, L"Quit");
          SetMenuDefaultItem(menu, kCmdOpen, FALSE);
          POINT pt;
          GetCursorPos(&pt);
          SetForegroundWindow(h);  // otherwise the menu won't close when clicking elsewhere
          const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, h,
                                          nullptr);
          DestroyMenu(menu);
          PostMessageW(h, WM_NULL, 0, 0);
          if (cmd == kCmdOpen) self->pending_ = Action::Open;
          if (cmd == kCmdQuit) self->pending_ = Action::Quit;
          break;
        }
      }
      return 0;
    }
    if (g_taskbarCreated && msg == g_taskbarCreated) {  // Explorer restarted: put the icon back
      self->added_ = false;
      self->Add();
      return 0;
    }
  }
  return DefWindowProcW(h, msg, wp, lp);
}

void TrayIcon::Add() {
  if (!wnd_) return;
  nid_ = NOTIFYICONDATAW{};
  nid_.cbSize = sizeof(nid_);
  nid_.hWnd = wnd_;
  nid_.uID = 1;
  nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  nid_.uCallbackMessage = kTrayMsg;
  nid_.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
  if (!nid_.hIcon) nid_.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
  wcsncpy(nid_.szTip, tip_.c_str(), ARRAYSIZE(nid_.szTip) - 1);
  added_ = Shell_NotifyIconW(NIM_ADD, &nid_) != 0;
  if (added_) {
    nid_.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid_);
  }
}

bool TrayIcon::Create() {
  if (wnd_) return added_;
  g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  WNDCLASSW wc{};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = kClass;
  RegisterClassW(&wc);
  // A real (never shown) top-level window: message-only windows don't get "TaskbarCreated".
  wnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"LuniRemoteDesk tray", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                         wc.hInstance, nullptr);
  if (!wnd_) return false;
  SetWindowLongPtrW(wnd_, GWLP_USERDATA, (LONG_PTR)this);
  // This app runs elevated; let the (non-elevated) taskbar and a second copy reach us.
  ChangeWindowMessageFilterEx(wnd_, kOpenMsg, MSGFLT_ALLOW, nullptr);
  if (g_taskbarCreated) ChangeWindowMessageFilterEx(wnd_, g_taskbarCreated, MSGFLT_ALLOW, nullptr);
  Add();
  return added_;
}

void TrayIcon::Destroy() {
  if (added_) Shell_NotifyIconW(NIM_DELETE, &nid_);
  added_ = false;
  if (wnd_) DestroyWindow(wnd_);
  wnd_ = nullptr;
}

void TrayIcon::SetTip(const std::wstring& tip) {
  if (tip == tip_) return;
  tip_ = tip;
  if (!added_) return;
  nid_.uFlags = NIF_TIP;
  wcsncpy(nid_.szTip, tip_.c_str(), ARRAYSIZE(nid_.szTip) - 1);
  nid_.szTip[ARRAYSIZE(nid_.szTip) - 1] = 0;
  Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayIcon::Notify(const std::wstring& title, const std::wstring& text) {
  if (!added_) return;
  nid_.uFlags = NIF_INFO;
  wcsncpy(nid_.szInfoTitle, title.c_str(), ARRAYSIZE(nid_.szInfoTitle) - 1);
  nid_.szInfoTitle[ARRAYSIZE(nid_.szInfoTitle) - 1] = 0;
  wcsncpy(nid_.szInfo, text.c_str(), ARRAYSIZE(nid_.szInfo) - 1);
  nid_.szInfo[ARRAYSIZE(nid_.szInfo) - 1] = 0;
  nid_.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
  Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

TrayIcon::Action TrayIcon::Take() {
  const Action a = pending_;
  pending_ = Action::None;
  return a;
}

}  // namespace td
