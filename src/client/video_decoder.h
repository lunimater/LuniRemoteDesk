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
  // True once after the decoder had to patch up or give up on a frame: what follows may show
  // artifacts until the next full frame.
  bool TakeCorrupt() { const bool c = corrupt_; corrupt_ = false; return c; }
  bool Init(int codec, bool allowHardware);  // codec: VideoCodec value (0 H.264, 1 H.265, 2 AV1)
  void Shutdown();
  // Returns a newly allocated frame (caller frees with av_frame_free) or null.
  // show=false decodes the frame (later frames build on it) but skips preparing a picture from
  // it, which is most of the work. Used to catch up when frames are waiting. Returns null then.
  AVFrame* Decode(const uint8_t* data, size_t len, bool show = true);
  const std::string& Name() const { return name_; }
  bool Is10Bit() const { return tenNoted_; }
  bool Hardware() const { return hw_ != nullptr; }

 private:
  bool corrupt_ = false;
  AVCodecContext* c_ = nullptr;
  AVBufferRef* hw_ = nullptr;
  AVPacket* pkt_ = nullptr;
  std::string name_;
  bool tenNoted_ = false;
  void Note10Bit() {
    if (!tenNoted_) {
      tenNoted_ = true;
      name_ += ", 10-bit";
    }
  }
};

}  // namespace td
