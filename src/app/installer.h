// Optional install to Program Files (Start menu entry, listed under Windows'
// "Installed apps") and a complete uninstall. The app also runs fine straight
// from any folder; uninstalling from there removes everything it set up in
// Windows and leaves the folder itself to the user.
#pragma once
#include <string>

namespace td {

bool IsInstalled();         // running from the Program Files install
bool InstallRegistered();   // an install exists on this PC (maybe not this copy)
std::string InstalledVersion();   // version of the copy in Program Files ("" if none)
std::wstring InstalledExePath();
int RunInstall();           // --install: copy to Program Files, register, start from there (admin)
int RunPostInstall(bool service, bool task);  // --post-install: runs from the installed copy
int RunUninstall();         // --uninstall (admin)

}  // namespace td
