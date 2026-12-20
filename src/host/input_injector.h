#pragma once
#include <windows.h>

#include <atomic>
#include <set>

#include "../common/protocol.h"

namespace td {

// Replays guest input with SendInput. Absolute mouse positions are mapped
// onto the captured monitor's rectangle within the virtual desktop.
class InputInjector {
 public:
  void SetTargetRect(const RECT& r) { rect_ = r; }
  void Apply(const InputEvent& e);
  void ReleaseAll();
  // Where the guest's pointer was last placed (screen pixels), if that was
  // between 10 and 250 ms ago. Used to tell a pinned cursor from a free one.
  bool RecentAbsolute(int& x, int& y) const {
    const ULONGLONG age = GetTickCount64() - lastAbsMs_;
    if (age < 10 || age > 250) return false;
    x = lastAbsX_;
    y = lastAbsY_;
    return true;
  }

 private:
  void Send(INPUT& in);
  RECT rect_{0, 0, 1920, 1080};
  std::set<uint32_t> keysDown_;
  std::set<uint8_t> buttonsDown_;
  std::atomic<int> lastAbsX_{0}, lastAbsY_{0};
  std::atomic<ULONGLONG> lastAbsMs_{0};
  bool havePrevAbs_ = false;  // previous absolute position is valid for computing a delta
  long long prevAbsX_ = 0, prevAbsY_ = 0;
};

}  // namespace td
