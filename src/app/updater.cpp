#include "updater.h"

#include <windows.h>
#include <commdlg.h>
#include <winhttp.h>

#include <cstdio>
#include <vector>

#include "../common/firewall.h"
#include "../common/util.h"
#include "../host/service.h"
#include "../version.h"

namespace td {

static std::wstring SelfPath() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return std::wstring(buf, n);
}

std::string CurrentVersion() { return LRD_VERSION_STRING; }

std::string FileVersion(const std::wstring& exe) {
  DWORD dummy = 0;
  DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
  if (!size) return {};
  std::vector<uint8_t> data(size);
  if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return {};
  wchar_t* product = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(data.data(), L"\\StringFileInfo\\040904b0\\ProductName", (void**)&product, &len) ||
      !product || Narrow(product) != LRD_PRODUCT_NAME)
    return {};
  VS_FIXEDFILEINFO* fi = nullptr;
  if (!VerQueryValueW(data.data(), L"\\", (void**)&fi, &len) || !fi) return {};
  char v[64];
  snprintf(v, sizeof(v), "%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
           HIWORD(fi->dwFileVersionLS));
  return v;
}

int CompareVersions(const std::string& a, const std::string& b) {
  int x[3] = {}, y[3] = {};
  sscanf(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; ++i)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

std::wstring PickUpdateFile() {
  wchar_t file[MAX_PATH] = {};
  OPENFILENAMEW ofn{sizeof(ofn)};
  ofn.lpstrFilter = L"LuniRemoteDesk update (*.exe;*.zip)\0*.exe;*.zip\0All files\0*.*\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrTitle = L"Choose a LuniRemoteDesk update";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  return GetOpenFileNameW(&ofn) ? file : L"";
}

static bool EndsWithI(const std::wstring& s, const wchar_t* suffix) {
  size_t n = wcslen(suffix);
  return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, suffix) == 0;
}

// Finds a LuniRemoteDesk exe anywhere under dir (release zips have a subfolder).
static std::wstring FindExe(const std::wstring& dir, int depth = 0) {
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return {};
  std::wstring found;
  do {
    std::wstring name = fd.cFileName;
    if (name == L"." || name == L"..") continue;
    std::wstring full = dir + L"\\" + name;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (depth < 3) found = FindExe(full, depth + 1);
    } else if (EndsWithI(name, L".exe") && !FileVersion(full).empty()) {
      found = full;
    }
  } while (found.empty() && FindNextFileW(h, &fd));
  FindClose(h);
  return found;
}

static bool ExtractZip(const std::wstring& zip, const std::wstring& dir) {
  // tar.exe ships with Windows 10 1803+ and understands .zip files.
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + zip + L"\" -C \"" + dir + L"\"";
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return false;
  WaitForSingleObject(pi.hProcess, 60000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code == 0;
}

UpdateCandidate InspectUpdate(const std::wstring& path) {
  UpdateCandidate c;
  c.sourcePath = path;
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    c.error = "File not found.";
    return c;
  }
  if (EndsWithI(path, L".zip")) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"LuniRemoteDesk-update-" + std::to_wstring(GetTickCount64());
    CreateDirectoryW(dir.c_str(), nullptr);
    if (!ExtractZip(path, dir)) {
      c.error = "Could not extract the .zip file.";
      return c;
    }
    c.exePath = FindExe(dir);
    if (c.exePath.empty()) {
      c.error = "No LuniRemoteDesk.exe found inside the .zip.";
      return c;
    }
  } else if (EndsWithI(path, L".exe")) {
    c.exePath = path;
  } else {
    c.error = "Choose a LuniRemoteDesk .exe or .zip file.";
    return c;
  }
  if (_wcsicmp(c.exePath.c_str(), SelfPath().c_str()) == 0) {
    c.error = "That is the copy that's already running.";
    return c;
  }
  c.version = FileVersion(c.exePath);
  if (c.version.empty()) {
    c.error = "This file isn't a LuniRemoteDesk build (product name doesn't match).";
    return c;
  }
  c.compare = CompareVersions(c.version, CurrentVersion());
  c.valid = true;
  return c;
}

UpdateCandidate FindUpdateInFolder(const std::string& folder) {
  UpdateCandidate best;
  best.error = "No LuniRemoteDesk update found in that folder.";
  if (folder.empty()) {
    best.error = "No update folder set.";
    return best;
  }
  std::wstring dir = Widen(folder);
  for (const wchar_t* pattern : {L"\\*.exe", L"\\*.zip"}) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) continue;
    do {
      UpdateCandidate c = InspectUpdate(dir + L"\\" + fd.cFileName);
      if (c.valid && (!best.valid || CompareVersions(c.version, best.version) > 0)) best = c;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  return best;
}

// ---- online check (GitHub releases) ----
// HTTPS GET. If `file` is set the body is written there, otherwise returned in `body`.
static bool HttpsGet(const std::wstring& host, const std::wstring& path, std::string* body, HANDLE file, std::string& error,
                     size_t maxBytes) {
  bool ok = false;
  HINTERNET ses = WinHttpOpen(L"LuniRemoteDesk/" LRD_VERSION_STRING, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
  HINTERNET con = ses ? WinHttpConnect(ses, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
  HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE)
                      : nullptr;
  if (req) {
    WinHttpSetTimeouts(req, 8000, 8000, 15000, 30000);
    const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
    if (WinHttpSendRequest(req, headers, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
      DWORD status = 0, len = sizeof(status);
      WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &len, nullptr);
      if (status == 200) {
        size_t total = 0;
        ok = true;
        for (;;) {
          char buf[16384];
          DWORD got = 0;
          if (!WinHttpReadData(req, buf, sizeof(buf), &got)) { ok = false; error = "The download was interrupted."; break; }
          if (!got) break;
          total += got;
          if (total > maxBytes) { ok = false; error = "The download is larger than expected."; break; }
          if (file) {
            DWORD wr = 0;
            if (!WriteFile(file, buf, got, &wr, nullptr) || wr != got) { ok = false; error = "Could not save the download."; break; }
          } else {
            body->append(buf, got);
          }
        }
      } else if (status == 404) {
        error = "Nothing found there (check the repository name, and that it has a published release).";
      } else if (status == 403 || status == 429) {
        error = "GitHub is limiting requests right now. Try again later.";
      } else {
        error = "GitHub answered with status " + std::to_string(status) + ".";
      }
    } else {
      error = "Could not reach GitHub (error " + std::to_string(GetLastError()) + ").";
    }
  } else {
    error = "Could not start the request.";
  }
  if (req) WinHttpCloseHandle(req);
  if (con) WinHttpCloseHandle(con);
  if (ses) WinHttpCloseHandle(ses);
  return ok;
}

// Value of "key": "..." after position `from` in a JSON text (enough for GitHub's flat fields).
static std::string JsonString(const std::string& j, const std::string& key, size_t from = 0, size_t* at = nullptr) {
  const std::string k = "\"" + key + "\"";
  size_t p = j.find(k, from);
  if (p == std::string::npos) return {};
  p = j.find(':', p + k.size());
  if (p == std::string::npos) return {};
  p = j.find('"', p);
  if (p == std::string::npos) return {};
  std::string out;
  for (size_t i = p + 1; i < j.size() && j[i] != '"'; ++i) {
    if (j[i] == '\\' && i + 1 < j.size()) ++i;
    out.push_back(j[i]);
  }
  if (at) *at = p;
  return out;
}

static bool ValidRepo(const std::string& repo) {
  int slashes = 0;
  if (repo.empty() || repo.size() > 100 || repo.front() == '/' || repo.back() == '/') return false;
  for (char c : repo) {
    if (c == '/') ++slashes;
    else if (!isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.') return false;
  }
  return slashes == 1 && repo.find("..") == std::string::npos;
}

OnlineRelease CheckGitHubRelease(const std::string& repo) {
  OnlineRelease r;
  if (!ValidRepo(repo)) {
    r.error = "Write the repository as owner/name, for example yourname/LuniRemoteDesk.";
    return r;
  }
  std::string body;
  if (!HttpsGet(L"api.github.com", L"/repos/" + Widen(repo) + L"/releases/latest", &body, nullptr, r.error, 4u << 20)) return r;
  std::string tag = JsonString(body, "tag_name");
  while (!tag.empty() && !isdigit((unsigned char)tag[0])) tag.erase(0, 1);  // "v0.9.9" -> "0.9.9"
  if (tag.empty()) {
    r.error = "The latest release has no version tag.";
    return r;
  }
  r.version = tag;
  // The Windows package: prefer "...win64.zip", otherwise any .zip of the release.
  std::string any;
  for (size_t at = 0;;) {
    size_t found = 0;
    const std::string url = JsonString(body, "browser_download_url", at, &found);
    if (url.empty()) break;
    at = found + 1;
    if (url.size() < 4 || _stricmp(url.c_str() + url.size() - 4, ".zip") != 0) continue;
    if (any.empty()) any = url;
    if (url.find("win64") != std::string::npos) { r.url = url; break; }
  }
  if (r.url.empty()) r.url = any;
  if (r.url.empty()) r.error = "Release " + tag + " has no .zip attached.";
  return r;
}

UpdateCandidate DownloadUpdate(const std::string& url) {
  UpdateCandidate c;
  const std::string prefix = "https://github.com/";
  if (url.compare(0, prefix.size(), prefix) != 0 || url.find_first_of(" \"<>\\") != std::string::npos) {
    c.error = "The release points somewhere other than github.com; not downloading it.";
    return c;
  }
  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  const std::wstring dest = std::wstring(tmp) + L"LuniRemoteDesk-download-" + std::to_wstring(GetTickCount64()) + L".zip";
  HANDLE f = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) {
    c.error = "Could not create a temporary file for the download.";
    return c;
  }
  const bool ok = HttpsGet(L"github.com", Widen(url.substr(prefix.size() - 1)), nullptr, f, c.error, 200u << 20);
  CloseHandle(f);
  if (!ok) {
    DeleteFileW(dest.c_str());
    return c;
  }
  c = InspectUpdate(dest);
  return c;
}

// Makes sure nothing is left at `path`. A file that Windows won't delete
// (still in use) can still be renamed, so it is moved aside instead.
static void ClearPath(const std::wstring& path) {
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  if (DeleteFileW(path.c_str())) return;
  const std::wstring aside = path + L"." + std::to_wstring(GetTickCount64()) + L".stale";
  if (MoveFileExW(path.c_str(), aside.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    Log("update: %s is in use; moved it aside", Narrow(path).c_str());
    MoveFileExW(aside.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);  // Windows deletes it at the next restart
  }
}

// Removes files moved aside by earlier updates, once nothing uses them any more.
static void DeleteStale(const std::wstring& self) {
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((self + L".*.stale").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  const std::wstring dir = self.substr(0, self.find_last_of(L'\\') + 1);
  do {
    DeleteFileW((dir + fd.cFileName).c_str());
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}

static std::string WhyDenied(const char* step, DWORD e) {
  if (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION)
    return std::string("Windows refused to ") + step + " (error " + std::to_string(e) +
           "). Usually an antivirus or Windows Security's \"Controlled folder access\" is protecting this folder. "
           "Allow LuniRemoteDesk there, or move the LuniRemoteDesk folder somewhere else (for example C:\\LuniRemoteDesk), "
           "and try again.";
  return std::string("Could not ") + step + " (error " + std::to_string(e) + ").";
}

static ApplyResult SwapIn(const std::wstring& replacement, bool keepReplacement, std::string& error) {
  const std::wstring self = SelfPath();
  const std::wstring staged = self + L".new", old = self + L".old", hold = self + L".swap";
  const bool elevated = IsElevated();
  DeleteStale(self);
  // Leftovers from an interrupted update, or an old version that something still runs, must not block this one.
  ClearPath(staged);
  ClearPath(hold);
  // Stage the new binary next to us first so the final swap is two renames.
  if (!CopyFileW(replacement.c_str(), staged.c_str(), FALSE)) {
    DWORD e = GetLastError();
    if (e == ERROR_ACCESS_DENIED && !elevated) return ApplyResult::NeedsElevation;
    error = WhyDenied("write the update into the app's folder", e);
    return ApplyResult::Failed;
  }
  // For rollback the replacement *is* .old: park it so the running exe can take its place.
  if (keepReplacement) MoveFileExW(old.c_str(), hold.c_str(), MOVEFILE_REPLACE_EXISTING);
  else ClearPath(old);
  if (!MoveFileExW(self.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DWORD e = GetLastError();
    DeleteFileW(staged.c_str());
    if (keepReplacement) MoveFileExW(hold.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (e == ERROR_ACCESS_DENIED && !elevated) return ApplyResult::NeedsElevation;
    error = WhyDenied("move the running version aside", e);
    return ApplyResult::Failed;
  }
  if (!MoveFileExW(staged.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DWORD e = GetLastError();
    MoveFileExW(old.c_str(), self.c_str(), MOVEFILE_REPLACE_EXISTING);  // undo
    if (keepReplacement) MoveFileExW(hold.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    error = WhyDenied("put the update in place", e) + " Nothing was changed.";
    return ApplyResult::Failed;
  }
  DeleteFileW(hold.c_str());
  Log("update: installed %s over %s", Narrow(replacement).c_str(), Narrow(self).c_str());
  return ApplyResult::Ok;
}

ApplyResult ApplyUpdate(const std::wstring& newExe, std::string& error) {
  if (FileVersion(newExe).empty()) {
    error = "Not a LuniRemoteDesk build.";
    return ApplyResult::Failed;
  }
  return SwapIn(newExe, false, error);
}

bool CanRollback(std::string* oldVersion) {
  std::string v = FileVersion(SelfPath() + L".old");
  if (oldVersion) *oldVersion = v;
  return !v.empty();
}

ApplyResult Rollback(std::string& error) {
  if (!CanRollback(nullptr)) {
    error = "No previous version to roll back to.";
    return ApplyResult::Failed;
  }
  // SwapIn copies .old -> .new, moves running -> .old, .new -> running:
  // afterwards .old holds the version we rolled back from.
  return SwapIn(SelfPath() + L".old", true, error);
}

void FinishUpdateAndRelaunch(const wchar_t* extraArgs) {
  if (ServiceInstalled()) {
    if (IsElevated())
      RestartService();
    else
      Log("update: restart the LuniRemoteDeskHost service (as admin) to use the new version for hosting");
  }
  std::wstring cmd = L"\"" + SelfPath() + L"\"";
  if (extraArgs) cmd += std::wstring(L" ") + extraArgs;
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}

int RunElevatedUpdate(const std::wstring& path, bool rollback) {
  std::string err;
  ApplyResult r = rollback ? Rollback(err) : ApplyUpdate(path, err);
  if (r != ApplyResult::Ok) {
    if (err.empty()) err = "Access denied even as administrator.";
    MessageBoxW(nullptr, Widen(err).c_str(), L"LuniRemoteDesk update", MB_ICONERROR);
    return 1;
  }
  // Elevated anyway: make sure the firewall rule still matches this exe.
  AddFirewallRule(nullptr);
  FinishUpdateAndRelaunch(L"--updated");
  return 0;
}

}  // namespace td
