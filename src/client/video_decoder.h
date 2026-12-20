#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;

namespace td {

// FFmpeg decoder with D3D11VA hardware acceleration (any vendor), falling
// back to multithreaded software decoding. Output frames are NV12 or YUV420P
// in system memory, ready for SDL texture upload.
class VideoDecoder {
 public:
  ~VideoDecoder() { Shutdown(); }
  bool Init(int codec, bool allowHardware);  // codec: VideoCodec value (0 H.264, 1 H.265, 2 AV1)
  void Shutdown();
  // Returns a newly allocated frame (caller frees with av_frame_free) or null.
  AVFrame* Decode(const uint8_t* data, size_t len);
  const std::string& Name() const { return name_; }
  bool Hardware() const { return hw_ != nullptr; }

 private:
  AVCodecContext* c_ = nullptr;
  AVBufferRef* hw_ = nullptr;
  AVPacket* pkt_ = nullptr;
  std::string name_;
};

}  // namespace td
