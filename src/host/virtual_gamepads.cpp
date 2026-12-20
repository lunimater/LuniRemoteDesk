#include "virtual_gamepads.h"

#include <windows.h>
#include <ViGEm/Client.h>

#include "../common/util.h"

namespace td {

bool VirtualGamepads::DriverInstalled() {
  PVIGEM_CLIENT c = vigem_alloc();
  if (!c) return false;
  bool ok = VIGEM_SUCCESS(vigem_connect(c));
  if (ok) vigem_disconnect(c);
  vigem_free(c);
  return ok;
}

bool VirtualGamepads::Connect() {
  if (tried_) return ok_;
  tried_ = true;
  PVIGEM_CLIENT c = vigem_alloc();
  if (c && VIGEM_SUCCESS(vigem_connect(c))) {
    client_ = c;
    ok_ = true;
    Log("gamepads: ViGEmBus connected");
  } else {
    if (c) vigem_free(c);
    Log("gamepads: ViGEmBus driver not installed; guest controllers are ignored");
  }
  return ok_;
}

void __stdcall VirtualGamepads::OnNotify(void*, void*, uint8_t large, uint8_t small, uint8_t, void* user) {
  auto* ctx = (Ctx*)user;
  if (ctx && ctx->self->rumble_) ctx->self->rumble_(ctx->index, large, small);
}

bool VirtualGamepads::Update(int index, const PadState& s, bool axes, bool triggers) {
  if (index < 0 || index >= kMaxPads) return true;
  std::lock_guard<std::mutex> lk(mu_);
  if (!Connect()) return false;
  auto client = (PVIGEM_CLIENT)client_;
  if (!pads_[index]) {
    PVIGEM_TARGET t = vigem_target_x360_alloc();
    if (!VIGEM_SUCCESS(vigem_target_add(client, t))) {
      vigem_target_free(t);
      Log("gamepads: could not add virtual controller %d", index + 1);
      return true;
    }
    ctx_[index] = {this, index};
    vigem_target_x360_register_notification(client, t, (PFN_VIGEM_X360_NOTIFICATION)&VirtualGamepads::OnNotify,
                                            &ctx_[index]);
    pads_[index] = t;
    state_[index] = PadState{};
    Log("gamepads: virtual Xbox 360 controller %d connected", index + 1);
  }
  PadState& st = state_[index];
  if (axes) {
    st.buttons = s.buttons;
    st.lx = s.lx;
    st.ly = s.ly;
    st.rx = s.rx;
    st.ry = s.ry;
  }
  if (triggers) {
    st.lt = s.lt;
    st.rt = s.rt;
  }
  XUSB_REPORT r{};
  r.wButtons = st.buttons;
  r.bLeftTrigger = st.lt;
  r.bRightTrigger = st.rt;
  r.sThumbLX = st.lx;
  r.sThumbLY = st.ly;
  r.sThumbRX = st.rx;
  r.sThumbRY = st.ry;
  vigem_target_x360_update(client, (PVIGEM_TARGET)pads_[index], r);
  return true;
}

void VirtualGamepads::Remove(int index) {
  if (index < 0 || index >= kMaxPads) return;
  std::lock_guard<std::mutex> lk(mu_);
  if (!pads_[index]) return;
  auto t = (PVIGEM_TARGET)pads_[index];
  vigem_target_x360_unregister_notification(t);
  vigem_target_remove((PVIGEM_CLIENT)client_, t);
  vigem_target_free(t);
  pads_[index] = nullptr;
  Log("gamepads: virtual controller %d removed", index + 1);
}

void VirtualGamepads::Shutdown() {
  for (int i = 0; i < kMaxPads; ++i) Remove(i);
  std::lock_guard<std::mutex> lk(mu_);
  if (client_) {
    vigem_disconnect((PVIGEM_CLIENT)client_);
    vigem_free((PVIGEM_CLIENT)client_);
  }
  client_ = nullptr;
  tried_ = ok_ = false;
}

}  // namespace td
