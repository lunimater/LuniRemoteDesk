#pragma once
#include <atomic>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <string>

namespace td {

struct Endpoint {
  sockaddr_in addr{};
  std::string ToString() const;
  uint32_t HostOrderIp() const { return ntohl(addr.sin_addr.s_addr); }
  bool operator==(const Endpoint& o) const {
    return addr.sin_addr.s_addr == o.addr.sin_addr.s_addr && addr.sin_port == o.addr.sin_port;
  }
  bool operator!=(const Endpoint& o) const { return !(*this == o); }
};

bool NetInit();
// Resolves IPv4 literals and names (including Tailscale MagicDNS names).
bool Resolve(const std::string& host, uint16_t port, Endpoint& out);

// Testing only (the built-in self-test): drop this many of every 1000 packets sent, to imitate a bad network.
extern std::atomic<int> gTestDropPermille;

class UdpSocket {
 public:
  ~UdpSocket() { Close(); }
  bool Open(uint16_t port);
  void Close();
  bool SendTo(const Endpoint& to, const void* data, size_t len);
  // Returns bytes received, 0 on timeout, -1 on error.
  int RecvFrom(void* buf, size_t cap, Endpoint& from, int timeoutMs);
  uint16_t LocalPort() const;
  bool IsOpen() const { return s_ != INVALID_SOCKET; }

 private:
  SOCKET s_ = INVALID_SOCKET;
};

}  // namespace td
