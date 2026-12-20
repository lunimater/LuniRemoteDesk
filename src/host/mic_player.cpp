#include "mic_player.h"

#include <algorithm>
#include <cmath>
#include <thread>

#include "../common/util.h"

namespace td {

static void EnsureAudio() {
  if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
}

std::vector<std::string> ListPlaybackDevices() {
  EnsureAudio();
  std::vector<std::string> out;
  const int n = SDL_GetNumAudioDevices(0);
  for (int i = 0; i < n; ++i)
    if (const char* name = SDL_GetAudioDeviceName(i, 0)) out.push_back(name);
  return out;
}

static std::string LowerCopy(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

// Playback devices whose sound comes out of a virtual microphone:
//  * VB-CABLE: "CABLE Input" -> microphone "CABLE Output"
//  * Steam (installed with Steam Remote Play): "Speakers (Steam Streaming
//    Microphone)" -> "Microphone (Steam Streaming Microphone)"
//  * VoiceMeeter inputs, and anything calling itself a virtual microphone.
// Note that "Steam Streaming Speakers" is NOT one: it is a silent dummy output.
std::string FindVirtualCable() {
  const auto devices = ListPlaybackDevices();
  for (const char* k : {"cable input", "vb-audio", "steam streaming microphone", "voicemeeter input",
                        "voicemeeter aux input", "virtual mic"})
    for (auto& d : devices)
      if (LowerCopy(d).find(k) != std::string::npos) return d;
  return {};
}

bool MicPlayer::Start(const std::string& setting) {
  Stop();
  if (setting.empty() || setting == "off") return false;
  EnsureAudio();
  std::string device = setting == "auto" ? FindVirtualCable() : setting;
  // An easy mistake: "Steam Streaming Speakers" sounds right but leads nowhere.
  // Its sibling "Steam Streaming Microphone" is the one that acts as a microphone.
  if (LowerCopy(device).find("steam streaming speakers") != std::string::npos) {
    const std::string better = FindVirtualCable();
    if (!better.empty()) {
      Log("mic: \"%s\" is a silent dummy output; using \"%s\" instead", device.c_str(), better.c_str());
      device = better;
    } else {
      Log("mic: \"%s\" is a silent dummy output, so apps on this PC will not hear the guest. Pick a virtual "
          "microphone device (Steam Streaming Microphone or VB-CABLE's CABLE Input)", device.c_str());
    }
  }
  if (device.empty()) {
    Log("mic: no virtual microphone device on this PC (Steam Streaming Microphone or VB-CABLE), so the guest's "
        "microphone is not passed through");
    return false;
  }
  if (!dec_.Init()) return false;
  SDL_AudioSpec want{}, have{};
  want.freq = 48000;
  want.format = AUDIO_F32SYS;
  want.channels = 1;
  want.samples = 480;
  dev_ = SDL_OpenAudioDevice(device.c_str(), 0, &want, &have, 0);
  if (!dev_) {
    Log("mic: could not open \"%s\" (%s)", device.c_str(), SDL_GetError());
    return false;
  }
  SDL_PauseAudioDevice(dev_, 0);
  name_ = device;
  Log("mic: guest microphone plays into \"%s\"", device.c_str());
  return true;
}

void MicPlayer::Stop() {
  if (dev_) SDL_CloseAudioDevice(dev_);
  dev_ = 0;
  dec_.Shutdown();
  name_.clear();
}

bool MicPlayer::TestTone(const std::string& setting, std::string* device) {
  EnsureAudio();
  std::string name = setting.empty() || setting == "auto" || setting == "off" ? FindVirtualCable() : setting;
  if (LowerCopy(name).find("steam streaming speakers") != std::string::npos && !FindVirtualCable().empty())
    name = FindVirtualCable();
  if (device) *device = name;
  if (name.empty()) return false;
  SDL_AudioSpec want{}, have{};
  want.freq = 48000;
  want.format = AUDIO_F32SYS;
  want.channels = 1;
  want.samples = 480;
  SDL_AudioDeviceID dev = SDL_OpenAudioDevice(name.c_str(), 0, &want, &have, 0);
  if (!dev) return false;
  std::vector<float> pcm(48000 * 3 / 2);
  for (size_t i = 0; i < pcm.size(); ++i) {
    const double t = i / 48000.0, f = t < 0.75 ? 660.0 : 880.0;
    const double env = std::min(1.0, std::min(t, 1.5 - t) * 20.0);
    pcm[i] = (float)(0.35 * env * sin(6.283185307 * f * t));
  }
  SDL_QueueAudio(dev, pcm.data(), (Uint32)(pcm.size() * sizeof(float)));
  SDL_PauseAudioDevice(dev, 0);
  // Close it once the chime has played, without blocking the caller.
  std::thread([dev] {
    SDL_Delay(1900);
    SDL_CloseAudioDevice(dev);
  }).detach();
  return true;
}

void MicPlayer::Push(const uint8_t* opus, size_t len) {
  if (!dev_) return;
  buf_.clear();
  dec_.Decode(opus, len, buf_);
  if (buf_.empty()) return;
  // Keep the delay bounded (voice should not lag): drop the queue past 120 ms.
  if (SDL_GetQueuedAudioSize(dev_) > 48000 * sizeof(float) * 120 / 1000) SDL_ClearQueuedAudio(dev_);
  SDL_QueueAudio(dev_, buf_.data(), (Uint32)(buf_.size() * sizeof(float)));
}

}  // namespace td
