#include "file_receiver.h"

#include <initguid.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include <cstring>

#include "../common/paths.h"
#include "../common/util.h"

namespace td {

std::wstring UserDownloadsDir() {
  std::wstring out;
  HANDLE token = nullptr;
  if (IsRunningAsSystem()) WTSQueryUserToken(WTSGetActiveConsoleSessionId(), &token);
  PWSTR p = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, KF_FLAG_CREATE, token, &p)) && p) out = p;
  if (p) CoTaskMemFree(p);
  if (token) CloseHandle(token);
  if (out.empty()) {
    wchar_t pub[MAX_PATH];
    if (GetEnvironmentVariableW(L"PUBLIC", pub, MAX_PATH)) out = std::wstring(pub) + L"\\Downloads";
    else out = L"C:\\Users\\Public\\Downloads";
    CreateDirectoryW(out.c_str(), nullptr);
  }
  return out;
}

static std::wstring SafeName(const std::string& utf8) {
  std::wstring w = Widen(utf8);
  // Keep only the last path component and drop characters Windows forbids.
  size_t slash = w.find_last_of(L"\\/");
  if (slash != std::wstring::npos) w = w.substr(slash + 1);
  std::wstring out;
  for (wchar_t c : w) {
    if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) continue;
    out.push_back(c);
  }
  while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
  if (out.size() > 180) out = out.substr(0, 90) + out.substr(out.size() - 90);
  if (out.empty()) out = L"file";
  // Reserved device names (CON, NUL, COM1...) can't be file names.
  std::wstring stem = out.substr(0, out.find(L'.'));
  for (auto& c : stem) c = (wchar_t)towupper(c);
  for (const wchar_t* r : {L"CON", L"PRN", L"AUX", L"NUL"})
    if (stem == r) out = L"_" + out;
  if (stem.size() == 4 && (stem.substr(0, 3) == L"COM" || stem.substr(0, 3) == L"LPT") && iswdigit(stem[3]))
    out = L"_" + out;
  return out;
}

static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

void FileReceiver::Abort() {
  if (file_ == INVALID_HANDLE_VALUE) return;
  CloseHandle(file_);
  file_ = INVALID_HANDLE_VALUE;
  DeleteFileW(partPath_.c_str());
}

std::string FileReceiver::Begin(const std::vector<uint8_t>& msg, bool allowed, bool* done, bool* ok, uint32_t* id) {
  *done = *ok = false;
  if (msg.size() < 12) return {};
  Abort();
  uint64_t size;
  memcpy(id, msg.data(), 4);
  memcpy(&size, msg.data() + 4, 8);
  const std::string name((const char*)msg.data() + 12, msg.size() - 12);
  *done = true;  // every early return below is a failure report
  id_ = 0;
  if (!allowed) return "File transfer is turned off on the host.";
  const std::wstring dir = UserDownloadsDir();
  ULARGE_INTEGER freeBytes{};
  if (GetDiskFreeSpaceExW(dir.c_str(), &freeBytes, nullptr, nullptr) && freeBytes.QuadPart < size + (64ull << 20))
    return "Not enough free disk space on the host.";
  const std::wstring safe = SafeName(name);
  const size_t dot = safe.find_last_of(L'.');
  const std::wstring stem = dot == std::wstring::npos || dot == 0 ? safe : safe.substr(0, dot);
  const std::wstring ext = dot == std::wstring::npos || dot == 0 ? L"" : safe.substr(dot);
  finalPath_ = dir + L"\\" + safe;
  for (int n = 1; Exists(finalPath_) && n < 1000; ++n)
    finalPath_ = dir + L"\\" + stem + L" (" + std::to_wstring(n) + L")" + ext;
  partPath_ = finalPath_ + L".part";
  file_ = CreateFileW(partPath_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file_ == INVALID_HANDLE_VALUE) return "The host could not create the file in Downloads.";
  id_ = *id;
  expected_ = size;
  written_ = 0;
  *done = false;
  return {};
}

std::string FileReceiver::Data(const std::vector<uint8_t>& msg, bool* done, bool* ok, uint32_t* id) {
  *done = *ok = false;
  if (msg.size() < 4 || file_ == INVALID_HANDLE_VALUE) return {};
  memcpy(id, msg.data(), 4);
  if (*id != id_) return {};
  const DWORD n = (DWORD)(msg.size() - 4);
  DWORD wrote = 0;
  if (written_ + n > expected_ || !WriteFile(file_, msg.data() + 4, n, &wrote, nullptr) || wrote != n) {
    Abort();
    id_ = 0;
    *done = true;
    return "The host could not write the file (disk full?).";
  }
  written_ += n;
  return {};
}

std::string FileReceiver::End(const std::vector<uint8_t>& msg, bool* done, bool* ok, uint32_t* id) {
  *done = *ok = false;
  if (msg.size() < 5 || file_ == INVALID_HANDLE_VALUE) return {};
  memcpy(id, msg.data(), 4);
  if (*id != id_) return {};
  *done = true;
  id_ = 0;
  if (!msg[4] || written_ != expected_) {
    Abort();
    return msg[4] ? "The file arrived incomplete." : "Cancelled.";
  }
  CloseHandle(file_);
  file_ = INVALID_HANDLE_VALUE;
  if (!MoveFileExW(partPath_.c_str(), finalPath_.c_str(), 0)) {
    DeleteFileW(partPath_.c_str());
    return "The host could not save the file.";
  }
  *ok = true;
  Log("host: received file %s (%llu bytes)", Narrow(finalPath_).c_str(), (unsigned long long)written_);
  return Narrow(finalPath_);
}

}  // namespace td
