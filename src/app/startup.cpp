#include "startup.h"

#include <windows.h>

#include "../common/tailscale.h"
#include "../common/util.h"
#include "../host/service.h"
#include "app.h"

namespace td {

static const wchar_t* kTaskName = L"LuniRemoteDesk";

static std::wstring Schtasks() {
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  return L"\"" + std::wstring(sys) + L"\\schtasks.exe\" ";
}

bool SignInTaskExists() {
  std::string out;
  unsigned long code = 1;
  RunHidden(Schtasks() + L"/Query /TN \"" + kTaskName + L"\"", out, 8000, &code);
  return code == 0;
}

bool CreateSignInTask(std::string* error) {
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  wchar_t user[256] = {}, domain[256] = {};
  GetEnvironmentVariableW(L"USERNAME", user, 256);
  GetEnvironmentVariableW(L"USERDOMAIN", domain, 256);
  std::wstring account = domain[0] ? std::wstring(domain) + L"\\" + user : std::wstring(user);
  // /IT = only when this user is signed in interactively (no password needed),
  // /RL HIGHEST = start elevated without a UAC prompt.
  std::wstring cmd = Schtasks() + L"/Create /F /TN \"" + kTaskName + L"\" /SC ONLOGON /RU \"" + account +
                     L"\" /IT /RL HIGHEST /TR \"\\\"" + exe + L"\\\" --tray\"";
  std::string out;
  unsigned long code = 1;
  RunHidden(cmd, out, 15000, &code);
  if (code != 0) {
    if (error) *error = "Could not create the sign-in task: " + out;
    return false;
  }
  Log("startup: sign-in task created for %s (starts in the notification area)", Narrow(account).c_str());
  return true;
}

bool DeleteSignInTask() {
  std::string out;
  unsigned long code = 1;
  RunHidden(Schtasks() + L"/Delete /F /TN \"" + kTaskName + L"\"", out, 8000, &code);
  return code == 0;
}

bool EnsureTailscaleUnattended(std::string* detail) {
  std::string out;
  if (TailscaleCommand(L"set --unattended=true", &out, 15000) && out.find("rror") == std::string::npos &&
      out.find("not defined") == std::string::npos) {
    Log("startup: Tailscale unattended mode on");
    return true;
  }
  // Older Tailscale versions only know the flag on `up`.
  out.clear();
  if (TailscaleCommand(L"up --unattended", &out, 20000) && out.find("rror") == std::string::npos) {
    Log("startup: Tailscale unattended mode on (via up)");
    return true;
  }
  if (detail) *detail = out;
  Log("startup: could not enable Tailscale unattended mode: %s", out.c_str());
  return false;
}

// ------------------------------------------------------------------ App glue

void App::RefreshStartupState() {
  startupService_ = ServiceInstalled();
  startupTask_ = SignInTaskExists();
}

void App::SetStartWithWindows(bool on) {
  startupMsg_.clear();
  if (on) {
    if (hostCfg_.Get("password_key").empty()) {
      startupMsg_ = "Set a host password first (Security tab): the service needs it to accept anyone.";
      startupMsgOk_ = false;
      return;
    }
    if (!ServiceInstalled()) {
      StopHosting();
      ReleaseHostRole();  // the service's host takes over
      if (InstallService(true) != 0) {
        startupMsg_ = "Could not install the background service.";
        startupMsgOk_ = false;
        ReloadHostConfig();
        if (AcquireHostRole()) StartHosting();
        RefreshStartupState();
        return;
      }
    }
    std::string detail;
    bool unattended = EnsureTailscaleUnattended(&detail);
    if (!SignInTaskExists()) CreateSignInTask(nullptr);
    startupMsgOk_ = unattended;
    startupMsg_ = unattended ? "Done. This PC is reachable from boot, even before anyone signs in."
                             : "Service installed, but Tailscale may disconnect at the login screen: open the "
                               "Tailscale tray menu and turn on \"Run unattended\".";
  } else {
    UninstallService(true);
    DeleteSignInTask();
    startupMsgOk_ = true;
    startupMsg_ = "LuniRemoteDesk no longer starts with Windows. Hosting runs while this window is open.";
  }
  ReloadHostConfig();
  if (!on && !HostOwnedElsewhere() && AcquireHostRole() && hostCfg_.GetBool("hosting_enabled", true)) StartHosting();
  RefreshStartupState();
}

bool App::SetOpenAtSignIn(bool on, std::string* error) {
  return on ? CreateSignInTask(error) : (DeleteSignInTask(), true);
}

}  // namespace td
