#include "input_injector.h"

#include "../common/paths.h"

namespace td {

void InputInjector::Send(INPUT& in) {
  if (SendInput(1, &in, sizeof(INPUT)) == 1) return;
  // The input desktop may have changed (UAC prompt, lock screen). Following
  // it only works when running as SYSTEM (service mode); harmless otherwise.
  FollowInputDesktop(true);
  SendInput(1, &in, sizeof(INPUT));
}

static DWORD ButtonFlag(uint8_t b, bool down, DWORD& data) {
  data = 0;
  switch (b) {
    case 1: return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    case 2: return down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    case 3: return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    case 4: data = XBUTTON1; return down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
    case 5: data = XBUTTON2; return down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
  }
  return 0;
}

void InputInjector::Apply(const InputEvent& e) {
  INPUT in{};
  switch ((InputKind)e.kind) {
    case InputKind::MouseAbs: {
      int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
      int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
      int w = rect_.right - rect_.left, h = rect_.bottom - rect_.top;
      long long px = rect_.left + (long long)e.x * (w - 1) / 65535;
      long long py = rect_.top + (long long)e.y * (h - 1) / 65535;
      // A game that hides the cursor for camera control reads how far the
      // cursor moved and then puts it back in the middle. Placing the cursor
      // at an absolute spot would look like one enormous movement and fling
      // the camera around. So while the cursor is hidden, send only the
      // distance the guest's pointer travelled since its last position. This
      // covers the moment before the client has switched to game mouse, and
      // clients that never switch (phones, or the option turned off).
      {
        CURSORINFO ci{sizeof(ci)};
        const bool hidden = GetCursorInfo(&ci) && ci.flags == 0;
        const bool hadPrev = havePrevAbs_;
        const long long dx = px - prevAbsX_, dy = py - prevAbsY_;
        prevAbsX_ = px;
        prevAbsY_ = py;
        havePrevAbs_ = true;
        if (hidden) {
          if (hadPrev && (dx || dy)) {
            in.type = INPUT_MOUSE;
            in.mi.dx = (LONG)dx;
            in.mi.dy = (LONG)dy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            Send(in);
          }
          break;
        }
      }
      in.type = INPUT_MOUSE;
      in.mi.dx = (LONG)((px - vx) * 65535 / (vw > 1 ? vw - 1 : 1));
      in.mi.dy = (LONG)((py - vy) * 65535 / (vh > 1 ? vh - 1 : 1));
      in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
      Send(in);
      lastAbsX_ = (int)px;
      lastAbsY_ = (int)py;
      lastAbsMs_ = GetTickCount64();
      break;
    }
    case InputKind::MouseRel:
      havePrevAbs_ = false;  // the pointer position is stale after raw movement
      in.type = INPUT_MOUSE;
      in.mi.dx = e.x;
      in.mi.dy = e.y;
      in.mi.dwFlags = MOUSEEVENTF_MOVE;
      Send(in);
      break;
    case InputKind::MouseButton: {
      DWORD data;
      in.type = INPUT_MOUSE;
      in.mi.dwFlags = ButtonFlag(e.a, e.x != 0, data);
      in.mi.mouseData = data;
      if (!in.mi.dwFlags) break;
      if (e.x) buttonsDown_.insert(e.a); else buttonsDown_.erase(e.a);
      Send(in);
      break;
    }
    case InputKind::MouseWheel:
      in.type = INPUT_MOUSE;
      if (e.y) {
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = (DWORD)e.y;
        Send(in);
      }
      if (e.x) {
        INPUT h{};
        h.type = INPUT_MOUSE;
        h.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        h.mi.mouseData = (DWORD)e.x;
        Send(h);
      }
      break;
    case InputKind::Key: {
      in.type = INPUT_KEYBOARD;
      in.ki.wScan = e.b;
      in.ki.dwFlags = KEYEVENTF_SCANCODE | (e.a ? KEYEVENTF_EXTENDEDKEY : 0) | (e.x ? 0 : KEYEVENTF_KEYUP);
      uint32_t id = ((uint32_t)e.a << 16) | e.b;
      if (e.x) keysDown_.insert(id); else keysDown_.erase(id);
      Send(in);
      break;
    }
    case InputKind::ReleaseAll:
      ReleaseAll();
      break;
    case InputKind::Text: {
      // Prefer real key presses: the Windows login screen, UAC prompts and
      // many games ignore "Unicode packet" input. Characters the host's
      // keyboard layout can't type fall back to the packet form.
      HWND fg = GetForegroundWindow();
      HKL layout = GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, nullptr) : 0);
      const SHORT vk = VkKeyScanExW((wchar_t)e.b, layout);
      const UINT sc = vk == -1 ? 0 : MapVirtualKeyExW(LOBYTE(vk), MAPVK_VK_TO_VSC, layout);
      if (vk != -1 && sc && !(HIBYTE(vk) & ~7)) {
        const BYTE mods = HIBYTE(vk);  // 1 = Shift, 2 = Ctrl, 4 = Alt
        const WORD modScan[3] = {0x2A, 0x1D, 0x38};
        INPUT k{};
        k.type = INPUT_KEYBOARD;
        for (int i = 0; i < 3; ++i)
          if (mods & (1 << i)) {
            k.ki.wScan = modScan[i];
            k.ki.dwFlags = KEYEVENTF_SCANCODE;
            Send(k);
          }
        k.ki.wScan = (WORD)sc;
        k.ki.dwFlags = KEYEVENTF_SCANCODE;
        Send(k);
        k.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        Send(k);
        for (int i = 2; i >= 0; --i)
          if (mods & (1 << i)) {
            k.ki.wScan = modScan[i];
            k.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
            Send(k);
          }
        break;
      }
      INPUT k[2] = {};
      k[0].type = k[1].type = INPUT_KEYBOARD;
      k[0].ki.wScan = k[1].ki.wScan = e.b;
      k[0].ki.dwFlags = KEYEVENTF_UNICODE;
      k[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
      Send(k[0]);
      Send(k[1]);
      break;
    }
    default:  // gamepad events are handled by VirtualGamepads
      break;
  }
}

void InputInjector::ReleaseAll() {
  for (uint32_t id : std::set<uint32_t>(keysDown_)) {
    InputEvent e{(uint8_t)InputKind::Key, (uint8_t)(id >> 16), (uint16_t)(id & 0xFFFF), 0, 0};
    Apply(e);
  }
  for (uint8_t b : std::set<uint8_t>(buttonsDown_)) {
    InputEvent e{(uint8_t)InputKind::MouseButton, b, 0, 0, 0};
    Apply(e);
  }
}

}  // namespace td
