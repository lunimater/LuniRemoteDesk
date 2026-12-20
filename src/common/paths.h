#pragma once
#include <string>

namespace td {

std::string AppDataDir();      // %APPDATA%\LuniRemoteDesk (per user)
std::string ProgramDataDir();  // %ProgramData%\LuniRemoteDesk (service mode)

// Moves the calling thread onto the current input desktop (Default,
// Winlogon for the lock screen, or the UAC secure desktop). Only succeeds
// when running as SYSTEM; harmless otherwise. Throttled internally.
void FollowInputDesktop(bool force = false);
// True while the login screen, lock screen or a UAC prompt is showing.
bool InputDesktopIsSecure();

bool IsRunningAsSystem();

}  // namespace td
