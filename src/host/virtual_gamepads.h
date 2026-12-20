// Virtual Xbox 360 controllers on the host via the ViGEmBus driver, so games
// see the guest's gamepads as real XInput devices (rumble included).
#pragma once
#include <cstdint>
#include <functional>
#include <mutex>

namespace td {

struct PadState {
  uint16_t buttons = 0;
  uint8_t lt = 0, rt = 0;
  int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

class VirtualGamepads {
 public:
  using RumbleFn = std::function<void(int index, uint8_t large, uint8_t small)>;
  static constexpr int kMaxPads = 4;

  ~VirtualGamepads() { Shutdown(); }
  static bool DriverInstalled();
  void SetRumbleCallback(RumbleFn fn) { rumble_ = std::move(fn); }
  // Creates the pad on first use. Returns false if ViGEmBus isn't installed.
  bool Update(int index, const PadState& s, bool axes, bool triggers);
  void Remove(int index);
  void Shutdown();

 private:
  bool Connect();
  static void __stdcall OnNotify(void* client, void* target, uint8_t large, uint8_t small, uint8_t led,
                                 void* user);
  std::mutex mu_;
  void* client_ = nullptr;
  void* pads_[kMaxPads] = {};
  PadState state_[kMaxPads];
  struct Ctx { VirtualGamepads* self; int index; } ctx_[kMaxPads];
  bool tried_ = false, ok_ = false;
  RumbleFn rumble_;
};

}  // namespace td
