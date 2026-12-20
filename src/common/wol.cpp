#include "wol.h"

#include <algorithm>
#include "crypto.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <cstdio>
#include <cstring>

#include "net.h"
#include "protocol.h"
#include "tailscale.h"
#include "util.h"

namespace td {

namespace {
struct Lan {
  Mac mac;
  uint32_t ip, broadcast;  // network byte order
};

std::vector<Lan> Lans() {
  std::vector<Lan> out;
  ULONG size = 32 * 1024;
  std::vector<uint8_t> buf(size);
  ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
  if (r == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    r = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
  }
  if (r != NO_ERROR) return out;
  for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
    if (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211) continue;
    if (a->OperStatus != IfOperStatusUp || a->PhysicalAddressLength != 6) continue;
    std::string desc = Narrow(a->Description ? a->Description : L"");
    for (auto& c : desc) c = (char)tolower((unsigned char)c);
    bool skip = false;
    for (const char* bad : {"tailscale", "virtual", "hyper-v", "vmware", "vpn", "wireguard", "bluetooth", "loopback"})
      skip |= desc.find(bad) != std::string::npos;
    if (skip) continue;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
      const uint32_t ip = ((sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr;
      if (IsTailnetIPv4(ntohl(ip))) continue;
      const int bits = u->OnLinkPrefixLength > 32 ? 32 : u->OnLinkPrefixLength;
      const uint32_t mask = bits == 0 ? 0 : htonl(0xFFFFFFFFu << (32 - bits));
      Lan l;
      memcpy(l.mac.data(), a->PhysicalAddress, 6);
      l.ip = ip;
      l.broadcast = ip | ~mask;
      out.push_back(l);
    }
  }
  return out;
}
}  // namespace

std::vector<Mac> LocalMacs() {
  std::vector<Mac> out;
  for (auto& l : Lans()) {
    bool dup = false;
    for (auto& m : out) dup |= m == l.mac;
    if (!dup && out.size() < 4) out.push_back(l.mac);
  }
  return out;
}

std::string MacsToString(const std::vector<Mac>& macs) {
  std::string s;
  for (auto& m : macs) {
    char b[24];
    snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
    if (!s.empty()) s += ",";
    s += b;
  }
  return s;
}

std::vector<Mac> MacsFromString(const std::string& s) {
  std::vector<Mac> out;
  size_t pos = 0;
  while (pos < s.size() && out.size() < 4) {
    size_t end = s.find(',', pos);
    if (end == std::string::npos) end = s.size();
    unsigned v[6];
    if (sscanf(s.substr(pos, end - pos).c_str(), "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2], &v[3], &v[4],
               &v[5]) == 6) {
      Mac m;
      for (int i = 0; i < 6; ++i) m[i] = (uint8_t)v[i];
      out.push_back(m);
    }
    pos = end + 1;
  }
  return out;
}

void SendMagicPacket(const Mac& mac) {
  NetInit();
  uint8_t pkt[102];
  memset(pkt, 0xFF, 6);
  for (int i = 0; i < 16; ++i) memcpy(pkt + 6 + i * 6, mac.data(), 6);
  auto lans = Lans();
  if (lans.empty()) lans.push_back(Lan{mac, htonl(INADDR_ANY), htonl(INADDR_BROADCAST)});
  for (auto& l : lans) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) continue;
    BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&on, sizeof(on));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = l.ip;
    bind(s, (sockaddr*)&local, sizeof(local));
    for (uint32_t dst : {l.broadcast, (uint32_t)htonl(INADDR_BROADCAST)})
      for (uint16_t port : {(uint16_t)9, (uint16_t)7}) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = dst;
        to.sin_port = htons(port);
        sendto(s, (const char*)pkt, sizeof(pkt), 0, (sockaddr*)&to, sizeof(to));
      }
    closesocket(s);
  }
}

int WakeThroughPeers(const std::vector<std::string>& relayIps, const std::vector<Mac>& macs, int startPort) {
  if (macs.empty()) return 0;
  NetInit();
  for (auto& m : macs) SendMagicPacket(m);  // in case we are on the same network ourselves
  UdpSocket sock;
  if (!sock.Open(0)) return 0;
  uint8_t buf[sizeof(PacketHeader) + sizeof(WakeMsg)] = {};
  PacketHeader h{};
  h.type = (uint8_t)PacketType::WakeRequest;
  WakeMsg w{};
  w.count = (uint8_t)std::min<size_t>(4, macs.size());
  for (int i = 0; i < w.count; ++i) memcpy(w.mac[i], macs[i].data(), 6);
  memcpy(buf, &h, sizeof(h));
  memcpy(buf + sizeof(h), &w, sizeof(w));
  std::vector<Endpoint> targets;
  for (auto& ip : relayIps) {
    Endpoint e;
    if (!Resolve(ip, (uint16_t)startPort, e)) continue;
    targets.push_back(e);
  }
  std::vector<uint32_t> acked;
  for (int round = 0; round < 3; ++round) {
    for (auto& t : targets)
      for (int p = 0; p < kHostPortSpan; ++p) {
        Endpoint e = t;
        e.addr.sin_port = htons((uint16_t)(startPort + p));
        sock.SendTo(e, buf, sizeof(buf));
      }
    const uint64_t until = NowUs() + 500'000;
    while (NowUs() < until) {
      uint8_t rx[256];
      Endpoint from;
      int n = sock.RecvFrom(rx, sizeof(rx), from, 50);
      if (n < (int)sizeof(PacketHeader) || rx[0] != (uint8_t)PacketType::WakeAck) continue;
      bool seen = false;
      for (uint32_t a : acked) seen |= a == from.addr.sin_addr.s_addr;
      if (!seen) acked.push_back(from.addr.sin_addr.s_addr);
    }
    if (!acked.empty() && round >= 1) break;
  }
  return (int)acked.size();
}

std::vector<std::string> FindHosts(const std::vector<std::string>& ips, int startPort) {
  std::vector<std::string> found;
  if (ips.empty()) return found;
  NetInit();
  UdpSocket sock;
  if (!sock.Open(0)) return found;
  struct Target {
    std::string ip;
    Endpoint ep;
    bool answered = false;
  };
  std::vector<Target> targets;
  for (auto& ip : ips) {
    Target t;
    t.ip = ip;
    if (Resolve(ip, (uint16_t)startPort, t.ep)) targets.push_back(t);
  }
  uint8_t probe[sizeof(PacketHeader)] = {};
  probe[0] = (uint8_t)PacketType::Probe;
  // Hosts older than 0.9.8 don't know Probe, but any host answers a Hello
  // (with a challenge or a refusal), so that is the second try.
  uint8_t hello[sizeof(PacketHeader) + sizeof(HelloMsg)] = {};
  hello[0] = (uint8_t)PacketType::Hello;
  HelloMsg hm{};
  hm.version = kProtocolVersion;
  RandomBytes(hm.clientNonce, sizeof(hm.clientNonce));
  memcpy(hello + sizeof(PacketHeader), &hm, sizeof(hm));
  size_t left = targets.size();
  for (int round = 0; round < 3 && left; ++round) {
    for (auto& t : targets) {
      if (t.answered) continue;
      for (int p = 0; p < kHostPortSpan; ++p) {
        Endpoint e = t.ep;
        e.addr.sin_port = htons((uint16_t)(startPort + p));
        sock.SendTo(e, probe, sizeof(probe));
        if (round) sock.SendTo(e, hello, sizeof(hello));
      }
    }
    const uint64_t until = NowUs() + (round ? 500'000 : 350'000);
    while (NowUs() < until && left) {
      uint8_t rx[512];
      Endpoint from;
      int n = sock.RecvFrom(rx, sizeof(rx), from, 40);
      if (n < (int)sizeof(PacketHeader)) continue;
      const uint8_t type = rx[0];
      if (type != (uint8_t)PacketType::ProbeAck && type != (uint8_t)PacketType::Challenge &&
          type != (uint8_t)PacketType::Reject)
        continue;
      for (auto& t : targets)
        if (!t.answered && t.ep.addr.sin_addr.s_addr == from.addr.sin_addr.s_addr) {
          t.answered = true;
          --left;
          found.push_back(t.ip);
        }
    }
  }
  return found;
}

std::string TestConnection(const std::string& ip, int startPort) {
  NetInit();
  UdpSocket sock;
  Endpoint base;
  if (!sock.Open(0) || !Resolve(ip, (uint16_t)startPort, base)) return "Could not start the test.";
  uint8_t probe[sizeof(PacketHeader)] = {};
  probe[0] = (uint8_t)PacketType::Probe;
  auto ask = [&](const Endpoint& to, int waitMs, Endpoint* from) -> double {
    const uint64_t t0 = NowUs();
    sock.SendTo(to, probe, sizeof(probe));
    while ((int)((NowUs() - t0) / 1000) < waitMs) {
      uint8_t rx[128];
      Endpoint f;
      int n = sock.RecvFrom(rx, sizeof(rx), f, 20);
      if (n >= (int)sizeof(PacketHeader) && rx[0] == (uint8_t)PacketType::ProbeAck && f.addr.sin_addr.s_addr == to.addr.sin_addr.s_addr) {
        if (from) *from = f;
        return (NowUs() - t0) / 1000.0;
      }
    }
    return -1;
  };
  // Find the port that answers (the first packets also let Tailscale set up its path).
  Endpoint host;
  bool found = false;
  for (int round = 0; round < 3 && !found; ++round)
    for (int p = 0; p < kHostPortSpan && !found; ++p) {
      Endpoint e = base;
      e.addr.sin_port = htons((uint16_t)(startPort + p));
      found = ask(e, round ? 250 : 120, &host) >= 0;
    }
  if (!found) return "No answer. The PC may be off, not hosting, or on a version older than 0.9.8.";
  int got = 0;
  double sum = 0, worst = 0;
  for (int i = 0; i < 20; ++i) {
    const double ms = ask(host, 400, nullptr);
    if (ms >= 0) { ++got; sum += ms; worst = std::max(worst, ms); }
    Sleep(30);
  }
  const int lost = 20 - got;
  const double avg = got ? sum / got : 0;
  const std::string path = TailscalePathTo(ip);
  char b[320];
  const char* verdict = lost >= 3 || avg > 80 ? "expect stutter; fine for light desktop work"
                        : lost >= 1 || avg > 30 || worst > 100 || path == "relay" ? "fine for desktop work; games may stutter"
                                                                                  : "good for games at high frame rates";
  snprintf(b, sizeof(b), "%.0f ms delay (worst %.0f), %d of 20 packets lost%s: %s", avg, worst, lost,
           path == "relay" ? ", relayed through Tailscale" : path == "direct" ? ", direct path" : "", verdict);
  return b;
}

}  // namespace td
