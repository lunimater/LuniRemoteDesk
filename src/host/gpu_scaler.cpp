#include "gpu_scaler.h"

#include "../common/util.h"

namespace td {

bool GpuScaler::Init(ID3D11Device* dev, ID3D11DeviceContext* ctx, int inW, int inH, int outW, int outH, int fps) {
  Shutdown();
  dev_ = dev;
  if (FAILED(dev_.As(&vdev_))) return false;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> c(ctx);
  if (FAILED(c.As(&vctx_))) return false;

  D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
  cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  cd.InputFrameRate = {(UINT)fps, 1};
  cd.InputWidth = (UINT)inW;
  cd.InputHeight = (UINT)inH;
  cd.OutputFrameRate = {(UINT)fps, 1};
  cd.OutputWidth = (UINT)outW;
  cd.OutputHeight = (UINT)outH;
  cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
  if (FAILED(vdev_->CreateVideoProcessorEnumerator(&cd, &en_))) return false;
  UINT flags = 0;
  if (FAILED(en_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &flags)) ||
      !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) || !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
    Log("scaler: GPU video processor can't scale BGRA here");
    Shutdown();
    return false;
  }
  if (FAILED(vdev_->CreateVideoProcessor(en_.Get(), 0, &vp_))) {
    Shutdown();
    return false;
  }

  D3D11_TEXTURE2D_DESC td{};
  td.Width = (UINT)outW;
  td.Height = (UINT)outH;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &out_))) {
    Shutdown();
    return false;
  }
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
  ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  if (FAILED(vdev_->CreateVideoProcessorOutputView(out_.Get(), en_.Get(), &ovd, &ov_))) {
    Shutdown();
    return false;
  }

  // Full-range RGB in and out; progressive; no auto-processing "enhancements".
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs{};
  cs.Usage = 0;
  cs.RGB_Range = 0;  // full range
  vctx_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &cs);
  vctx_->VideoProcessorSetOutputColorSpace(vp_.Get(), &cs);
  vctx_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  vctx_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
  RECT src{0, 0, inW, inH}, dst{0, 0, outW, outH};
  vctx_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
  vctx_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dst);
  vctx_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &dst);

  inW_ = inW;
  inH_ = inH;
  outW_ = outW;
  outH_ = outH;
  Log("scaler: %dx%d -> %dx%d on the GPU", inW, inH, outW, outH);
  return true;
}

void GpuScaler::Shutdown() {
  iv_.Reset();
  ivSrc_ = nullptr;
  ov_.Reset();
  out_.Reset();
  vp_.Reset();
  en_.Reset();
  vctx_.Reset();
  vdev_.Reset();
  dev_.Reset();
  inW_ = inH_ = outW_ = outH_ = 0;
}

ID3D11Texture2D* GpuScaler::Scale(ID3D11Texture2D* src) {
  if (!vp_ || !src) return nullptr;
  if (src != ivSrc_ || !iv_) {
    iv_.Reset();
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(vdev_->CreateVideoProcessorInputView(src, en_.Get(), &ivd, &iv_))) return nullptr;
    ivSrc_ = src;
  }
  D3D11_VIDEO_PROCESSOR_STREAM st{};
  st.Enable = TRUE;
  st.pInputSurface = iv_.Get();
  if (FAILED(vctx_->VideoProcessorBlt(vp_.Get(), ov_.Get(), 0, 1, &st))) return nullptr;
  return out_.Get();
}

}  // namespace td
