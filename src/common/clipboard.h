// Clipboard sync: watches the Windows clipboard and applies remote changes.
// Text travels as UTF-8, pictures as PNG (encoded with Windows' own WIC).
#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace td {

constexpr uint8_t kClipText = 1;
constexpr uint8_t kClipPng = 2;
constexpr size_t kClipMaxText = 4u * 1024 * 1024;
constexpr size_t kClipMaxImage = 48u * 1024 * 1024;

class ClipboardSync {
 public:
  // Called on the clipboard thread when the local clipboard changes.
  using OnChange = std::function<void(uint8_t format, std::vector<uint8_t>& data)>;
  ~ClipboardSync() { Stop(); }
  void Start(OnChange cb);
  void Stop();
  bool Running() const { return run_; }
  // Puts remote content on the local clipboard. Thread-safe.
  void SetRemote(uint8_t format, const uint8_t* data, size_t len);

 private:
  void Run();
  void ReadLocal();
  void Apply(uint8_t format, const std::vector<uint8_t>& data);
  std::thread th_;
  std::atomic<bool> run_{false};
  std::atomic<DWORD> tid_{0};
  HWND wnd_ = nullptr;
  OnChange cb_;
  std::mutex mu_;
  std::deque<std::pair<uint8_t, std::vector<uint8_t>>> pending_;
  DWORD lastSeq_ = 0, ownSeq_ = 0;
};

// Shared with tests/tools: 32-bit BGRA top-down pixels <-> PNG bytes.
bool EncodePng(const uint8_t* bgra, int w, int h, std::vector<uint8_t>& png);
bool DecodePng(const uint8_t* png, size_t len, std::vector<uint8_t>& bgra, int& w, int& h);

}  // namespace td
