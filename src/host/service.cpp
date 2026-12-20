#include "service.h"

#include <windows.h>
#include <shellapi.h>
#include <wtsapi32.h>

#include "../common/config.h"
#include "../common/firewall.h"
#include "../common/paths.h"
#include "../common/util.h"

namespace td {

static const wchar_t* kServiceName = L"LuniRemoteDeskHost";

static std::wstring ExePath() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return std::wstring(buf, n);
}

bool ServiceInstalled() {
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return false;
  SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
  bool ok = s != nullptr;
  if (s) CloseServiceHandle(s);
  CloseServiceHandle(scm);
  return ok;
}

bool ServiceRunning() {
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return false;
  SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_QUERY_STATUS);
  bool running = false;
  if (s) {
    SERVICE_STATUS st{};
    running = QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
    CloseServiceHandle(s);
  }
  CloseServiceHandle(scm);
  return running;
}

std::string HostConfigPath() {
  if (IsRunningAsSystem() || ServiceInstalled()) return ProgramDataDir() + "\\host.ini";
  return AppDataDir() + "\\host.ini";
}

std::string HostLogPath() {
  if (IsRunningAsSystem()) return ProgramDataDir() + "\\host.log";
  return AppDataDir() + "\\luniremotedesk.log";
}

bool IsElevated() {
  HANDLE tok = nullptr;
  TOKEN_ELEVATION e{};
  DWORD len = 0;
  bool r = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) &&
           GetTokenInformation(tok, TokenElevation, &e, sizeof(e), &len) && e.TokenIsElevated;
  if (tok) CloseHandle(tok);
  return r;
}

bool RunElevated(const wchar_t* args) {
  std::wstring exe = ExePath();
  // Returns false if the user cancels the UAC prompt.
  return (INT_PTR)ShellExecuteW(nullptr, L"runas", exe.c_str(), args, nullptr, SW_SHOWNORMAL) > 32;
}

static bool gQuiet = false;
static void Msg(const std::wstring& text, bool error) {
  if (gQuiet) {
    Log("service: %s", Narrow(text).c_str());
    return;
  }
  MessageBoxW(nullptr, text.c_str(), L"LuniRemoteDesk", MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION));
}

int InstallService(bool quiet) {
  gQuiet = quiet;
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (!scm) {
    Msg(L"Installing the service needs administrator rights. Right-click and \"Run as administrator\".", true);
    return 1;
  }
  // Carry the user's host settings (incl. password hash) over to ProgramData.
  // Overwrite a ProgramData copy that has no password yet, or the service could
  // never start hosting.
  std::wstring dst = Widen(ProgramDataDir() + "\\host.ini");
  std::wstring src = Widen(AppDataDir() + "\\host.ini");
  {
    Config d, s;
    bool dstExists = GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (dstExists) d.Load(Narrow(dst), kHostDefaults);
    s.Load(Narrow(src), kHostDefaults);
    if (!dstExists || (d.Get("password_key").empty() && !s.Get("password_key").empty()))
      CopyFileW(src.c_str(), dst.c_str(), FALSE);
  }

  std::wstring cmd = L"\"" + ExePath() + L"\" --service";
  SC_HANDLE s = CreateServiceW(scm, kServiceName, L"LuniRemoteDesk Host", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                               SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, cmd.c_str(), nullptr, nullptr, nullptr,
                               nullptr, nullptr);
  if (!s && GetLastError() == ERROR_SERVICE_EXISTS) {
    s = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
    if (s)
      ChangeServiceConfigW(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, cmd.c_str(), nullptr,
                           nullptr, nullptr, nullptr, nullptr, nullptr);
  }
  if (!s) {
    Msg(L"CreateService failed (error " + std::to_wstring(GetLastError()) + L").", true);
    CloseServiceHandle(scm);
    return 1;
  }
  SERVICE_DESCRIPTIONW desc{(LPWSTR)L"Lets LuniRemoteDesk guests see and control this PC, including the lock screen."};
  ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &desc);
  SC_ACTION actions[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 30000}};
  SERVICE_FAILURE_ACTIONSW fa{86400, nullptr, nullptr, 3, actions};
  ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
  AddFirewallRule(nullptr);  // we're elevated here anyway
  StartServiceW(s, 0, nullptr);
  CloseServiceHandle(s);
  CloseServiceHandle(scm);
  Msg(L"LuniRemoteDesk Host service installed and started.\n\nHost settings now live in " + dst +
          L"\nOpen LuniRemoteDesk as administrator to change them.",
      false);
  return 0;
}

static bool StopService(SC_HANDLE s) {
  SERVICE_STATUS st{};
  ControlService(s, SERVICE_CONTROL_STOP, &st);
  for (int i = 0; i < 50; ++i) {
    if (QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_STOPPED) return true;
    Sleep(200);
  }
  return false;
}

int UninstallService(bool quiet) {
  gQuiet = quiet;
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (!scm) {
    Msg(L"Removing the service needs administrator rights.", true);
    return 1;
  }
  SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
  if (s) {
    StopService(s);
    DeleteService(s);
    CloseServiceHandle(s);
  }
  CloseServiceHandle(scm);
  Msg(L"LuniRemoteDesk Host service removed.", false);
  return 0;
}

bool RestartService() {
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return false;
  SC_HANDLE s = OpenServiceW(scm, kServiceName, SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS);
  bool ok = false;
  if (s) {
    StopService(s);
    ok = StartServiceW(s, 0, nullptr) != 0;
    CloseServiceHandle(s);
  }
  CloseServiceHandle(scm);
  return ok;
}

// ------------------------------------------------------------ service runtime

static SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
static SERVICE_STATUS g_status{};
static HANDLE g_stop = nullptr, g_wake = nullptr;

static void ReportStatus(DWORD state) {
  g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_status.dwCurrentState = state;
  g_status.dwControlsAccepted =
      state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE : 0;
  SetServiceStatus(g_statusHandle, &g_status);
}

static DWORD WINAPI Handler(DWORD ctrl, DWORD, LPVOID, LPVOID) {
  switch (ctrl) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      ReportStatus(SERVICE_STOP_PENDING);
      SetEvent(g_stop);
      return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE:
      SetEvent(g_wake);
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      return NO_ERROR;
  }
  return ERROR_CALL_NOT_IMPLEMENTED;
}

static HANDLE SpawnHostInSession(DWORD session) {
  HANDLE self = nullptr, tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &self)) return nullptr;
  BOOL ok = DuplicateTokenEx(self, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &tok);
  CloseHandle(self);
  if (!ok) return nullptr;
  if (!SetTokenInformation(tok, TokenSessionId, &session, sizeof(session))) {
    CloseHandle(tok);
    return nullptr;
  }
  std::wstring cmd = L"\"" + ExePath() + L"\" --host --system";
  STARTUPINFOW si{sizeof(si)};
  si.lpDesktop = (LPWSTR)L"winsta0\\default";
  PROCESS_INFORMATION pi{};
  ok = CreateProcessAsUserW(tok, nullptr, cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &si, &pi);
  CloseHandle(tok);
  if (!ok) {
    Log("service: CreateProcessAsUser failed (%lu)", GetLastError());
    return nullptr;
  }
  CloseHandle(pi.hThread);
  Log("service: started host in session %lu (pid %lu)", session, pi.dwProcessId);
  return pi.hProcess;
}

static void StopHost(HANDLE proc) {
  HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Global\\LuniRemoteDeskHostStop");
  if (ev) {
    SetEvent(ev);
    CloseHandle(ev);
  }
  if (WaitForSingleObject(proc, 5000) != WAIT_OBJECT_0) TerminateProcess(proc, 1);
}

static void WINAPI ServiceMain(DWORD, LPWSTR*) {
  g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, Handler, nullptr);
  if (!g_statusHandle) return;
  g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  ReportStatus(SERVICE_RUNNING);

  // Ctrl+Alt+Del for remote guests: Windows accepts a software Ctrl+Alt+Del only from a
  // service, and only if this policy allows services to send it (1 = services).
  {
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", 0, nullptr, 0,
                        KEY_READ | KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
      DWORD v = 0, len = sizeof(v);
      if (RegQueryValueExW(k, L"SoftwareSASGeneration", nullptr, nullptr, (BYTE*)&v, &len) != ERROR_SUCCESS || v == 0) {
        v = 1;
        RegSetValueExW(k, L"SoftwareSASGeneration", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
      }
      RegCloseKey(k);
    }
  }
  SECURITY_DESCRIPTOR sasSd;
  InitializeSecurityDescriptor(&sasSd, SECURITY_DESCRIPTOR_REVISION);
  SetSecurityDescriptorDacl(&sasSd, TRUE, nullptr, FALSE);
  SECURITY_ATTRIBUTES sasSa{sizeof(sasSa), &sasSd, FALSE};
  HANDLE sasEvent = CreateEventW(&sasSa, FALSE, FALSE, L"Global\\LuniRemoteDeskSAS");
  HANDLE child = nullptr;
  DWORD childSession = 0xFFFFFFFF;
  ULONGLONG spawnedAt = 0;
  for (;;) {
    DWORD session = WTSGetActiveConsoleSessionId();
    if (child) {
      bool exited = WaitForSingleObject(child, 0) == WAIT_OBJECT_0;
      if (exited || session != childSession) {
        if (!exited) StopHost(child);
        CloseHandle(child);
        child = nullptr;
      }
    }
    // Back off if the host keeps exiting right away (e.g. no password set).
    if (!child && session != 0xFFFFFFFF && GetTickCount64() - spawnedAt > 15000) {
      child = SpawnHostInSession(session);
      childSession = session;
      spawnedAt = GetTickCount64();
    }
    HANDLE waits[3] = {g_stop, g_wake, sasEvent};
    const DWORD w = WaitForMultipleObjects(sasEvent ? 3 : 2, waits, FALSE, 1000);
    if (w == WAIT_OBJECT_0) break;
    if (w == WAIT_OBJECT_0 + 2) {
      if (HMODULE sas = LoadLibraryW(L"sas.dll")) {
        if (auto fn = (void(WINAPI*)(BOOL))GetProcAddress(sas, "SendSAS")) fn(FALSE);
        FreeLibrary(sas);
      }
    }
  }
  if (child) {
    StopHost(child);
    CloseHandle(child);
  }
  ReportStatus(SERVICE_STOPPED);
}

int RunService() {
  LogInit(ProgramDataDir() + "\\service.log");
  SERVICE_TABLE_ENTRYW table[] = {{(LPWSTR)kServiceName, ServiceMain}, {nullptr, nullptr}};
  return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}

}  // namespace td
