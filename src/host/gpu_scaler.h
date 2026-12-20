// High-quality GPU downscaling with the D3D11 Video Processor (the same
// hardware scaler video players use). Keeps frames on the GPU, so a 4K
// desktop streamed to a 1440p laptop is scaled before encoding: the whole
// bitrate goes into pixels the client can actually show.
#pragma once
#include <d3d11.h>
#include <wrl/client.h>

namespace td {

class GpuScaler {
 public:
  bool Init(ID3D11Device* dev, ID3D11DeviceContext* ctx, int inW, int inH, int outW, int outH, int fps);
  void Shutdown();
  // Returns the scaled BGRA texture, or nullptr on failure.
  ID3D11Texture2D* Scale(ID3D11Texture2D* src);
  bool Ready() const { return vp_ != nullptr; }
  int InW() const { return inW_; }
  int InH() const { return inH_; }
  int OutW() const { return outW_; }
  int OutH() const { return outH_; }

 private:
  Microsoft::WRL::ComPtr<ID3D11Device> dev_;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> vdev_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext> vctx_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> en_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> out_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> ov_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> iv_;
  ID3D11Texture2D* ivSrc_ = nullptr;  // texture iv_ was made for (not owned)
  int inW_ = 0, inH_ = 0, outW_ = 0, outH_ = 0;
};

}  // namespace td
