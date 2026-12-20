#include "firewall.h"

#include <windows.h>

#include "util.h"

namespace td {

static const wchar_t* kRuleName = L"LuniRemoteDesk";

static std::wstring SelfPath() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return std::wstring(buf, n);
}

static std::wstring Netsh() {
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  return L"\"" + std::wstring(sys) + L"\\netsh.exe\" advfirewall firewall ";
}

bool FirewallRuleExists() {
  std::string out;
  unsigned long code = 1;
  if (!RunHidden(Netsh() + L"show rule name=\"" + kRuleName + L"\" dir=in verbose", out, 5000, &code)) return false;
  // Our rule must exist and point at *this* exe (the path changes if you move it).
  std::string self = Narrow(SelfPath());
  auto lower = [](std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; };
  return code == 0 && lower(out).find(lower(self)) != std::string::npos;
}

bool AddFirewallRule(std::string* error) {
  const std::wstring exe = SelfPath();
  std::string out;
  unsigned long code = 0;
  // Remove every rule tied to this exe, including Windows' auto-created block rules.
  RunHidden(Netsh() + L"delete rule name=all program=\"" + exe + L"\"", out, 10000, &code);
  RunHidden(Netsh() + L"delete rule name=\"" + kRuleName + L"\"", out, 10000, &code);
  out.clear();
  code = 1;
  RunHidden(Netsh() + L"add rule name=\"" + kRuleName + L"\" dir=in action=allow protocol=UDP profile=any " +
                L"enable=yes program=\"" + exe + L"\" description=\"LuniRemoteDesk remote desktop\"",
            out, 10000, &code);
  if (code != 0) {
    if (error) *error = out.empty() ? "netsh failed (run as administrator)" : out;
    return false;
  }
  Log("firewall: allow rule added for %s", Narrow(exe).c_str());
  return true;
}

void RemoveFirewallRule() {
  std::string out;
  unsigned long code = 0;
  RunHidden(Netsh() + L"delete rule name=\"" + kRuleName + L"\"", out, 10000, &code);
}

int RunAddFirewallRule() {
  std::string err;
  if (AddFirewallRule(&err)) {
    MessageBoxW(nullptr, L"LuniRemoteDesk is now allowed through Windows Firewall (all networks, UDP).",
                L"LuniRemoteDesk", MB_ICONINFORMATION);
    return 0;
  }
  MessageBoxW(nullptr, Widen("Could not add the firewall rule:\n" + err).c_str(), L"LuniRemoteDesk", MB_ICONERROR);
  return 1;
}

}  // namespace td
