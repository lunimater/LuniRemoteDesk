#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

namespace td {

struct TailscalePeer {
  std::string ip;
  std::string name;
  std::string os;
  bool online = false;
  bool self = false;
  bool hosting = false;  // answered FindHosts: LuniRemoteDesk is running and hosting there right now
};

// How this PC currently reaches a tailnet device (by Tailscale IP or name):
// "direct", "relay" (through a Tailscale relay server: slower, more loss), or
// "" when unknown (not talking to it right now, or no Tailscale CLI).
std::string TailscalePathTo(const std::string& ipOrName);

// 100.64.0.0/10 is the CGNAT range Tailscale assigns addresses from.
inline bool IsTailnetIPv4(uint32_t hostOrderIp) { return (hostOrderIp & 0xFFC00000u) == 0x64400000u; }
inline bool IsLoopbackIPv4(uint32_t hostOrderIp) { return (hostOrderIp >> 24) == 127; }

// This machine's Tailscale IPv4 address, read from the network adapters.
std::string TailscaleSelfIPv4();
// Runs `tailscale status` and parses the device list. Empty + err on failure.
std::vector<TailscalePeer> TailscalePeers(std::string* err);
// `tailscale ping`: true if the peer answered over the tailnet.
bool TailscalePing(const std::string& ip);

struct TailscaleState {
  bool cliFound = false;
  std::string backend;     // Running, NeedsLogin, Stopped, NeedsMachineAuth, Starting, NoState
  std::string loginName;   // e.g. you@example.com
  std::string tailnet;     // tailnet name
  std::string hostName;    // this PC's name on the tailnet
  std::string ip;          // this PC's Tailscale IPv4
  std::string dnsName;     // e.g. gaming-pc.tail1234.ts.net (no trailing dot)
};
TailscaleState TailscaleQuery();
// Runs `tailscale <args>` (no window). Returns false if the CLI isn't found.
bool TailscaleCommand(const std::wstring& args, std::string* out, unsigned long timeoutMs = 20000);

// Interactive `tailscale login`: opens the sign-in page in the browser and
// waits (in the background) until the user finishes signing in.
class TailscaleLogin {
 public:
  ~TailscaleLogin() { Cancel(); }
  void Start();
  void Cancel();
  bool Active() const { return active_; }
  bool Succeeded() const { return succeeded_; }
  std::string Url();
  std::string Status();

 private:
  void Run();
  std::thread th_;
  std::mutex mu_;
  std::string url_, status_;
  std::atomic<bool> active_{false}, succeeded_{false}, cancel_{false};
};

}  // namespace td
