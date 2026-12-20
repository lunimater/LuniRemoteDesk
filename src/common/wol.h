// Wake-on-LAN. A magic packet only travels on the local network, so to wake a
// sleeping PC from far away, another PC on *its* network has to send it. Any
// LuniRemoteDesk host on your tailnet can act as that relay.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace td {

using Mac = std::array<uint8_t, 6>;

// MAC addresses of this PC's wired/Wi-Fi adapters (not Tailscale or virtual ones).
std::vector<Mac> LocalMacs();
std::string MacsToString(const std::vector<Mac>& macs);   // "AA:BB:..,11:22:.."
std::vector<Mac> MacsFromString(const std::string& s);
// Broadcasts the magic packet on every local network of this PC.
void SendMagicPacket(const Mac& mac);
// Asks LuniRemoteDesk hosts at `relayIps` to send the magic packets on their
// networks (and sends them on ours). Returns how many relays confirmed.
int WakeThroughPeers(const std::vector<std::string>& relayIps, const std::vector<Mac>& macs, int startPort);

// Which of these devices have LuniRemoteDesk running and hosting right now.
// Asks each one over the network; takes about a second at most.
std::vector<std::string> FindHosts(const std::vector<std::string>& ips, int startPort);

// Measures the way to a LuniRemoteDesk host (0.9.8 or newer): 20 small packets, how many
// come back and how fast. Returns one line for the user, e.g. "12 ms, no loss, direct: ...".
std::string TestConnection(const std::string& ip, int startPort);

}  // namespace td
