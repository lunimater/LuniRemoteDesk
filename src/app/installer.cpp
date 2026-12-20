#include "installer.h"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>

#include <cstdio>
#include <string>

#include "../common/firewall.h"
#include "../common/paths.h"
#include "../common/tailscale.h"
#include "../common/util.h"
#include "../host/service.h"
#include "../version.h"
#include "startup.h"
#include "tray.h"

namespace td {

namespace {
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\LuniRemoteDesk";

std::wstring SelfPath() {
  wchar_t buf[MAX_PATH];
  return std::wstring(buf, GetModuleFileNameW(nullptr, buf, MAX_PATH));
}

std::wstring Known(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::wstring out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
  CoTaskMemFree(p);
  return out;
}

std::wstring InstallDir() { return Known(FOLDERID_ProgramFiles) + L"\\LuniRemoteDesk"; }
std::wstring InstalledExe() { return InstallDir() + L"\\LuniRemoteDesk.exe"; }
std::wstring ShortcutPath() { return Known(FOLDERID_CommonPrograms) + L"\\LuniRemoteDesk.lnk"; }

bool SamePath(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

void Message(const std::wstring& text, UINT icon) { MessageBoxW(nullptr, text.c_str(), L"LuniRemoteDesk", icon | MB_SETFOREGROUND); }

bool CreateShortcut(const std::wstring& target, const std::wstring& lnk) {
  const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  bool ok = false;
  IShellLinkW* link = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&link))) {
    link->SetPath(target.c_str());
    link->SetDescription(L"Remote desktop over Tailscale");
    link->SetIconLocation(target.c_str(), 0);
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&file))) {
      ok = SUCCEEDED(file->Save(lnk.c_str(), TRUE));
      file->Release();
    }
    link->Release();
  }
  if (SUCCEEDED(init)) CoUninitialize();
  return ok;
}

void SetReg(HKEY k, const wchar_t* name, const std::wstring& v) {
  RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}
void SetReg(HKEY k, const wchar_t* name, DWORD v) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v)); }

void StopRunningCopies() {
  TrayIcon::AskRunningCopyToQuit();
  for (const wchar_t* name : {L"Local\\LuniRemoteDeskHostStop", L"Global\\LuniRemoteDeskHostStop"})
    if (HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, name)) {
      SetEvent(e);
      CloseHandle(e);
    }
}

void Launch(const std::wstring& exe, const std::wstring& args, bool wait) {
  std::wstring cmd = L"\"" + exe + L"\"" + (args.empty() ? L"" : L" " + args);
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
  if (wait) WaitForSingleObject(pi.hProcess, 60000);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
}

// Deletes a folder's contents and the folder. Only ever called with the app's own data or install folders.
void RemoveTree(const std::wstring& dir) {
  if (dir.size() < 8 || dir.find(L"LuniRemoteDesk") == std::wstring::npos) return;  // never anything else
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
      const std::wstring p = dir + L"\\" + fd.cFileName;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        RemoveTree(p);
      } else {
        SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(p.c_str())) MoveFileExW(p.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);  // in use: gone at next restart
      }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  if (!RemoveDirectoryW(dir.c_str())) MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}
}  // namespace

bool IsInstalled() { return SamePath(SelfPath(), InstalledExe()); }

bool InstallRegistered() {
  HKEY k;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return false;
  RegCloseKey(k);
  return GetFileAttributesW(InstalledExe().c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring InstalledExePath() { return InstalledExe(); }

std::string InstalledVersion() {
  const std::wstring exe = InstalledExe();
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &handle);
  if (!size) return {};
  std::string buf(size, '\0');
  VS_FIXEDFILEINFO* info = nullptr;
  UINT len = 0;
  if (!GetFileVersionInfoW(exe.c_str(), 0, size, buf.data()) || !VerQueryValueW(buf.data(), L"\\", (void**)&info, &len) || !info) return {};
  return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
         std::to_string(HIWORD(info->dwFileVersionLS));
}

int RunInstall() {
  if (IsInstalled()) {
    Message(L"LuniRemoteDesk is already installed, and this is the installed copy.", MB_ICONINFORMATION);
    return 0;
  }
  if (!IsElevated()) {
    Message(L"Installing needs administrator rights.", MB_ICONERROR);
    return 1;
  }
  const std::wstring dir = InstallDir(), exe = InstalledExe();
  // What this copy had set up in Windows moves over to the installed copy.
  const bool hadService = ServiceInstalled(), hadTask = SignInTaskExists();
  StopRunningCopies();
  if (hadService) UninstallService(true);
  if (hadTask) DeleteSignInTask();
  CreateDirectoryW(dir.c_str(), nullptr);
  // An older installed copy may still be closing; a running exe can't be overwritten but can be renamed.
  bool copied = false;
  for (int i = 0; i < 20 && !copied; ++i) {
    copied = CopyFileW(SelfPath().c_str(), exe.c_str(), FALSE) != 0;
    if (!copied) {
      const std::wstring aside = exe + L"." + std::to_wstring(GetTickCount64()) + L".stale";
      if (MoveFileExW(exe.c_str(), aside.c_str(), MOVEFILE_REPLACE_EXISTING))
        MoveFileExW(aside.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
      else
        Sleep(250);
    }
  }
  if (!copied) {
    Message(L"Could not copy LuniRemoteDesk to\n" + dir + L"\n(error " + std::to_wstring(GetLastError()) +
                L"). Nothing was installed.",
            MB_ICONERROR);
    if (hadService) InstallService(true);  // put back what was there
    if (hadTask) CreateSignInTask(nullptr);
    return 1;
  }
  Log("install: copied to %s", Narrow(exe).c_str());
  std::wstring args = L"--post-install";
  if (hadService) args += L" service";
  if (hadTask) args += L" task";
  Launch(exe, args, false);
  return 0;
}

int RunPostInstall(bool service, bool task) {
  const std::wstring exe = SelfPath();
  CreateShortcut(exe, ShortcutPath());
  HKEY k;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &k, nullptr) ==
      ERROR_SUCCESS) {
    SetReg(k, L"DisplayName", L"LuniRemoteDesk");
    SetReg(k, L"DisplayVersion", Widen(LRD_VERSION_STRING));
    SetReg(k, L"Publisher", L"LuniRemoteDesk project");
    SetReg(k, L"DisplayIcon", exe);
    SetReg(k, L"InstallLocation", InstallDir());
    SetReg(k, L"UninstallString", L"\"" + exe + L"\" --uninstall");
    SetReg(k, L"NoModify", (DWORD)1);
    SetReg(k, L"NoRepair", (DWORD)1);
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &fa)) SetReg(k, L"EstimatedSize", (DWORD)(fa.nFileSizeLow / 1024));
    RegCloseKey(k);
  }
  AddFirewallRule(nullptr);
  if (service) InstallService(true);
  if (task) CreateSignInTask(nullptr);
  Log("install: registered version %s (service %d, sign-in task %d)", LRD_VERSION_STRING, (int)service, (int)task);
  Message(L"LuniRemoteDesk is installed.\n\nYou'll find it in the Start menu, and under Installed apps in Windows "
          L"Settings if you ever want to remove it. The copy you started from is no longer needed.",
          MB_ICONINFORMATION);
  Launch(exe, L"", false);
  return 0;
}

int RunUninstall() {
  if (!IsElevated()) {
    Message(L"Uninstalling needs administrator rights.", MB_ICONERROR);
    return 1;
  }
  if (MessageBoxW(nullptr,
                  L"Remove LuniRemoteDesk from this PC?\n\nThis stops hosting and removes the background service, the "
                  L"start-with-Windows entry, the firewall rule and the Start menu entry.",
                  L"Uninstall LuniRemoteDesk", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2 | MB_SETFOREGROUND) != IDYES)
    return 0;
  const bool settings = MessageBoxW(nullptr,
                                    L"Also delete your settings, saved passwords and logs?\n\nChoose No to keep them "
                                    L"for a later reinstall.",
                                    L"Uninstall LuniRemoteDesk", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
  StopRunningCopies();
  if (ServiceInstalled()) UninstallService(true);
  DeleteSignInTask();
  RemoveFirewallRule();
  // Phone access is published through Tailscale; take that down too (only if this app had switched it on).
  {
    std::string cfg;
    if (FILE* f = _wfopen(Widen(HostConfigPath()).c_str(), L"rb")) {
      char b[8192];
      size_t n;
      while ((n = fread(b, 1, sizeof(b), f)) > 0) cfg.append(b, n);
      fclose(f);
    }
    if (cfg.find("web_access=1") != std::string::npos) {
      std::string out;
      TailscaleCommand(L"serve --https=443 off", &out, 8000);
    }
  }
  DeleteFileW(ShortcutPath().c_str());
  RegDeleteKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, KEY_WOW64_64KEY, 0);
  if (settings) {
    RemoveTree(Widen(AppDataDir()));
    RemoveTree(Widen(ProgramDataDir()));
  }
  const bool installed = IsInstalled();
  Message(installed ? L"LuniRemoteDesk has been removed."
                    : L"LuniRemoteDesk has been removed from Windows.\n\nThis copy was running from its own folder; "
                      L"delete that folder to finish.",
          MB_ICONINFORMATION);
  if (installed) {
    // A program can't delete itself while it runs: hand the last step to a command that waits for us to exit.
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(sys) + L"\\cmd.exe\" /c ping -n 3 127.0.0.1 >nul & rmdir /s /q \"" + InstallDir() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, sys, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
  }
  return 0;
}

}  // namespace td
