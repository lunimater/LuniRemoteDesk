#pragma once
#include <SDL.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../common/protocol.h"

struct AVCodecContext;
struct AVPacket;
struct AVFrame;

namespace td {

// Decodes Opus/PCM and plays it through SDL with a small (~40-80 ms) queue.
class AudioPlayer {
 public:
  ~AudioPlayer() { Shutdown(); }
  bool Init();
  void Shutdown();
  void Push(AudioCodec codec, const uint8_t* data, size_t len);

 private:
  SDL_AudioDeviceID dev_ = 0;
  AVCodecContext* opus_ = nullptr;
  AVPacket* pkt_ = nullptr;
  AVFrame* frame_ = nullptr;
  std::vector<float> buf_;
};

}  // namespace td
