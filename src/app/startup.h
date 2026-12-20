// "Start with Windows".
//
// Reaching a PC before anyone signs in needs three things, all set up here:
//  1. The LuniRemoteDeskHost Windows service (auto-start at boot). It runs the
//     host as SYSTEM in the console session, so the login screen itself can be
//     streamed and controlled.
//  2. Tailscale in unattended mode. By default Tailscale on Windows disconnects
//     when no user is signed in, which would make the PC unreachable.
//  3. Optionally a logon scheduled task (highest privileges) that opens the
//     LuniRemoteDesk window once you do sign in. A Run-key entry can't be used
//     because the app requires administrator rights.
#pragma once
#include <string>

namespace td {

bool SignInTaskExists();
bool CreateSignInTask(std::string* error);
bool DeleteSignInTask();
// Keeps Tailscale connected while nobody is signed in. Returns false if the
// CLI refused (older Tailscale: enable "Run unattended" in its tray menu).
bool EnsureTailscaleUnattended(std::string* detail);

}  // namespace td
