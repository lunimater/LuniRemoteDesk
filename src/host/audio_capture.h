// Captures what the host is playing, resampled to 48 kHz stereo and encoded
// as Opus (10 ms frames) or raw PCM (5 ms frames).
//
// Preferred source: Windows 10 2004+ *process loopback* (every app except
// us). It taps app audio before the speaker mute, so the host's speakers can
// be muted during a session without silencing the stream. Fallback: classic
// loopback of the default playback device (which some drivers silence when
// the device is muted, so the host must not mute in that case).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

#include "../common/protocol.h"

namespace td {

class AudioCapture {
 public:
  // data/len = one encoded frame, samples = samples per channel.
  using Sink = std::function<void(AudioCodec codec, const uint8_t* data, size_t len, int samples)>;
  ~AudioCapture() { Stop(); }
  enum class Source { Pending, ProcessLoopback, DeviceLoopback, Failed };
  void Start(AudioCodec preferred, Sink sink, bool preferProcessLoopback = true);
  void Stop();
  Source GetSource() const { return source_; }
  // Waits up to `ms` for the capture source to be decided.
  Source WaitForSource(int ms) const;

 private:
  void Run(AudioCodec preferred, bool preferProcess);
  std::atomic<Source> source_{Source::Pending};
  std::thread th_;
  std::atomic<bool> run_{false};
  Sink sink_;
};

}  // namespace td
