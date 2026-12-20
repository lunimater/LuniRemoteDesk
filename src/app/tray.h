// Notification-area ("system tray") icon. Lets the app keep running with no
// window and no taskbar button: Windows shows the icon next to the clock, or
// under the "hidden icons" arrow.
#pragma once
#include <windows.h>
#include <shellapi.h>

#include <string>

namespace td {

class TrayIcon {
 public:
  enum class Action { None, Open, Quit };
  ~TrayIcon() { Destroy(); }
  bool Create();  // call on the thread that pumps window messages
  void Destroy();
  void SetTip(const std::wstring& tip);
  // A small notification bubble from the icon.
  void Notify(const std::wstring& title, const std::wstring& text);
  // What the user chose on the icon since the last call.
  Action Take();
  // Asks an already-running copy to show its window. False if none is running.
  static bool AskRunningCopyToOpen();
  static bool AskRunningCopyToQuit();  // waits up to 8 s for it to close

 private:
  static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
  void Add();
  HWND wnd_ = nullptr;
  NOTIFYICONDATAW nid_{};
  Action pending_ = Action::None;
  std::wstring tip_ = L"LuniRemoteDesk";
  bool added_ = false;
};

}  // namespace td
