// Host display changes for a session:
//  * Match resolution: switch the streamed display to the client's screen
//    size and refresh rate, and put it back when the guest leaves.
//  * Virtual display: if an indirect display driver is installed (the free
//    "Virtual Display Driver", for example), make its monitor the only
//    active one for the session. A PC with no monitor (or with the monitor
//    off) can then stream at any resolution, and the real monitors are
//    genuinely off, which is the cleanest privacy mode.
// Both are undone on disconnect, and a marker file lets the next start undo
// them if the host process died in between.
#pragma once
#include <windows.h>

#include <string>
#include <vector>

namespace td {

class DisplayModeSwitch {
 public:
  // device: GDI name such as \\.\DISPLAY1. True if the mode was changed.
  bool Apply(const std::wstring& device, int width, int height, int hz);
  void Restore();
  bool Active() const { return active_; }

 private:
  std::wstring device_;
  bool active_ = false;
};

// Name of the installed virtual display adapter, or empty.
std::string VirtualDisplayAdapterName();

class VirtualDisplaySession {
 public:
  void SetMarkerPath(const std::string& p) { marker_ = p; }
  // Undo a switch left behind by a crashed host.
  void RecoverIfNeeded();
  // Makes the virtual monitor the only active display. On success `device`
  // is its GDI name (\\.\DISPLAYn).
  bool Activate(std::wstring* device, std::string* error);
  void Restore();
  bool Active() const { return active_; }

 private:
  std::string marker_;
  bool active_ = false;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths_;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes_;
};

}  // namespace td
