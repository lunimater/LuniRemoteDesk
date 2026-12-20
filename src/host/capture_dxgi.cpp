#include "capture_dxgi.h"

#include <d3d10.h>

#include "../common/util.h"

namespace td {

namespace {
struct OutputRef {
  ComPtr<IDXGIAdapter1> adapter;
  ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC desc{};
  std::wstring adapterName;
};

std::vector<OutputRef> ListOutputs() {
  std::vector<OutputRef> list;
  ComPtr<IDXGIFactory1> f;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return list;
  ComPtr<IDXGIAdapter1> a;
  for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 ad{};
    a->GetDesc1(&ad);
    ComPtr<IDXGIOutput> o;
    for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j) {
      OutputRef r;
      r.adapter = a;
      r.output = o;
      o->GetDesc(&r.desc);
      r.adapterName = ad.Description;
      if (r.desc.AttachedToDesktop) list.push_back(r);
      o.Reset();
    }
    a.Reset();
  }
  return list;
}
}  // namespace

std::vector<DisplayInfo> DxgiCapture::EnumerateDisplays() {
  std::vector<DisplayInfo> out;
  for (auto& r : ListOutputs()) {
    DisplayInfo d;
    d.width = r.desc.DesktopCoordinates.right - r.desc.DesktopCoordinates.left;
    d.height = r.desc.DesktopCoordinates.bottom - r.desc.DesktopCoordinates.top;
    d.name = Narrow(r.desc.DeviceName) + " (" + std::to_string(d.width) + "x" +
             std::to_string(d.height) + ") on " + Narrow(r.adapterName);
    out.push_back(d);
  }
  return out;
}

std::wstring DxgiCapture::DeviceNameOf(int displayIndex) {
  auto outs = ListOutputs();
  if (outs.empty()) return L"";
  if (displayIndex < 0 || displayIndex >= (int)outs.size()) displayIndex = 0;
  return outs[displayIndex].desc.DeviceName;
}

bool DxgiCapture::Init(int displayIndex, const std::wstring& preferDevice) {
  Shutdown();
  auto outs = ListOutputs();
  if (outs.empty()) {
    Log("capture: no displays attached to the desktop");
    return false;
  }
  if (displayIndex < 0 || displayIndex >= (int)outs.size()) displayIndex = 0;
  if (!preferDevice.empty())
    for (int i = 0; i < (int)outs.size(); ++i)
      if (preferDevice == outs[i].desc.DeviceName) displayIndex = i;
  index_ = displayIndex;
  OutputRef& o = outs[displayIndex];

  D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
  HRESULT hr = D3D11CreateDevice(o.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, 2,
                                 D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
  if (FAILED(hr)) {
    flags &= ~D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    hr = D3D11CreateDevice(o.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, 2,
                           D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
  }
  if (FAILED(hr)) {
    Log("capture: D3D11CreateDevice failed 0x%08lx", hr);
    return false;
  }
  // The encoder (FFmpeg) uses this device from its own code paths too.
  ComPtr<ID3D10Multithread> mt;
  if (SUCCEEDED(dev_.As(&mt))) mt->SetMultithreadProtected(TRUE);

  ComPtr<IDXGIOutput5> o5;
  if (SUCCEEDED(o.output.As(&o5))) {
    // Asking for BGRA makes Windows tone-map HDR desktops for us.
    DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
    hr = o5->DuplicateOutput1(dev_.Get(), 0, 1, fmts, &dup_);
  } else {
    ComPtr<IDXGIOutput1> o1;
    hr = o.output.As(&o1);
    if (SUCCEEDED(hr)) hr = o1->DuplicateOutput(dev_.Get(), &dup_);
  }
  if (FAILED(hr)) {
    Log("capture: DuplicateOutput failed 0x%08lx (another app may hold duplication, or the "
        "desktop is on the secure screen)", hr);
    Shutdown();
    return false;
  }
  DXGI_OUTDUPL_DESC dd{};
  dup_->GetDesc(&dd);
  width_ = (int)dd.ModeDesc.Width;
  height_ = (int)dd.ModeDesc.Height;
  refreshHz_ = dd.ModeDesc.RefreshRate.Denominator ? (double)dd.ModeDesc.RefreshRate.Numerator / dd.ModeDesc.RefreshRate.Denominator : 0;
  rect_ = o.desc.DesktopCoordinates;
  Log("capture: %s %dx%d @ %u/%u Hz", Narrow(o.desc.DeviceName).c_str(), width_, height_,
      dd.ModeDesc.RefreshRate.Numerator, dd.ModeDesc.RefreshRate.Denominator);
  return true;
}

void DxgiCapture::Shutdown() {
  latest_.Reset();
  dup_.Reset();
  ctx_.Reset();
  dev_.Reset();
}

int DxgiCapture::Capture(unsigned timeoutMs) {
  if (!dup_) return -1;
  DXGI_OUTDUPL_FRAME_INFO fi{};
  ComPtr<IDXGIResource> res;
  HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &fi, &res);
  if (hr == DXGI_ERROR_WAIT_TIMEOUT) return 0;
  if (FAILED(hr)) return -1;

  int result = 0;
  if (fi.LastPresentTime.QuadPart != 0) {  // 0 = only the cursor moved
    ComPtr<ID3D11Texture2D> tex;
    if (SUCCEEDED(res.As(&tex))) {
      D3D11_TEXTURE2D_DESC d{};
      tex->GetDesc(&d);
      D3D11_TEXTURE2D_DESC cur{};
      if (latest_) latest_->GetDesc(&cur);
      if (!latest_ || cur.Width != d.Width || cur.Height != d.Height || cur.Format != d.Format) {
        latest_.Reset();
        D3D11_TEXTURE2D_DESC n = d;
        n.Usage = D3D11_USAGE_DEFAULT;
        n.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        n.CPUAccessFlags = 0;
        n.MiscFlags = 0;
        n.MipLevels = 1;
        n.ArraySize = 1;
        if (FAILED(dev_->CreateTexture2D(&n, nullptr, &latest_))) {
          dup_->ReleaseFrame();
          return -1;
        }
        width_ = (int)d.Width;
        height_ = (int)d.Height;
      }
      ctx_->CopyResource(latest_.Get(), tex.Get());
      result = 1;
    }
  }
  dup_->ReleaseFrame();
  return result;
}

}  // namespace td
