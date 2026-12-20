// Optional Windows service ("LuniRemoteDeskHost").
//
// The service runs as LocalSystem in session 0 and launches
// `LuniRemoteDesk.exe --host --system` inside the active console session with a
// SYSTEM token. That child can capture and control the lock screen, the
// login screen and UAC prompts, which a normal user process cannot. Without
// the service, privacy mode's lock-on-disconnect would lock you out.
#pragma once
#include <string>

namespace td {

bool ServiceInstalled();
bool ServiceRunning();
int InstallService(bool quiet = false);    // needs admin; message box unless quiet
int UninstallService(bool quiet = false);  // needs admin
bool RestartService();   // needs admin
int RunService();        // entry point for --service

// host.ini location: ProgramData when the service is installed or when
// running as SYSTEM, otherwise the user's AppData.
std::string HostConfigPath();
std::string HostLogPath();

bool IsElevated();
bool RunElevated(const wchar_t* args);  // ShellExecute "runas" on our own exe

}  // namespace td
