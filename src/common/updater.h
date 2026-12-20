// Self-updater backed by GitHub Releases.
//
// Check:   GET api.github.com/repos/<owner>/<repo>/releases/latest
// Pick:    an asset named LuniRemoteDesk*.exe or *win64*.zip
// Verify:  SHA-256 from a "<asset>.sha256" or "SHA256SUMS" asset when published
// Apply:   rename the running files to *.old (Windows allows renaming a running
//          exe), move the new files in, relaunch. *.old files are removed on
//          the next start. If the folder needs admin rights, or the host
//          service must be restarted, an elevated copy applies the update.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace td {

const char* AppVersion();
// Returns <0, 0, >0 like strcmp. Accepts "v1.2.3", "1.2", "1.2.3-beta".
int CompareVersions(const std::string& a, const std::string& b);

enum class UpdateState { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };

struct UpdateInfo {
  UpdateState state = UpdateState::Idle;
  std::string latestVersion, notes, assetName, assetUrl, error, stagedDir, releaseUrl;
  uint64_t assetSize = 0, downloaded = 0;
  bool checksumVerified = false;
};

class Updater {
 public:
  ~Updater();
  void Check(const std::string& repo);   // async
  void Download();                        // async, after Available
  UpdateInfo Info();
  bool Busy() const { return busy_; }

 private:
  void Run(bool download);
  std::thread th_;
  std::atomic<bool> busy_{false};
  std::mutex mu_;
  UpdateInfo info_;
  std::string repo_;
};

// Moves every file from srcDir into the folder of the running exe.
// Returns 0 on success, or a Win32 error (ERROR_ACCESS_DENIED -> needs admin).
unsigned long ApplyUpdateFiles(const std::string& srcDir);
// Deletes leftover *.old files next to the exe. Call at startup.
void CleanupOldUpdateFiles();
// Starts the (new) exe without admin rights, even from an elevated process.
void LaunchAppUnelevated();
// Entry point for `--apply-update <dir>` (runs elevated).
int RunApplyUpdate(const std::string& dir);

}  // namespace td
