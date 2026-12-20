#pragma once
#include <windows.h>

#include <mutex>
#include <string>
#include <vector>

#include "../common/protocol.h"

namespace td {

// "Allowed apps": when switched on, a guest's keyboard and mouse only work in the programs the
// host listed. Everything else on the PC can be seen but not touched.
//  - keys and typed text go through while one of the listed programs is the window in front;
//  - clicks and the wheel go through when the pointer is over a window of a listed program
//    (so a guest who lost focus can click back into the game, but can't click anything else);
//  - moving the pointer and releasing keys/buttons always work, so nothing gets stuck.
class AppFilter {
 public:
  // `list` is exe names separated by '|', e.g. "notepad.exe|eldenring.exe".
  void Configure(bool on, const std::string& list);
  bool On() const { return on_; }
  bool Allows(const InputEvent& e);

 private:
  bool Listed(HWND w);
  bool on_ = false;
  std::vector<std::wstring> names_;
  HWND lastWnd_ = nullptr;
  ULONGLONG lastMs_ = 0;
  bool lastOk_ = false;
};

// File name of the program that owns a window ("chrome.exe"), lower case; empty if unknown.
std::wstring ExeOfWindow(HWND w);
// Programs that have a normal window open right now, for the "add" list in the settings.
std::vector<std::string> AppsWithWindows();

}  // namespace td
