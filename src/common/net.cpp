#include "net.h"

#include <mstcpip.h>

#include <cstdio>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

namespace td {

std::string Endpoint::ToString() const {
  char ip[64] = {};
  inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
  return std::string(ip) + ":" + std::to_string(ntohs(addr.sin_port));
}

bool NetInit() {
  static bool done = false;
  if (done) return true;
  WSADATA d;
  done = WSAStartup(MAKEWORD(2, 2), &d) == 0;
  return done;
}

bool Resolve(const std::string& host, uint16_t port, Endpoint& out) {
  addrinfo hints{}, *res = nullptr;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
  out.addr = *(sockaddr_in*)res->ai_addr;
  out.addr.sin_port = htons(port);
  freeaddrinfo(res);
  return true;
}

bool UdpSocket::Open(uint16_t port) {
  Close();
  s_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s_ == INVALID_SOCKET) return false;
  // Without this, an ICMP "port unreachable" makes the next recvfrom fail.
  BOOL off = FALSE;
  DWORD ret = 0;
  WSAIoctl(s_, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
  int buf = 8 * 1024 * 1024;
  setsockopt(s_, SOL_SOCKET, SO_RCVBUF, (const char*)&buf, sizeof(buf));
  setsockopt(s_, SOL_SOCKET, SO_SNDBUF, (const char*)&buf, sizeof(buf));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons(port);
  if (bind(s_, (sockaddr*)&a, sizeof(a)) != 0) {
    Close();
    return false;
  }
  return true;
}

void UdpSocket::Close() {
  if (s_ != INVALID_SOCKET) closesocket(s_);
  s_ = INVALID_SOCKET;
}

std::atomic<int> gTestDropPermille{0};

bool UdpSocket::SendTo(const Endpoint& to, const void* data, size_t len) {
  if (s_ == INVALID_SOCKET) return false;
  if (const int drop = gTestDropPermille.load(std::memory_order_relaxed)) {
    static std::atomic<uint32_t> rng{0x9E3779B9u};
    uint32_t x = rng.load(std::memory_order_relaxed);
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng.store(x, std::memory_order_relaxed);
    if ((int)(x % 1000) < drop) return true;  // "sent", and lost on the way
  }
  for (int attempt = 0; attempt < 50; ++attempt) {
    int r = sendto(s_, (const char*)data, (int)len, 0, (const sockaddr*)&to.addr, sizeof(to.addr));
    if (r == (int)len) return true;
    if (WSAGetLastError() != WSAEWOULDBLOCK && WSAGetLastError() != WSAENOBUFS) return false;
    Sleep(0);
  }
  return false;
}

int UdpSocket::RecvFrom(void* buf, size_t cap, Endpoint& from, int timeoutMs) {
  if (s_ == INVALID_SOCKET) return -1;
  WSAPOLLFD p{};
  p.fd = s_;
  p.events = POLLRDNORM;
  int r = WSAPoll(&p, 1, timeoutMs);
  if (r == 0) return 0;
  if (r < 0) return -1;
  int fl = sizeof(from.addr);
  int n = recvfrom(s_, (char*)buf, (int)cap, 0, (sockaddr*)&from.addr, &fl);
  if (n < 0) {
    int e = WSAGetLastError();
    return (e == WSAEMSGSIZE || e == WSAECONNRESET) ? 0 : -1;
  }
  return n;
}

uint16_t UdpSocket::LocalPort() const {
  sockaddr_in a{};
  int l = sizeof(a);
  if (getsockname(s_, (sockaddr*)&a, &l) != 0) return 0;
  return ntohs(a.sin_port);
}

}  // namespace td
