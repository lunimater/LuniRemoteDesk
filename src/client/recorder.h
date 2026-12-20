// Saves a session to a Matroska (.mkv) file as it arrives: the video exactly as the host
// encoded it (no re-encoding, so it costs almost nothing) plus the Opus sound.
// MKV stays playable even if the app is closed in the middle of a recording.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct AVFormatContext;

namespace td {

class Recorder {
 public:
  ~Recorder() { Stop(); }
  // Recording starts with the next full frame after this call.
  void Start(const std::string& utf8Path);
  void Stop();
  bool Active();
  double Seconds();      // length recorded so far
  uint64_t Bytes();
  std::string Error();   // why it stopped by itself, if it did
  // codec: VideoCodec value (0 H.264, 1 H.265, 2 AV1). Called for every complete frame.
  void OnVideo(const uint8_t* data, size_t size, bool key, int codec, int width, int height);
  void OnAudio(const uint8_t* opus, size_t size);

 private:
  bool Open(const uint8_t* key, size_t size, int codec, int width, int height);
  void CloseLocked();
  std::mutex mu_;
  std::string path_, error_;
  AVFormatContext* fmt_ = nullptr;
  bool wanted_ = false, audioSeen_ = false;
  int codec_ = -1, width_ = 0, height_ = 0;
  uint64_t startUs_ = 0, bytes_ = 0;
  int64_t lastVideoPts_ = -1, lastAudioPts_ = -1;
};

// Opens a recording again and counts its video frames (used by the self-test). -1 if it can't be read.
int CountRecordedFrames(const std::string& utf8Path, int* width, int* height);

}  // namespace td
