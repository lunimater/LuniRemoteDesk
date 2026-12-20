// Windows Defender Firewall rule for incoming UDP to this exe.
//
// When an app first listens, Windows asks whether to allow it, often only on
// Private networks. Tailscale's adapter usually counts as Public, and
// clicking Cancel even creates *block* rules. Either way guests get no
// answer. AddFirewallRule (needs admin) removes any rules Windows made for
// this exe and adds one allow rule for all network profiles.
#pragma once
#include <string>

namespace td {

bool FirewallRuleExists();
bool AddFirewallRule(std::string* error);  // needs admin
void RemoveFirewallRule();                 // needs admin
int RunAddFirewallRule();                  // entry for --add-firewall-rule (shows a message box)

}  // namespace td
