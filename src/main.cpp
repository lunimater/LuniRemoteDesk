// LuniRemoteDesk entry point.
//
//   LuniRemoteDesk.exe                      Open the app (connect, settings, hosting).
//   LuniRemoteDesk.exe --host               Headless host (autostart via Task Scheduler).
//   LuniRemoteDesk.exe --stop               Ask a running headless host to exit.
//   LuniRemoteDesk.exe --self-test          Host and connect to this PC itself; report in %APPDATA%\LuniRemoteDesk\selftest.txt.
//   LuniRemoteDesk.exe --install            Install to Program Files with a Start menu entry (admin).
//   LuniRemoteDesk.exe --uninstall          Remove everything the app set up in Windows (admin).
//   LuniRemoteDesk.exe --install-service    Install the SYSTEM service (admin).
//   LuniRemoteDesk.exe --uninstall-service  Remove it (admin).
//   LuniRemoteDesk.exe --service            Used by the Service Control Manager.
//   LuniRemoteDesk.exe --apply-update FILE  Install an update (used when admin rights are needed).
//   LuniRemoteDesk.exe --rollback           Go back to the previous version (same).
//   LuniRemoteDesk.exe --add-firewall-rule  Allow incoming UDP for this exe (admin).
#include <SDL.h>
#include <windows.h>
#include <shellapi.h>
#include <mmsystem.h>

#include <cstring>
#include <string>

#include "app/app.h"
#include "app/tray.h"
#include "host/default_mic.h"
#include "app/installer.h"
#include "app/selftest.h"
#include "app/updater.h"
#include "common/firewall.h"
#include "common/paths.h"
#include "common/util.h"
#include "version.h"
#include "host/host_server.h"
#include "host/service.h"

static int RunHeadlessHost(bool systemMode) {
  using namespace td;
  LogInit(HostLogPath());
  Log("headless host starting (%s)", systemMode ? "service/SYSTEM" : "user");
  SetLastError(0);
  HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\LuniRemoteDeskHost");
  if (!single || GetLastError() == ERROR_ALREADY_EXISTS) {
    Log("headless host: another LuniRemoteDesk host is already running in this session");
    return 1;
  }
  HANDLE stop = CreateEventW(nullptr, TRUE, FALSE,
                             systemMode ? L"Global\\LuniRemoteDeskHostStop" : L"Local\\LuniRemoteDeskHostStop");
  HostServer host;
  // Tailscale may still be starting at logon: keep retrying.
  while (!host.Start(HostConfigPath())) {
    if (WaitForSingleObject(stop, 10000) == WAIT_OBJECT_0) break;
  }
  WaitForSingleObject(stop, INFINITE);
  host.Stop();
  CloseHandle(stop);
  CloseHandle(single);
  return 0;
}

int main(int argc, char** argv) {
  // Desktop Duplication needs per-monitor DPI awareness for DuplicateOutput1.
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  timeBeginPeriod(1);
  bool host = false, system = false, updated = false, tray = false, shots = false;
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--host") == 0) host = true;
    if (strcmp(argv[i], "--system") == 0) system = true;
    if (strcmp(argv[i], "--service") == 0) return td::RunService();
    if (strcmp(argv[i], "--default-mic") == 0 && i + 3 < argc) {
      const std::wstring ids[3] = {td::Widen(argv[i + 1]), td::Widen(argv[i + 2]), td::Widen(argv[i + 3])};
      return td::RunDefaultMicHelper(ids);
    }
    if (strcmp(argv[i], "--updated") == 0) updated = true;
    if (strcmp(argv[i], "--screenshots") == 0) shots = true;
    if (strcmp(argv[i], "--tray") == 0) tray = true;  // start hidden in the notification area
    if (strcmp(argv[i], "--add-firewall-rule") == 0) return td::RunAddFirewallRule();
    if (strcmp(argv[i], "--rollback") == 0) return td::RunElevatedUpdate(L"", true);
    if (strcmp(argv[i], "--apply-update") == 0 && i + 1 < argc)
      return td::RunElevatedUpdate(td::Widen(argv[i + 1]), false);
    if (strcmp(argv[i], "--self-test") == 0) return td::RunSelfTest();
    if (strcmp(argv[i], "--install") == 0) return td::RunInstall();
    if (strcmp(argv[i], "--uninstall") == 0) return td::RunUninstall();
    if (strcmp(argv[i], "--post-install") == 0) {
      bool service = false, task = false;
      for (int j = i + 1; j < argc; ++j) {
        service |= strcmp(argv[j], "service") == 0;
        task |= strcmp(argv[j], "task") == 0;
      }
      return td::RunPostInstall(service, task);
    }
    if (strcmp(argv[i], "--install-service") == 0) return td::InstallService();
    if (strcmp(argv[i], "--uninstall-service") == 0) return td::UninstallService();
    if (strcmp(argv[i], "--stop") == 0) {
      HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\LuniRemoteDeskHostStop");
      if (e) {
        SetEvent(e);
        CloseHandle(e);
      }
      return 0;
    }
  }
  if (host) return RunHeadlessHost(system && td::IsRunningAsSystem());
  if (shots) {
    // Pictures of every page with example data, for the documentation (see App::SetDemoShots).
    td::App app;
    app.SetDemoShots(td::AppDataDir() + "\\screenshots");  // next to the logs
    return app.Run();
  }
  // One window per Windows session: a second launch just brings the first one forward.
  HANDLE ui = nullptr;
  for (int i = 0; i < (updated ? 30 : 1); ++i) {  // after an update the old copy may still be exiting
    SetLastError(0);
    ui = CreateMutexW(nullptr, TRUE, L"Local\\LuniRemoteDeskUI");
    if (ui && GetLastError() != ERROR_ALREADY_EXISTS) break;
    if (ui) CloseHandle(ui);
    ui = nullptr;
    Sleep(200);
  }
  if (!ui) {
    if (td::TrayIcon::AskRunningCopyToOpen()) return 0;  // it may be hidden in the tray
    if (HWND w = FindWindowW(nullptr, L"LuniRemoteDesk")) {
      ShowWindow(w, SW_RESTORE);
      SetForegroundWindow(w);
    }
    return 0;
  }
  // This copy runs from its own folder, but LuniRemoteDesk is also installed in Program Files.
  // Two copies lead to confusion: updates land in one while the background service keeps running
  // the other. So either bring the installed one up to date, or hand over to it.
  if (!tray && !td::IsInstalled() && td::InstallRegistered()) {
    const std::string installed = td::InstalledVersion();
    if (!installed.empty() && td::CompareVersions(LRD_VERSION_STRING, installed) > 0) {
      const std::wstring text = L"LuniRemoteDesk " + td::Widen(installed) + L" is installed on this PC, and this copy is newer (" +
                                td::Widen(LRD_VERSION_STRING) + L").\n\nUpdate the installed one now? (Recommended: the background "
                                L"host service runs the installed copy.)\n\nNo keeps using this separate copy.";
      if (MessageBoxW(nullptr, text.c_str(), L"LuniRemoteDesk", MB_ICONQUESTION | MB_YESNO | MB_SETFOREGROUND) == IDYES) {
        CloseHandle(ui);
        return td::RunInstall();
      }
    } else if (!installed.empty()) {
      CloseHandle(ui);
      Sleep(100);
      ShellExecuteW(nullptr, L"open", td::InstalledExePath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      return 0;
    }
  }
  td::App app;
  app.SetJustUpdated(updated);
  app.SetStartHidden(tray);
  return app.Run();
}
