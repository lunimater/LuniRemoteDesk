#include "tailscale.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <shellapi.h>

#include <sstream>

#include "util.h"

namespace td {

std::string TailscaleSelfIPv4() {
  ULONG size = 16 * 1024;
  std::vector<uint8_t> buf(size);
  auto* aa = (IP_ADAPTER_ADDRESSES*)buf.data();
  ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, aa, &size);
  if (r == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    aa = (IP_ADAPTER_ADDRESSES*)buf.data();
    r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, aa, &size);
  }
  if (r != NO_ERROR) return {};
  for (auto* a = aa; a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp) continue;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      auto* sin = (sockaddr_in*)u->Address.lpSockaddr;
      if (sin->sin_family != AF_INET) continue;
      if (IsTailnetIPv4(ntohl(sin->sin_addr.s_addr))) {
        char ip[32];
        inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
        return ip;
      }
    }
  }
  return {};
}

static bool RunTailscale(const std::wstring& args, std::string& out, DWORD timeoutMs) {
  const wchar_t* exes[] = {L"tailscale.exe", L"\"C:\\Program Files\\Tailscale\\tailscale.exe\""};
  for (auto* e : exes) {
    out.clear();
    if (RunHidden(std::wstring(e) + L" " + args, out, timeoutMs, nullptr) && !out.empty()) return true;
  }
  return false;
}

static const wchar_t* kTsExes[] = {L"tailscale.exe", L"\"C:\\Program Files\\Tailscale\\tailscale.exe\""};

bool TailscaleCommand(const std::wstring& args, std::string* out, unsigned long timeoutMs) {
  std::string o;
  for (auto* e : kTsExes) {
    o.clear();
    if (RunHidden(std::wstring(e) + L" " + args, o, timeoutMs, nullptr)) {
      if (out) *out = o;
      return true;
    }
  }
  return false;
}

// Minimal JSON helper: the string value of the first "key" at or after `from`.
static std::string JsonStr(const std::string& j, const std::string& key, size_t from = 0) {
  size_t k = j.find("\"" + key + "\"", from);
  if (k == std::string::npos) return {};
  size_t c = j.find(':', k);
  if (c == std::string::npos) return {};
  size_t q = j.find_first_not_of(" \t\r\n", c + 1);
  if (q == std::string::npos || j[q] != '"') return {};
  std::string v;
  for (size_t i = q + 1; i < j.size() && j[i] != '"'; ++i) {
    if (j[i] == '\\' && i + 1 < j.size()) ++i;
    v.push_back(j[i]);
  }
  return v;
}

TailscaleState TailscaleQuery() {
  TailscaleState st;
  std::string j;
  if (!TailscaleCommand(L"status --json --peers=false", &j, 6000) || j.empty()) return st;
  st.cliFound = true;
  st.backend = JsonStr(j, "BackendState");
  if (st.backend.empty()) st.backend = j.find("not running") != std::string::npos ? "Stopped" : "NoState";
  size_t self = j.find("\"Self\"");
  if (self != std::string::npos) {
    st.hostName = JsonStr(j, "HostName", self);
    st.dnsName = JsonStr(j, "DNSName", self);
    while (!st.dnsName.empty() && st.dnsName.back() == '.') st.dnsName.pop_back();
  }
  size_t tn = j.find("\"CurrentTailnet\"");
  if (tn != std::string::npos) st.tailnet = JsonStr(j, "Name", tn);
  size_t users = j.find("\"User\"");
  if (users != std::string::npos) st.loginName = JsonStr(j, "LoginName", users);
  st.ip = TailscaleSelfIPv4();
  return st;
}

void TailscaleLogin::Start() {
  Cancel();
  {
    std::lock_guard<std::mutex> lk(mu_);
    url_.clear();
    status_ = "Starting Tailscale sign-in...";
  }
  cancel_ = false;
  succeeded_ = false;
  active_ = true;
  th_ = std::thread([this] { Run(); });
}

void TailscaleLogin::Cancel() {
  cancel_ = true;
  if (th_.joinable()) th_.join();
  active_ = false;
}

std::string TailscaleLogin::Url() {
  std::lock_guard<std::mutex> lk(mu_);
  return url_;
}

std::string TailscaleLogin::Status() {
  std::lock_guard<std::mutex> lk(mu_);
  return status_;
}

void TailscaleLogin::Run() {
  auto setStatus = [&](const std::string& s) {
    std::lock_guard<std::mutex> lk(mu_);
    status_ = s;
  };
  PROCESS_INFORMATION pi{};
  HANDLE rd = nullptr;
  bool started = false;
  for (auto* e : kTsExes) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) break;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    std::wstring cmd = std::wstring(e) + L" login";
    started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                             &pi) != 0;
    CloseHandle(wr);
    if (started) break;
    CloseHandle(rd);
    rd = nullptr;
  }
  if (!started) {
    setStatus("Tailscale isn't installed (tailscale.exe not found).");
    active_ = false;
    return;
  }
  std::string out;
  bool opened = false;
  ULONGLONG begin = GetTickCount64();
  while (!cancel_) {
    DWORD avail = 0;
    if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
      char b[1024];
      DWORD n = 0;
      if (ReadFile(rd, b, sizeof(b), &n, nullptr) && n) out.append(b, n);
      size_t h = out.find("https://");
      if (!opened && h != std::string::npos) {
        size_t end = out.find_first_of(" \r\n\t", h);
        if (end != std::string::npos) {
          std::string url = out.substr(h, end - h);
          {
            std::lock_guard<std::mutex> lk(mu_);
            url_ = url;
            status_ = "Finish signing in in your browser. This page updates when you're done.";
          }
          ShellExecuteW(nullptr, L"open", Widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
          opened = true;
        }
      }
      continue;
    }
    if (WaitForSingleObject(pi.hProcess, 100) == WAIT_OBJECT_0) break;
    if (GetTickCount64() - begin > 10 * 60 * 1000) {
      setStatus("Sign-in timed out. Try again.");
      cancel_ = true;
    }
  }
  if (cancel_) {
    TerminateProcess(pi.hProcess, 1);
    if (Status().find("timed out") == std::string::npos) setStatus("Sign-in cancelled.");
  } else {
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    succeeded_ = code == 0;
    if (succeeded_) {
      setStatus("Signed in to Tailscale.");
    } else {
      while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
      size_t nl = out.find_last_of('\n');
      setStatus("Sign-in failed: " + (nl == std::string::npos ? out : out.substr(nl + 1)));
    }
  }
  CloseHandle(rd);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  Log("tailscale: login %s", succeeded_ ? "succeeded" : "did not complete");
  active_ = false;
}

bool TailscalePing(const std::string& ip) {
  std::string out;
  if (!RunTailscale(L"ping -c 2 --timeout=3s " + Widen(ip), out, 9000)) return false;
  return out.find("pong") != std::string::npos;
}

std::vector<TailscalePeer> TailscalePeers(std::string* err) {
  std::vector<TailscalePeer> peers;
  std::string out;
  bool ran = RunTailscale(L"status", out, 4000);
  if (!ran) {
    if (err) *err = "Tailscale CLI not found. Install Tailscale from tailscale.com/download.";
    return peers;
  }
  // Format: "<ip>  <hostname>  <user>  <os>  <status...>"
  std::istringstream in(out);
  std::string line;
  bool first = true;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ls(line);
    TailscalePeer p;
    std::string user, rest;
    if (!(ls >> p.ip >> p.name >> user >> p.os)) continue;
    int dots = 0;
    for (char c : p.ip) dots += c == '.';
    if (dots != 3) continue;
    std::getline(ls, rest);
    p.online = rest.find("offline") == std::string::npos;
    p.self = first;
    first = false;
    peers.push_back(p);
  }
  if (peers.empty() && err) {
    *err = out.find("stopped") != std::string::npos || out.find("Logged out") != std::string::npos
               ? "Tailscale is not connected. Open Tailscale and log in."
               : "No devices found in `tailscale status` output.";
  }
  return peers;
}

std::string TailscalePathTo(const std::string& ipOrName) {
  std::string out;
  if (!RunTailscale(L"status", out, 4000)) return {};
  std::istringstream in(out);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ls(line);
    std::string ip, name, user, os, rest;
    if (!(ls >> ip >> name >> user >> os)) continue;
    if (ip != ipOrName && name != ipOrName) continue;
    std::getline(ls, rest);
    // e.g. "active; direct 192.168.1.20:41641, tx 123 rx 456" or "active; relay \"sea\", tx ..."
    if (rest.find("direct") != std::string::npos) return "direct";
    if (rest.find("relay") != std::string::npos) return "relay";
    return {};
  }
  return {};
}

}  // namespace td
