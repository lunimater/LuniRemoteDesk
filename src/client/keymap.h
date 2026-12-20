// SDL scancodes (USB HID usage IDs) -> PC/AT set-1 scancodes used by SendInput.
// Scancodes are layout-independent, so the host's keyboard layout applies.
#pragma once
#include <SDL.h>

#include <cstdint>

namespace td {

inline bool SdlToWinScancode(SDL_Scancode sc, uint16_t& scan, bool& ext) {
  ext = false;
  switch (sc) {
    case SDL_SCANCODE_A: scan = 0x1E; return true;
    case SDL_SCANCODE_B: scan = 0x30; return true;
    case SDL_SCANCODE_C: scan = 0x2E; return true;
    case SDL_SCANCODE_D: scan = 0x20; return true;
    case SDL_SCANCODE_E: scan = 0x12; return true;
    case SDL_SCANCODE_F: scan = 0x21; return true;
    case SDL_SCANCODE_G: scan = 0x22; return true;
    case SDL_SCANCODE_H: scan = 0x23; return true;
    case SDL_SCANCODE_I: scan = 0x17; return true;
    case SDL_SCANCODE_J: scan = 0x24; return true;
    case SDL_SCANCODE_K: scan = 0x25; return true;
    case SDL_SCANCODE_L: scan = 0x26; return true;
    case SDL_SCANCODE_M: scan = 0x32; return true;
    case SDL_SCANCODE_N: scan = 0x31; return true;
    case SDL_SCANCODE_O: scan = 0x18; return true;
    case SDL_SCANCODE_P: scan = 0x19; return true;
    case SDL_SCANCODE_Q: scan = 0x10; return true;
    case SDL_SCANCODE_R: scan = 0x13; return true;
    case SDL_SCANCODE_S: scan = 0x1F; return true;
    case SDL_SCANCODE_T: scan = 0x14; return true;
    case SDL_SCANCODE_U: scan = 0x16; return true;
    case SDL_SCANCODE_V: scan = 0x2F; return true;
    case SDL_SCANCODE_W: scan = 0x11; return true;
    case SDL_SCANCODE_X: scan = 0x2D; return true;
    case SDL_SCANCODE_Y: scan = 0x15; return true;
    case SDL_SCANCODE_Z: scan = 0x2C; return true;
    case SDL_SCANCODE_1: scan = 0x02; return true;
    case SDL_SCANCODE_2: scan = 0x03; return true;
    case SDL_SCANCODE_3: scan = 0x04; return true;
    case SDL_SCANCODE_4: scan = 0x05; return true;
    case SDL_SCANCODE_5: scan = 0x06; return true;
    case SDL_SCANCODE_6: scan = 0x07; return true;
    case SDL_SCANCODE_7: scan = 0x08; return true;
    case SDL_SCANCODE_8: scan = 0x09; return true;
    case SDL_SCANCODE_9: scan = 0x0A; return true;
    case SDL_SCANCODE_0: scan = 0x0B; return true;
    case SDL_SCANCODE_RETURN: scan = 0x1C; return true;
    case SDL_SCANCODE_ESCAPE: scan = 0x01; return true;
    case SDL_SCANCODE_BACKSPACE: scan = 0x0E; return true;
    case SDL_SCANCODE_TAB: scan = 0x0F; return true;
    case SDL_SCANCODE_SPACE: scan = 0x39; return true;
    case SDL_SCANCODE_MINUS: scan = 0x0C; return true;
    case SDL_SCANCODE_EQUALS: scan = 0x0D; return true;
    case SDL_SCANCODE_LEFTBRACKET: scan = 0x1A; return true;
    case SDL_SCANCODE_RIGHTBRACKET: scan = 0x1B; return true;
    case SDL_SCANCODE_BACKSLASH: scan = 0x2B; return true;
    case SDL_SCANCODE_NONUSHASH: scan = 0x2B; return true;
    case SDL_SCANCODE_SEMICOLON: scan = 0x27; return true;
    case SDL_SCANCODE_APOSTROPHE: scan = 0x28; return true;
    case SDL_SCANCODE_GRAVE: scan = 0x29; return true;
    case SDL_SCANCODE_COMMA: scan = 0x33; return true;
    case SDL_SCANCODE_PERIOD: scan = 0x34; return true;
    case SDL_SCANCODE_SLASH: scan = 0x35; return true;
    case SDL_SCANCODE_CAPSLOCK: scan = 0x3A; return true;
    case SDL_SCANCODE_F1: scan = 0x3B; return true;
    case SDL_SCANCODE_F2: scan = 0x3C; return true;
    case SDL_SCANCODE_F3: scan = 0x3D; return true;
    case SDL_SCANCODE_F4: scan = 0x3E; return true;
    case SDL_SCANCODE_F5: scan = 0x3F; return true;
    case SDL_SCANCODE_F6: scan = 0x40; return true;
    case SDL_SCANCODE_F7: scan = 0x41; return true;
    case SDL_SCANCODE_F8: scan = 0x42; return true;
    case SDL_SCANCODE_F9: scan = 0x43; return true;
    case SDL_SCANCODE_F10: scan = 0x44; return true;
    case SDL_SCANCODE_F11: scan = 0x57; return true;
    case SDL_SCANCODE_F12: scan = 0x58; return true;
    case SDL_SCANCODE_PRINTSCREEN: scan = 0x37; ext = true; return true;
    case SDL_SCANCODE_SCROLLLOCK: scan = 0x46; return true;
    case SDL_SCANCODE_PAUSE: scan = 0x45; return true;
    case SDL_SCANCODE_INSERT: scan = 0x52; ext = true; return true;
    case SDL_SCANCODE_HOME: scan = 0x47; ext = true; return true;
    case SDL_SCANCODE_PAGEUP: scan = 0x49; ext = true; return true;
    case SDL_SCANCODE_DELETE: scan = 0x53; ext = true; return true;
    case SDL_SCANCODE_END: scan = 0x4F; ext = true; return true;
    case SDL_SCANCODE_PAGEDOWN: scan = 0x51; ext = true; return true;
    case SDL_SCANCODE_RIGHT: scan = 0x4D; ext = true; return true;
    case SDL_SCANCODE_LEFT: scan = 0x4B; ext = true; return true;
    case SDL_SCANCODE_DOWN: scan = 0x50; ext = true; return true;
    case SDL_SCANCODE_UP: scan = 0x48; ext = true; return true;
    case SDL_SCANCODE_NUMLOCKCLEAR: scan = 0x45; ext = true; return true;
    case SDL_SCANCODE_KP_DIVIDE: scan = 0x35; ext = true; return true;
    case SDL_SCANCODE_KP_MULTIPLY: scan = 0x37; return true;
    case SDL_SCANCODE_KP_MINUS: scan = 0x4A; return true;
    case SDL_SCANCODE_KP_PLUS: scan = 0x4E; return true;
    case SDL_SCANCODE_KP_ENTER: scan = 0x1C; ext = true; return true;
    case SDL_SCANCODE_KP_1: scan = 0x4F; return true;
    case SDL_SCANCODE_KP_2: scan = 0x50; return true;
    case SDL_SCANCODE_KP_3: scan = 0x51; return true;
    case SDL_SCANCODE_KP_4: scan = 0x4B; return true;
    case SDL_SCANCODE_KP_5: scan = 0x4C; return true;
    case SDL_SCANCODE_KP_6: scan = 0x4D; return true;
    case SDL_SCANCODE_KP_7: scan = 0x47; return true;
    case SDL_SCANCODE_KP_8: scan = 0x48; return true;
    case SDL_SCANCODE_KP_9: scan = 0x49; return true;
    case SDL_SCANCODE_KP_0: scan = 0x52; return true;
    case SDL_SCANCODE_KP_PERIOD: scan = 0x53; return true;
    case SDL_SCANCODE_NONUSBACKSLASH: scan = 0x56; return true;
    case SDL_SCANCODE_APPLICATION: scan = 0x5D; ext = true; return true;
    case SDL_SCANCODE_LCTRL: scan = 0x1D; return true;
    case SDL_SCANCODE_LSHIFT: scan = 0x2A; return true;
    case SDL_SCANCODE_LALT: scan = 0x38; return true;
    case SDL_SCANCODE_LGUI: scan = 0x5B; ext = true; return true;
    case SDL_SCANCODE_RCTRL: scan = 0x1D; ext = true; return true;
    case SDL_SCANCODE_RSHIFT: scan = 0x36; return true;
    case SDL_SCANCODE_RALT: scan = 0x38; ext = true; return true;
    case SDL_SCANCODE_RGUI: scan = 0x5C; ext = true; return true;
    case SDL_SCANCODE_INTERNATIONAL1: scan = 0x73; return true;
    case SDL_SCANCODE_INTERNATIONAL3: scan = 0x7D; return true;
    case SDL_SCANCODE_LANG1: scan = 0x72; return true;
    case SDL_SCANCODE_LANG2: scan = 0x71; return true;
    default: return false;
  }
}

}  // namespace td
