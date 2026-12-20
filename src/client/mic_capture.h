// Microphone passthrough, client side: captures the default (or chosen)
// microphone and hands out Opus packets.
#pragma once
#include <SDL.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "../common/voice.h"

namespace td {

std::vector<std::string> ListMicrophones();

class MicCapture {
 public:
  using Sink = std::function<void(const uint8_t* opus, size_t len)>;
  ~MicCapture() { Stop(); }
  // device: empty = Windows default microphone.
  bool Start(const std::string& device, Sink sink);
  void Stop();
  bool Active() const { return dev_ != 0; }
  void SetMuted(bool m) { muted_ = m; }
  bool Muted() const { return muted_; }
  // 0..1 input level, for the indicator in the menu.
  float Level() const { return level_; }

 private:
  static void Callback(void* user, Uint8* stream, int len);
  SDL_AudioDeviceID dev_ = 0;
  VoiceEncoder enc_;
  Sink sink_;
  std::vector<float> fifo_;
  std::vector<std::vector<uint8_t>> packets_;
  std::atomic<bool> muted_{false};
  std::atomic<float> level_{0};
};

}  // namespace td
