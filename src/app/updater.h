// Local updates: install a new LuniRemoteDesk.exe (or a release .zip) from a
// file on this PC or from an "update folder" (e.g. a network share), with
// one-step rollback. No internet server is involved.
//
// Windows lets a running .exe be renamed but not overwritten, so an update:
//   1. copies the new exe next to us as LuniRemoteDesk.exe.new
//   2. renames the running exe to LuniRemoteDesk.exe.old (kept for rollback)
//   3. renames .new to LuniRemoteDesk.exe and relaunches it
// If the install folder needs admin rights (e.g. Program Files), the same
// steps run in an elevated copy via --apply-update.
#pragma once
#include <string>

namespace td {

struct UpdateCandidate {
  bool valid = false;
  std::string error;
  std::wstring sourcePath;  // what the user picked (.exe or .zip)
  std::wstring exePath;     // the exe to install (extracted if from a zip)
  std::string version;      // e.g. "0.3.0"
  int compare = 0;          // >0 newer than running, 0 same, <0 older
};

std::string CurrentVersion();
std::string FileVersion(const std::wstring& exe);  // "" if not a LuniRemoteDesk exe
int CompareVersions(const std::string& a, const std::string& b);

// Opens the Windows file picker. Returns "" if cancelled.
std::wstring PickUpdateFile();
// Validates an .exe or extracts a .zip and finds the exe inside.
UpdateCandidate InspectUpdate(const std::wstring& path);
// Newest valid update in a folder (looks at *.exe and *.zip).
UpdateCandidate FindUpdateInFolder(const std::string& folder);

// Online check: the latest release of a GitHub repository ("owner/name").
// Returns its version and the download address of its Windows .zip.
struct OnlineRelease {
  std::string version, url, error;
};
OnlineRelease CheckGitHubRelease(const std::string& repo);
// Downloads that .zip (github.com addresses only) and inspects it like a local file.
UpdateCandidate DownloadUpdate(const std::string& url);

enum class ApplyResult { Ok, NeedsElevation, Failed };
ApplyResult ApplyUpdate(const std::wstring& newExe, std::string& error);

bool CanRollback(std::string* oldVersion);
ApplyResult Rollback(std::string& error);

// Restarts the host service if installed (so it runs the new binary) and
// launches the installed exe. Call after ApplyUpdate/Rollback succeeds.
void FinishUpdateAndRelaunch(const wchar_t* extraArgs);

// Entry point for `--apply-update <path>` / `--rollback` in an elevated copy.
int RunElevatedUpdate(const std::wstring& path, bool rollback);

}  // namespace td
