// Reads the image of the mouse cursor currently shown on the host, so the
// client can display the same shape (text beam, resize arrows, game cursors).
#pragma once
#include <windows.h>

#include <cstdint>
#include <vector>

namespace td {

struct CursorImage {
  int width = 0, height = 0, hotX = 0, hotY = 0;
  std::vector<uint8_t> bgra;  // straight alpha, top-down
};

bool ReadCursorImage(HCURSOR cursor, CursorImage& out);

}  // namespace td
