#include "mic_capture.h"

#include <cmath>

#include "../common/util.h"

namespace td {

std::vector<std::string> ListMicrophones() {
  if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
  std::vector<std::string> out;
  const int n = SDL_GetNumAudioDevices(1);
  for (int i = 0; i < n; ++i)
    if (const char* name = SDL_GetAudioDeviceName(i, 1)) out.push_back(name);
  return out;
}

bool MicCapture::Start(const std::string& device, Sink sink) {
  Stop();
  if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
  if (!enc_.Init()) {
    Log("mic: Opus encoder unavailable");
    return false;
  }
  sink_ = std::move(sink);
  SDL_AudioSpec want{}, have{};
  want.freq = 48000;
  want.format = AUDIO_F32SYS;
  want.channels = 1;
  want.samples = 480;
  want.callback = Callback;
  want.userdata = this;
  dev_ = SDL_OpenAudioDevice(device.empty() ? nullptr : device.c_str(), 1, &want, &have, 0);
  if (!dev_ && !device.empty()) dev_ = SDL_OpenAudioDevice(nullptr, 1, &want, &have, 0);
  if (!dev_) {
    Log("mic: no microphone available (%s)", SDL_GetError());
    enc_.Shutdown();
    return false;
  }
  fifo_.clear();
  SDL_PauseAudioDevice(dev_, 0);
  Log("mic: sending microphone to the host");
  return true;
}

void MicCapture::Stop() {
  if (dev_) SDL_CloseAudioDevice(dev_);  // waits for the callback to finish
  dev_ = 0;
  enc_.Shutdown();
  level_ = 0;
}

void MicCapture::Callback(void* user, Uint8* stream, int len) {
  auto* self = (MicCapture*)user;
  const float* s = (const float*)stream;
  const int n = len / (int)sizeof(float);
  float peak = 0;
  for (int i = 0; i < n; ++i) peak = std::max(peak, std::fabs(s[i]));
  self->level_ = self->muted_ ? 0.f : std::max(peak, self->level_.load() * 0.85f);
  if (self->muted_) {
    self->fifo_.clear();
    return;
  }
  self->fifo_.insert(self->fifo_.end(), s, s + n);
  size_t off = 0;
  while (self->fifo_.size() - off >= (size_t)kVoiceFrame) {
    self->packets_.clear();
    self->enc_.Encode(self->fifo_.data() + off, self->packets_);
    for (auto& p : self->packets_) self->sink_(p.data(), p.size());
    off += kVoiceFrame;
  }
  if (off) self->fifo_.erase(self->fifo_.begin(), self->fifo_.begin() + off);
}

}  // namespace td
