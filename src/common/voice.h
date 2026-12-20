// Opus voice codec (mono, 48 kHz, 20 ms frames) for microphone passthrough.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

struct AVCodecContext;
struct AVPacket;
struct AVFrame;

namespace td {

constexpr int kVoiceFrame = 960;  // samples per packet (20 ms)

class VoiceEncoder {
 public:
  ~VoiceEncoder() { Shutdown(); }
  bool Init();
  void Shutdown();
  // pcm: kVoiceFrame mono float samples. Appends zero or more packets.
  void Encode(const float* pcm, std::vector<std::vector<uint8_t>>& out);

 private:
  AVCodecContext* c_ = nullptr;
  AVPacket* pkt_ = nullptr;
  int64_t pts_ = 0;
};

class VoiceDecoder {
 public:
  ~VoiceDecoder() { Shutdown(); }
  bool Init();
  void Shutdown();
  // Appends decoded mono float samples.
  void Decode(const uint8_t* data, size_t len, std::vector<float>& out);

 private:
  AVCodecContext* c_ = nullptr;
  AVPacket* pkt_ = nullptr;
  AVFrame* frame_ = nullptr;
};

}  // namespace td
