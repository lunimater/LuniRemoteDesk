#pragma once
#include <string>

namespace td {

// UPnP: asks the home router to send Tailscale's UDP port straight to this PC, so Tailscale can
// connect the two PCs directly instead of through a relay (relays add delay and cap the speed).
// Nothing of LuniRemoteDesk itself is opened to the internet: the port belongs to Tailscale,
// which only talks to devices signed in to the same tailnet.
//
// A background thread keeps the router's entry alive while the setting is on and removes it
// when the setting is switched off. `configPath` (host.ini) is re-read every half minute, so a
// change made in the app also reaches the background service.
void UpnpStart(const std::string& configPath);
void UpnpSetWanted(bool on);  // immediate, for the process where the switch was flipped
std::string UpnpStatus();     // one line for the settings page
bool UpnpIsOpen();

}  // namespace td
