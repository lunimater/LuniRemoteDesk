// Receives files a guest drops onto the stream window and saves them in the
// signed-in user's Downloads folder.
#pragma once
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace td {

class FileReceiver {
 public:
  ~FileReceiver() { Abort(); }
  // Each returns text for the guest when the transfer finished or failed
  // (empty while it is still going). `done`/`ok` report the outcome.
  std::string Begin(const std::vector<uint8_t>& msg, bool allowed, bool* done, bool* ok, uint32_t* id);
  std::string Data(const std::vector<uint8_t>& msg, bool* done, bool* ok, uint32_t* id);
  std::string End(const std::vector<uint8_t>& msg, bool* done, bool* ok, uint32_t* id);
  void Abort();

 private:
  HANDLE file_ = INVALID_HANDLE_VALUE;
  uint32_t id_ = 0;
  uint64_t expected_ = 0, written_ = 0;
  std::wstring partPath_, finalPath_;
};

// Downloads folder of the user signed in at the console (works as SYSTEM).
std::wstring UserDownloadsDir();

}  // namespace td
