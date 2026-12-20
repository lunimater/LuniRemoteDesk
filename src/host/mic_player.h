// Microphone passthrough, host side. Windows has no way to "be" a microphone
// without a driver, so the guest's voice is played into a virtual audio cable
// (for example VB-CABLE's "CABLE Input"); games and chat apps on the host then
// pick the cable's other end ("CABLE Output") as their microphone.
#pragma once
#include <SDL.h>

#include <cstdint>
#include <string>
#include <vector>

#include "../common/voice.h"

namespace td {

// Playback devices on this PC (for the settings list).
std::vector<std::string> ListPlaybackDevices();
// The device the "auto" setting would pick (a virtual cable), or empty.
std::string FindVirtualCable();

class MicPlayer {
 public:
  ~MicPlayer() { Stop(); }
  // setting: "off", "auto" (first virtual cable found) or a device name.
  bool Start(const std::string& setting);
  void Stop();
  bool Active() const { return dev_ != 0; }
  const std::string& Device() const { return name_; }
  void Push(const uint8_t* opus, size_t len);
  // Plays a short two-note chime into the device (to check the cable end to end).
  static bool TestTone(const std::string& setting, std::string* device);

 private:
  SDL_AudioDeviceID dev_ = 0;
  VoiceDecoder dec_;
  std::string name_;
  std::vector<float> buf_;
};

}  // namespace td
