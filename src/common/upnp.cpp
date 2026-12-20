#include "upnp.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "config.h"
#include "util.h"

namespace td {
namespace {

std::atomic<bool> gWanted{false}, gStarted{false}, gOpen{false}, gKick{false};
std::mutex gMu;
std::string gStatus = "Off";
std::string gCfgPath;

void SetStatus(const std::string& s) {
  std::lock_guard<std::mutex> lk(gMu);
  if (gStatus != s) Log("upnp: %s", s.c_str());
  gStatus = s;
}

// Home-network addresses only: the router we talk to must be on the local network.
bool PrivateV4(uint32_t hostOrder) {
  const uint32_t a = hostOrder >> 24, b = (hostOrder >> 16) & 0xFF;
  return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

// This PC's address on the network that leads to the internet (no packet is sent).
uint32_t LanAddress() {
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return 0;
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(53);
  to.sin_addr.s_addr = htonl(0x08080808);
  uint32_t out = 0;
  sockaddr_in me{};
  int len = sizeof(me);
  if (connect(s, (sockaddr*)&to, sizeof(to)) == 0 && getsockname(s, (sockaddr*)&me, &len) == 0) out = ntohl(me.sin_addr.s_addr);
  closesocket(s);
  return out;
}

std::string IpText(uint32_t hostOrder) {
  char b[32];
  snprintf(b, sizeof(b), "%u.%u.%u.%u", hostOrder >> 24, (hostOrder >> 16) & 0xFF, (hostOrder >> 8) & 0xFF, hostOrder & 0xFF);
  return b;
}

// The UDP port Tailscale listens on (41641 unless that was taken when it started).
int TailscalePort() {
  ULONG size = 0;
  GetExtendedUdpTable(nullptr, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
  std::vector<uint8_t> buf(size + 4096);
  size = (ULONG)buf.size();
  if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) != NO_ERROR) return 0;
  const auto* t = (const MIB_UDPTABLE_OWNER_PID*)buf.data();
  int other = 0, others = 0;
  DWORD knownPid = 0;
  bool knownIs = false;
  for (DWORD i = 0; i < t->dwNumEntries; ++i) {
    const auto& r = t->table[i];
    if (r.dwLocalAddr != 0) continue;  // the main socket listens on every address
    if (r.dwOwningPid != knownPid) {
      knownPid = r.dwOwningPid;
      knownIs = false;
      if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, knownPid)) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &n)) {
          const wchar_t* base = wcsrchr(path, L'\\');
          knownIs = _wcsicmp(base ? base + 1 : path, L"tailscaled.exe") == 0;
        }
        CloseHandle(p);
      }
    }
    if (!knownIs) continue;
    const int port = ntohs((u_short)r.dwLocalPort);
    if (port == 41641) return port;
    if (port > 1024) {
      other = port;
      ++others;
    }
  }
  return others == 1 ? other : 0;
}

// Plain HTTP to the router on the local network. Returns the status code, 0 on failure.
int Http(uint32_t ip, int port, const std::string& request, std::string& body) {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return 0;
  DWORD ms = 4000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof(ms));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&ms, sizeof(ms));
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons((u_short)port);
  to.sin_addr.s_addr = htonl(ip);
  std::string all;
  if (connect(s, (sockaddr*)&to, sizeof(to)) == 0 && send(s, request.data(), (int)request.size(), 0) == (int)request.size()) {
    char b[4096];
    for (;;) {
      const int n = recv(s, b, sizeof(b), 0);
      if (n <= 0) break;
      all.append(b, n);
      if (all.size() > 512 * 1024) break;
    }
  }
  closesocket(s);
  int code = 0;
  if (sscanf(all.c_str(), "HTTP/%*d.%*d %d", &code) != 1) return 0;
  const size_t at = all.find("\r\n\r\n");
  body = at == std::string::npos ? "" : all.substr(at + 4);
  return code;
}

struct Router {
  uint32_t ip = 0;
  int port = 0;
  std::string controlPath, service;
};

std::string Lower(std::string s) {
  for (char& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

// "http://192.168.1.1:5000/rootDesc.xml" -> address, port, path
bool SplitUrl(const std::string& url, uint32_t& ip, int& port, std::string& path) {
  if (Lower(url.substr(0, 7)) != "http://") return false;
  const size_t slash = url.find('/', 7);
  std::string host = url.substr(7, slash == std::string::npos ? std::string::npos : slash - 7);
  path = slash == std::string::npos ? "/" : url.substr(slash);
  port = 80;
  const size_t colon = host.find(':');
  if (colon != std::string::npos) {
    port = atoi(host.c_str() + colon + 1);
    host.resize(colon);
  }
  in_addr a{};
  if (inet_pton(AF_INET, host.c_str(), &a) != 1 || port <= 0 || port > 65535) return false;
  ip = ntohl(a.s_addr);
  return true;
}

std::string Between(const std::string& s, size_t from, const char* open, const char* close) {
  const size_t a = s.find(open, from);
  if (a == std::string::npos) return "";
  const size_t b = s.find(close, a);
  if (b == std::string::npos) return "";
  return s.substr(a + strlen(open), b - a - strlen(open));
}

// Finds the router (SSDP search on the local network) and the address of its port-forwarding service.
bool FindRouter(uint32_t lan, Router& r) {
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return false;
  sockaddr_in me{};
  me.sin_family = AF_INET;
  me.sin_addr.s_addr = htonl(lan);
  bind(s, (sockaddr*)&me, sizeof(me));
  DWORD ms = 700;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof(ms));
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(1900);
  to.sin_addr.s_addr = htonl(0xEFFFFFFA);  // 239.255.255.250
  for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:device:InternetGatewayDevice:2"}) {
    const std::string q = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
    sendto(s, q.data(), (int)q.size(), 0, (sockaddr*)&to, sizeof(to));
  }
  std::vector<std::string> locations;
  const ULONGLONG until = GetTickCount64() + 3000;
  while (GetTickCount64() < until) {
    char b[2048];
    sockaddr_in from{};
    int fl = sizeof(from);
    const int n = recvfrom(s, b, sizeof(b) - 1, 0, (sockaddr*)&from, &fl);
    if (n <= 0) continue;
    b[n] = 0;
    const std::string low = Lower(b);
    const size_t at = low.find("\nlocation:");
    if (at == std::string::npos) continue;
    size_t a = at + 10, e = low.find('\r', a);
    while (a < low.size() && low[a] == ' ') ++a;
    const std::string url = std::string(b).substr(a, e == std::string::npos ? std::string::npos : e - a);
    uint32_t ip;
    int port;
    std::string path;
    // The description must live on the device that answered, and that device must be local.
    if (!SplitUrl(url, ip, port, path) || ip != ntohl(from.sin_addr.s_addr) || !PrivateV4(ip)) continue;
    locations.push_back(url);
    if (locations.size() >= 4) break;
  }
  closesocket(s);
  for (const std::string& url : locations) {
    uint32_t ip;
    int port;
    std::string path, xml;
    SplitUrl(url, ip, port, path);
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + IpText(ip) + ":" + std::to_string(port) + "\r\nConnection: close\r\n\r\n";
    if (Http(ip, port, req, xml) != 200) continue;
    for (const char* kind : {"urn:schemas-upnp-org:service:WANIPConnection:", "urn:schemas-upnp-org:service:WANPPPConnection:"}) {
      const size_t at = xml.find(kind);
      if (at == std::string::npos) continue;
      const size_t end = xml.find('<', at);
      std::string control = Between(xml, at, "<controlURL>", "</controlURL>");
      if (control.empty() || end == std::string::npos) continue;
      if (Lower(control.substr(0, 7)) == "http://") {
        uint32_t cip;
        int cport;
        std::string cpath;
        if (!SplitUrl(control, cip, cport, cpath) || cip != ip) continue;
        port = cport;
        control = cpath;
      } else if (control[0] != '/') {
        control = "/" + control;
      }
      r.ip = ip;
      r.port = port;
      r.controlPath = control;
      r.service = xml.substr(at, end - at);
      return true;
    }
  }
  return false;
}

// Calls one action of the router's port-forwarding service. Returns 0 when it worked, else the
// router's error number (or -1 when it didn't answer).
int Soap(const Router& r, const char* action, const std::string& args) {
  const std::string body = std::string("<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                           "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:") + action + " xmlns:u=\"" +
                           r.service + "\">" + args + "</u:" + action + "></s:Body></s:Envelope>\r\n";
  const std::string req = "POST " + r.controlPath + " HTTP/1.1\r\nHost: " + IpText(r.ip) + ":" + std::to_string(r.port) +
                          "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + r.service + "#" + action +
                          "\"\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
  std::string answer;
  const int code = Http(r.ip, r.port, req, answer);
  if (code == 200) return 0;
  if (code == 0) return -1;
  const std::string err = Between(answer, 0, "<errorCode>", "</errorCode>");
  return err.empty() ? code : atoi(err.c_str());
}

int gMappedPort = 0;

void Open() {
  const int port = TailscalePort();
  if (!port) {
    gOpen = false;
    SetStatus("Tailscale isn't running on this PC, so there is no port to open yet.");
    return;
  }
  const uint32_t lan = LanAddress();
  if (!lan || !PrivateV4(lan)) {
    gOpen = false;
    SetStatus("This PC isn't behind a home router right now, so there is nothing to open.");
    return;
  }
  Router r;
  if (!FindRouter(lan, r)) {
    gOpen = false;
    SetStatus("The router didn't answer. UPnP is switched off in the router's settings, or this network doesn't offer it.");
    return;
  }
  auto args = [&](int lease) {
    return "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) + "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
           "<NewInternalPort>" + std::to_string(port) + "</NewInternalPort><NewInternalClient>" + IpText(lan) + "</NewInternalClient>"
           "<NewEnabled>1</NewEnabled><NewPortMappingDescription>LuniRemoteDesk (Tailscale)</NewPortMappingDescription>"
           "<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
  };
  int err = Soap(r, "AddPortMapping", args(3600));  // one hour, renewed while the setting is on
  if (err == 725) err = Soap(r, "AddPortMapping", args(0));  // this router only keeps permanent entries
  if (err == 0) {
    gMappedPort = port;
    gOpen = true;
    SetStatus("Open: the router (" + IpText(r.ip) + ") sends Tailscale's UDP port " + std::to_string(port) + " to this PC.");
  } else {
    gOpen = false;
    SetStatus(err == 718 ? "The router says another device on this network already uses UDP port " + std::to_string(port) + "."
              : err == -1 ? "The router stopped answering while the port was being opened."
                          : "The router refused to open the port (error " + std::to_string(err) + ").");
  }
}

void Close() {
  if (!gMappedPort) return;
  const uint32_t lan = LanAddress();
  Router r;
  if (lan && FindRouter(lan, r))
    Soap(r, "DeletePortMapping", "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(gMappedPort) +
                                 "</NewExternalPort><NewProtocol>UDP</NewProtocol>");
  gMappedPort = 0;
  gOpen = false;
}

void Keeper() {
  ULONGLONG lastOpen = 0, lastCfg = 0;
  bool was = false;
  for (;;) {
    const ULONGLONG now = GetTickCount64();
    if (!gCfgPath.empty() && now - lastCfg > 30000) {
      lastCfg = now;
      Config c;
      c.Load(gCfgPath, "");
      if (!gKick) gWanted = c.GetBool("upnp", false);
    }
    const bool want = gWanted;
    const bool kicked = gKick.exchange(false);
    if (kicked) lastCfg = now;  // give the app time to save before the file is read again
    // Renew every 20 minutes; after a failure try again every 5.
    if (want && (!was || kicked || now - lastOpen > (gOpen ? 20 * 60000u : 5 * 60000u))) {
      if (!was) SetStatus("Looking for the router...");
      Open();
      lastOpen = GetTickCount64();
    } else if (!want && was) {
      Close();
      SetStatus("Off");
    }
    was = want;
    Sleep(1000);
  }
}

}  // namespace

void UpnpStart(const std::string& configPath) {
  if (gStarted.exchange(true)) return;
  gCfgPath = configPath;
  std::thread(Keeper).detach();
}

void UpnpSetWanted(bool on) {
  gWanted = on;
  gKick = true;
}

std::string UpnpStatus() {
  std::lock_guard<std::mutex> lk(gMu);
  return gStatus;
}

bool UpnpIsOpen() { return gOpen; }

}  // namespace td
