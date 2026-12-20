// Web access: a tiny HTTP + WebSocket server for the browser client.
//
// It listens on 127.0.0.1 only. `tailscale serve` publishes it to your tailnet
// at https://<pc>.<tailnet>.ts.net with a real certificate, which browsers
// need before they allow hardware video decoding (WebCodecs). Nothing is
// reachable from the internet or from your LAN.
#pragma once
#include <winsock2.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace td {

class HostServer;

class WebSession {
 public:
  explicit WebSession(SOCKET s);
  ~WebSession();
  void SendText(const std::string& text);
  // Video frames go through a short queue: if the browser/network falls
  // behind, queued frames are dropped and a keyframe is requested instead of
  // building up seconds of lag.
  void QueueVideo(const uint8_t* header, size_t headerLen, const std::vector<uint8_t>& data, bool key);
  void QueueAudio(uint8_t codec, const uint8_t* data, size_t len);
  void Close();
  bool NeedsKeyframe() { return needKey_.exchange(false); }
  std::string name;
  std::string deviceIp;  // the browser's tailnet address as reported by tailscale serve ("" when opened on this PC)

 private:
  friend class WebServer;
  struct Msg {
    int opcode;
    std::string data;
    bool video;
  };
  void Push(Msg&& m);
  void SenderLoop();
  bool WriteFrame(int opcode, const std::string& data);
  SOCKET s_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Msg> q_;
  size_t queuedVideoBytes_ = 0;
  int queuedVideoFrames_ = 0;
  bool droppingUntilKey_ = false;
  std::atomic<bool> needKey_{false}, closed_{false};
  std::thread sender_;
};

class WebServer {
 public:
  ~WebServer() { Stop(); }
  bool Start(HostServer* host, uint16_t port);
  void Stop();
  uint16_t Port() const { return port_; }

 private:
  void AcceptLoop();
  void Handle(SOCKET s);
  void HandleWebSocket(SOCKET s, const std::string& key, const std::string& deviceIp);
  HostServer* host_ = nullptr;
  SOCKET listen_ = INVALID_SOCKET;
  uint16_t port_ = 0;
  std::thread th_;
  std::atomic<bool> run_{false};
  std::atomic<int> active_{0};
};

}  // namespace td
