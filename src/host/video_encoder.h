// Hardware video encoding via FFmpeg. Tries NVIDIA (NVENC), AMD (AMF), then
// Windows' Media Foundation encoders (Intel and anything else), then Media
// Foundation's software encoder. NVENC/AMF take the captured D3D11 texture
// directly (zero-copy); Media Foundation goes through an NV12 CPU conversion.
#pragma once
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace td {

enum class EncodeQuality { LowLatency = 0, Balanced = 1, Quality = 2 };

struct EncoderSettings {
  int width = 0, height = 0, fps = 60, bitrateKbps = 20000;
  bool hevc = true;
  // AV1: better picture per bit than H.265, but needs a recent GPU on both ends
  // (encode: NVIDIA RTX 40 or AMD RX 7000 and newer). Falls back to H.265/H.264.
  bool av1 = false;
  // Full-resolution colour for sharp text. Needs an NVIDIA encoder; sent as
  // H.264 High 4:4:4 in several slices so the client can decode it on
  // several CPU cores without added delay (GPUs can't decode 4:4:4 via D3D11).
  bool chroma444 = false;
  // 10-bit colour: four times finer brightness steps, so skies and dark scenes band less.
  // NVIDIA only for now, with H.265 or AV1 (not with 4:4:4).
  bool tenBit = false;
  EncodeQuality quality = EncodeQuality::Balanced;
  // "auto", or force one: "nvidia", "amd", "intel" (Media Foundation), "software".
  std::string vendor = "auto";
};

struct EncodedPacket {
  std::vector<uint8_t> data;
  bool key = false;
};

class VideoEncoder {
 public:
  ~VideoEncoder() { Shutdown(); }
  bool Init(ID3D11Device* dev, ID3D11DeviceContext* ctx, const EncoderSettings& s);
  void Shutdown();
  bool Encode(ID3D11Texture2D* src, bool forceKey, std::vector<EncodedPacket>& out);
  void SetBitrate(int kbps);
  const std::string& Name() const { return name_; }
  bool IsHevc() const { return hevc_; }
  bool Is10Bit() const { return is10_; }
  bool IsAv1() const { return av1_; }
  int Codec() const { return av1_ ? 2 : hevc_ ? 1 : 0; }  // VideoCodec value
  bool Is444() const { return is444_; }
  int Width() const { return s_.width; }
  int Height() const { return s_.height; }

 private:
  bool TryOpen(const char* name, bool gpuInput, bool chroma444 = false);
  bool EncodeFrame(AVFrame* f, bool forceKey, std::vector<EncodedPacket>& out);
  void Cleanup();

  EncoderSettings s_;
  Microsoft::WRL::ComPtr<ID3D11Device> dev_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  AVCodecContext* c_ = nullptr;
  AVBufferRef* hwDevice_ = nullptr;
  AVBufferRef* hwFrames_ = nullptr;
  SwsContext* sws_ = nullptr;
  AVPacket* pkt_ = nullptr;
  bool gpu_ = false;
  bool hevc_ = false;
  bool is10_ = false, tenBitTry_ = true;
  bool av1_ = false;
  bool is444_ = false;
  bool firstFrame_ = true;
  int64_t pts_ = 0;
  std::string name_;
};

}  // namespace td
