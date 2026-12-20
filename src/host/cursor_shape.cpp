#include "cursor_shape.h"

#include <cstring>

namespace td {

static bool GetBits(HDC dc, HBITMAP bmp, int w, int h, std::vector<uint8_t>& out) {
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  out.resize((size_t)w * h * 4);
  return GetDIBits(dc, bmp, 0, (UINT)h, out.data(), &bi, DIB_RGB_COLORS) == h;
}

bool ReadCursorImage(HCURSOR cursor, CursorImage& out) {
  ICONINFO ii{};
  if (!cursor || !GetIconInfo(cursor, &ii)) return false;
  bool ok = false;
  HDC dc = GetDC(nullptr);
  BITMAP bm{};
  if (dc && GetObjectW(ii.hbmColor ? ii.hbmColor : ii.hbmMask, sizeof(bm), &bm)) {
    const int w = bm.bmWidth;
    const int h = ii.hbmColor ? bm.bmHeight : bm.bmHeight / 2;
    if (w > 0 && h > 0 && w <= 256 && h <= 256) {
      out.width = w;
      out.height = h;
      out.hotX = (int)ii.xHotspot;
      out.hotY = (int)ii.yHotspot;
      const size_t px = (size_t)w * h;
      std::vector<uint8_t> mask;
      if (ii.hbmColor) {
        // Colour cursor. Modern ones carry real alpha; old ones use the mask.
        if (GetBits(dc, ii.hbmColor, w, h, out.bgra)) {
          bool anyAlpha = false;
          for (size_t i = 0; i < px; ++i) anyAlpha |= out.bgra[i * 4 + 3] != 0;
          if (!anyAlpha && GetBits(dc, ii.hbmMask, w, h, mask))
            for (size_t i = 0; i < px; ++i) out.bgra[i * 4 + 3] = mask[i * 4] ? 0 : 255;
          else if (!anyAlpha)
            for (size_t i = 0; i < px; ++i) out.bgra[i * 4 + 3] = 255;
          ok = true;
        }
      } else if (GetBits(dc, ii.hbmMask, w, h * 2, mask)) {
        // Monochrome cursor: top half is the AND mask, bottom half the XOR mask.
        //   AND 0, XOR 0 -> black   AND 0, XOR 1 -> white
        //   AND 1, XOR 0 -> transparent   AND 1, XOR 1 -> inverts the screen
        // The text beam is the "invert" kind. We can't invert remotely, so draw
        // it white with a thin dark outline to stay visible on any background.
        out.bgra.assign(px * 4, 0);
        std::vector<uint8_t> inverted(px, 0);
        for (size_t i = 0; i < px; ++i) {
          const bool a = mask[i * 4] != 0, x = mask[(px + i) * 4] != 0;
          uint8_t* p = &out.bgra[i * 4];
          if (!a) {
            p[0] = p[1] = p[2] = x ? 255 : 0;
            p[3] = 255;
          } else if (x) {
            p[0] = p[1] = p[2] = 255;
            p[3] = 255;
            inverted[i] = 1;
          }
        }
        for (int y = 0; y < h; ++y)
          for (int x = 0; x < w; ++x) {
            uint8_t* p = &out.bgra[((size_t)y * w + x) * 4];
            if (p[3]) continue;
            bool edge = false;
            for (int dy = -1; dy <= 1 && !edge; ++dy)
              for (int dx = -1; dx <= 1 && !edge; ++dx) {
                const int nx = x + dx, ny = y + dy;
                if (nx >= 0 && ny >= 0 && nx < w && ny < h) edge = inverted[(size_t)ny * w + nx] != 0;
              }
            if (edge) {
              p[0] = p[1] = p[2] = 0;
              p[3] = 200;
            }
          }
        ok = true;
      }
    }
  }
  if (dc) ReleaseDC(nullptr, dc);
  if (ii.hbmColor) DeleteObject(ii.hbmColor);
  if (ii.hbmMask) DeleteObject(ii.hbmMask);
  return ok;
}

}  // namespace td
