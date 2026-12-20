// Privacy mode without a virtual display driver.
//
// Each physical monitor gets a black, topmost, click-through window that is
// marked WDA_EXCLUDEFROMCAPTURE: people at the PC see black, while Desktop
// Duplication (and therefore the stream) sees the real desktop underneath.
// Low-level keyboard/mouse hooks drop physical input but let our injected
// (guest) input through. Ctrl+Alt+Del cannot be blocked by design, which
// gives someone at the PC a way back in.
#pragma once
#include <windows.h>

#include <atomic>
#include <string>
#include <thread>

namespace td {

class PrivacyMode {
 public:
  ~PrivacyMode() { Disable(); }
  // Returns false if Windows doesn't support capture exclusion (< Win10 2004).
  bool Enable(bool blockLocalInput, const std::wstring& message);
  void Disable();
  bool Active() const { return active_; }

 private:
  void Run(bool blockInput, std::wstring message, HANDLE ready);
  std::thread th_;
  std::atomic<DWORD> tid_{0};
  std::atomic<bool> active_{false};
  std::atomic<bool> ok_{false};
};

}  // namespace td
