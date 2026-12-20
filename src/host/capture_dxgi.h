// Desktop capture with the DXGI Desktop Duplication API. Frames stay on the
// GPU: the duplicated surface is copied into our own texture, which the
// encoder reads directly (no CPU readback on NVIDIA/AMD).
#pragma once
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <string>
#include <vector>

namespace td {

using Microsoft::WRL::ComPtr;

struct DisplayInfo {
  std::string name;   // e.g. "\\.\DISPLAY1 (2560x1440) on NVIDIA GeForce RTX 4070"
  int width = 0, height = 0;
};

class DxgiCapture {
 public:
  static std::vector<DisplayInfo> EnumerateDisplays();

  // preferDevice (e.g. \\.\DISPLAY3) wins over the index when that display exists.
  bool Init(int displayIndex, const std::wstring& preferDevice = L"");
  // GDI device name of display `index` (\\.\DISPLAYn), or empty.
  static std::wstring DeviceNameOf(int displayIndex);
  void Shutdown();
  // 1 = new frame in Latest(), 0 = nothing new, -1 = duplication lost (call Init again)
  int Capture(unsigned timeoutMs);

  ID3D11Texture2D* Latest() const { return latest_.Get(); }
  ID3D11Device* Device() const { return dev_.Get(); }
  ID3D11DeviceContext* Context() const { return ctx_.Get(); }
  int Width() const { return width_; }
  double RefreshHz() const { return refreshHz_; }  // of the captured monitor; 0 if unknown
  int Height() const { return height_; }
  RECT DesktopRect() const { return rect_; }
  int DisplayIndex() const { return index_; }

 private:
  ComPtr<ID3D11Device> dev_;
  ComPtr<ID3D11DeviceContext> ctx_;
  ComPtr<IDXGIOutputDuplication> dup_;
  ComPtr<ID3D11Texture2D> latest_;
  RECT rect_{};
  int width_ = 0, height_ = 0, index_ = 0;
  double refreshHz_ = 0;
};

}  // namespace td
