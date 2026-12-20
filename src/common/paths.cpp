#include "paths.h"

#include <windows.h>
#include <shlobj.h>

#include "util.h"

namespace td {

static std::string KnownDir(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::wstring base, dir;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) {
    base = p;
    CoTaskMemFree(p);
    dir = base + L"\\LuniRemoteDesk";
  } else {
    dir = Widen(ExeDir());
  }
  bool fresh = CreateDirectoryW(dir.c_str(), nullptr) != 0;
  // Carry settings over from the app's previous name (TailDesk).
  if (fresh && !base.empty()) {
    for (const wchar_t* f : {L"host.ini", L"client.ini"}) {
      std::wstring from = base + L"\\TailDesk\\" + f, to = dir + L"\\" + f;
      CopyFileW(from.c_str(), to.c_str(), TRUE);
    }
  }
  return Narrow(dir);
}

std::string AppDataDir() { return KnownDir(FOLDERID_RoamingAppData); }
std::string ProgramDataDir() { return KnownDir(FOLDERID_ProgramData); }

static std::wstring DesktopName(HDESK d) {
  wchar_t name[256] = {};
  DWORD needed = 0;
  GetUserObjectInformationW(d, UOI_NAME, name, sizeof(name), &needed);
  return name;
}

void FollowInputDesktop(bool force) {
  thread_local ULONGLONG last = 0;
  thread_local HDESK current = nullptr;
  ULONGLONG now = GetTickCount64();
  if (!force && now - last < 200) return;
  last = now;
  HDESK input = OpenInputDesktop(0, FALSE, GENERIC_ALL);
  if (!input) return;
  if (DesktopName(input) == DesktopName(GetThreadDesktop(GetCurrentThreadId()))) {
    CloseDesktop(input);
    return;
  }
  if (SetThreadDesktop(input)) {
    if (current) CloseDesktop(current);
    current = input;  // must stay open while it is the thread's desktop
    Log("desktop: switched to '%s'", Narrow(DesktopName(input)).c_str());
  } else {
    // Happens when this thread owns a window or hook; input then can't reach the login screen.
    thread_local ULONGLONG lastLog = 0;
    const DWORD err = GetLastError();
    if (now - lastLog > 5000) {
      lastLog = now;
      Log("desktop: could not follow to '%s' (error %lu); keyboard and mouse won't work there",
          Narrow(DesktopName(input)).c_str(), err);
    }
    CloseDesktop(input);
  }
}

bool InputDesktopIsSecure() {
  HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!input) return true;  // can't even open it: the login screen or a UAC prompt
  const bool secure = _wcsicmp(DesktopName(input).c_str(), L"Default") != 0;
  CloseDesktop(input);
  return secure;
}

bool IsRunningAsSystem() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
  BYTE buf[256];
  DWORD len = 0;
  bool system = false;
  if (GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &len)) {
    PSID sys = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &sys)) {
      system = EqualSid(((TOKEN_USER*)buf)->User.Sid, sys);
      FreeSid(sys);
    }
  }
  CloseHandle(tok);
  return system;
}

}  // namespace td
