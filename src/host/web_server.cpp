#include "web_server.h"

#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <cstring>

#include "../common/crypto.h"
#include "../common/protocol.h"
#include "../common/util.h"
#include "host_server.h"
#include "web_assets.h"

namespace td {

// ------------------------------------------------------------------ helpers

static bool SendAll(SOCKET s, const char* p, size_t n) {
  while (n) {
    int r = send(s, p, (int)std::min<size_t>(n, 1 << 20), 0);
    if (r <= 0) return false;
    p += r;
    n -= (size_t)r;
  }
  return true;
}

static bool RecvAll(SOCKET s, void* buf, size_t n) {
  char* p = (char*)buf;
  while (n) {
    int r = recv(s, p, (int)n, 0);
    if (r <= 0) return false;
    p += r;
    n -= (size_t)r;
  }
  return true;
}

static std::string Base64(const uint8_t* d, size_t n) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
    o += t[v >> 18 & 63];
    o += t[v >> 12 & 63];
    o += i + 1 < n ? t[v >> 6 & 63] : '=';
    o += i + 2 < n ? t[v & 63] : '=';
  }
  return o;
}

static bool Sha1(const std::string& in, uint8_t out[20]) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE h = nullptr;
  bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0 &&
            BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0 &&
            BCryptHashData(h, (PUCHAR)in.data(), (ULONG)in.size(), 0) == 0 && BCryptFinishHash(h, out, 20, 0) == 0;
  if (h) BCryptDestroyHash(h);
  if (alg) BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

static std::string Lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

static std::string HeaderValue(const std::string& req, const char* name) {
  std::string l = Lower(req), key = Lower(std::string("\r\n") + name + ":");
  size_t p = l.find(key);
  if (p == std::string::npos) return {};
  p += key.size();
  size_t e = req.find("\r\n", p);
  std::string v = req.substr(p, e - p);
  size_t a = v.find_first_not_of(" \t"), b = v.find_last_not_of(" \t");
  return a == std::string::npos ? "" : v.substr(a, b - a + 1);
}

// Minimal JSON field readers for our own small messages.
static std::string JStr(const std::string& j, const char* key) {
  std::string k = std::string("\"") + key + "\"";
  size_t p = j.find(k);
  if (p == std::string::npos) return {};
  p = j.find(':', p);
  if (p == std::string::npos) return {};
  p = j.find_first_not_of(" \t", p + 1);
  if (p == std::string::npos || j[p] != '"') return {};
  std::string v;
  for (size_t i = p + 1; i < j.size() && j[i] != '"'; ++i) {
    if (j[i] == '\\' && i + 1 < j.size()) ++i;
    v += j[i];
  }
  return v;
}

static double JNum(const std::string& j, const char* key, double def = 0) {
  std::string k = std::string("\"") + key + "\"";
  size_t p = j.find(k);
  if (p == std::string::npos) return def;
  p = j.find(':', p);
  if (p == std::string::npos) return def;
  return atof(j.c_str() + p + 1);
}

static std::string JEsc(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if ((unsigned char)c >= 0x20) o += c;
  }
  return o;
}

// ------------------------------------------------------------------ session

WebSession::WebSession(SOCKET s) : s_(s) { sender_ = std::thread([this] { SenderLoop(); }); }

WebSession::~WebSession() {
  Close();
  if (sender_.joinable()) sender_.join();
}

void WebSession::Close() {
  if (closed_.exchange(true)) return;
  shutdown(s_, SD_BOTH);
  cv_.notify_all();
}

bool WebSession::WriteFrame(int opcode, const std::string& data) {
  uint8_t h[10];
  size_t hl = 2, n = data.size();
  h[0] = (uint8_t)(0x80 | opcode);
  if (n < 126) {
    h[1] = (uint8_t)n;
  } else if (n < 65536) {
    h[1] = 126;
    h[2] = (uint8_t)(n >> 8);
    h[3] = (uint8_t)n;
    hl = 4;
  } else {
    h[1] = 127;
    for (int i = 0; i < 8; ++i) h[2 + i] = (uint8_t)((uint64_t)n >> (56 - 8 * i));
    hl = 10;
  }
  return SendAll(s_, (const char*)h, hl) && SendAll(s_, data.data(), n);
}

void WebSession::Push(Msg&& m) {
  if (closed_) return;
  std::lock_guard<std::mutex> lk(mu_);
  q_.push_back(std::move(m));
  cv_.notify_one();
}

void WebSession::SendText(const std::string& text) { Push({1, text, false}); }

void WebSession::QueueAudio(uint8_t codec, const uint8_t* data, size_t len) {
  std::string m(2 + len, '\0');
  m[0] = 2;
  m[1] = (char)codec;
  memcpy(&m[2], data, len);
  Push({2, std::move(m), false});
}

void WebSession::QueueVideo(const uint8_t* header, size_t headerLen, const std::vector<uint8_t>& data, bool key) {
  if (closed_) return;
  std::lock_guard<std::mutex> lk(mu_);
  if (key) droppingUntilKey_ = false;
  // More than ~3 frames waiting means the link can't keep up: drop them all
  // and restart from a keyframe (a stall of one frame instead of growing lag).
  if (!key && (droppingUntilKey_ || queuedVideoFrames_ >= 3)) {
    if (!droppingUntilKey_) {
      for (auto it = q_.begin(); it != q_.end();)
        if (it->video) it = q_.erase(it); else ++it;
      queuedVideoBytes_ = 0;
      queuedVideoFrames_ = 0;
      droppingUntilKey_ = true;
      needKey_ = true;
    }
    return;
  }
  std::string m(headerLen + data.size(), '\0');
  memcpy(&m[0], header, headerLen);
  memcpy(&m[headerLen], data.data(), data.size());
  queuedVideoBytes_ += m.size();
  ++queuedVideoFrames_;
  q_.push_back({2, std::move(m), true});
  cv_.notify_one();
}

void WebSession::SenderLoop() {
  for (;;) {
    Msg m;
    {
      std::unique_lock<std::mutex> lk(mu_);
      cv_.wait(lk, [&] { return closed_ || !q_.empty(); });
      if (closed_) return;
      m = std::move(q_.front());
      q_.pop_front();
      if (m.video) {
        queuedVideoBytes_ -= m.data.size();
        --queuedVideoFrames_;
      }
    }
    if (!WriteFrame(m.opcode, m.data)) {
      Close();
      return;
    }
  }
}

// ------------------------------------------------------------------ server

bool WebServer::Start(HostServer* host, uint16_t port) {
  Stop();
  host_ = host;
  listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listen_ == INVALID_SOCKET) return false;
  BOOL excl = TRUE;
  setsockopt(listen_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&excl, sizeof(excl));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // only tailscale serve (or this PC) can reach it
  a.sin_port = htons(port);
  if (bind(listen_, (sockaddr*)&a, sizeof(a)) != 0 || listen(listen_, 16) != 0) {
    Log("web: could not listen on 127.0.0.1:%u", port);
    closesocket(listen_);
    listen_ = INVALID_SOCKET;
    return false;
  }
  port_ = port;
  run_ = true;
  th_ = std::thread([this] { AcceptLoop(); });
  Log("web: browser access on 127.0.0.1:%u (published with tailscale serve)", port);
  return true;
}

void WebServer::Stop() {
  if (!run_) return;
  run_ = false;
  closesocket(listen_);
  listen_ = INVALID_SOCKET;
  if (th_.joinable()) th_.join();
  for (int i = 0; i < 100 && active_ > 0; ++i) Sleep(20);
}

void WebServer::AcceptLoop() {
  while (run_) {
    SOCKET c = accept(listen_, nullptr, nullptr);
    if (c == INVALID_SOCKET) {
      if (!run_) break;
      Sleep(10);
      continue;
    }
    if (active_ >= 16) {
      closesocket(c);
      continue;
    }
    ++active_;
    std::thread([this, c] {
      Handle(c);
      closesocket(c);
      --active_;
    }).detach();
  }
}


static bool OriginAllowed(const std::string& origin, const std::string& hostHeader) {
  if (origin.empty()) return true;  // not a browser page (browsers always send it for WebSockets)
  std::string o = Lower(origin);
  size_t p = o.find("://");
  if (p == std::string::npos) return false;
  o = o.substr(p + 3);
  std::string h = Lower(hostHeader);
  if (o == h) return true;
  o = o.substr(0, o.find(':'));
  if (o == "localhost" || o == "127.0.0.1") return true;
  if (o.size() > 7 && o.compare(o.size() - 7, 7, ".ts.net") == 0) return true;
  unsigned a = 0, b = 0, c = 0, d = 0;
  char tail = 0;
  if (sscanf(o.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) == 4 && a == 100 && b >= 64 && b <= 127) return true;  // Tailscale address
  return o.find('.') == std::string::npos;  // a bare MagicDNS name such as "my-desktop"
}

void WebServer::Handle(SOCKET s) {
  DWORD tmo = 10000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof(tmo));
  std::string req;
  char buf[2048];
  while (req.find("\r\n\r\n") == std::string::npos) {
    int r = recv(s, buf, sizeof(buf), 0);
    if (r <= 0 || req.size() > 16384) return;
    req.append(buf, r);
  }
  size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos || req.compare(0, 4, "GET ") != 0) return;
  std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
  size_t q = path.find('?');
  if (q != std::string::npos) path.resize(q);

  if (path == "/ws" && Lower(HeaderValue(req, "Upgrade")) == "websocket") {
    std::string key = HeaderValue(req, "Sec-WebSocket-Key");
    if (key.empty()) return;
    // A web page on some other site, open in a browser on this PC, could try to
    // talk to this port. Browsers say which site a request comes from: only
    // this page itself (reached by Tailscale name, Tailscale address or
    // locally) may open the control connection.
    if (!OriginAllowed(HeaderValue(req, "Origin"), HeaderValue(req, "Host"))) {
      Log("web: refused a connection from another website (%s)", HeaderValue(req, "Origin").substr(0, 80).c_str());
      const char* no = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      SendAll(s, no, strlen(no));
      return;
    }
    tmo = 0;  // no read timeout during a session (the browser pings every second)
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof(tmo));
    BOOL nd = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&nd, sizeof(nd));
    // tailscale serve passes on who is asking; that address identifies the device for approval.
    std::string fwd = HeaderValue(req, "X-Forwarded-For");
    fwd = fwd.substr(0, fwd.find(','));
    while (!fwd.empty() && fwd.back() == ' ') fwd.pop_back();
    HandleWebSocket(s, key, fwd);
    return;
  }

  const unsigned char* body = nullptr;
  size_t len = 0;
  const char* type = "text/plain";
  if (path == "/" || path == "/index.html") {
    body = kWebIndex; len = kWebIndexSize; type = "text/html; charset=utf-8";
  } else if (path == "/manifest.json") {
    body = kWebManifest; len = kWebManifestSize; type = "application/manifest+json";
  } else if (path == "/icon.svg") {
    body = kWebIcon; len = kWebIconSize; type = "image/svg+xml";
  }
  std::string head;
  if (body) {
    head = std::string("HTTP/1.1 200 OK\r\nContent-Type: ") + type + "\r\nContent-Length: " + std::to_string(len) +
           "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
           "Content-Security-Policy: default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; "
           "img-src 'self' data:; connect-src 'self' wss: ws:\r\nConnection: close\r\n\r\n";
    SendAll(s, head.data(), head.size());
    SendAll(s, (const char*)body, len);
  } else {
    head = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot found";
    SendAll(s, head.data(), head.size());
  }
}

void WebServer::HandleWebSocket(SOCKET s, const std::string& key, const std::string& deviceIp) {
  uint8_t sha[20];
  if (!Sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", sha)) return;
  std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: " + Base64(sha, 20) + "\r\n\r\n";
  if (!SendAll(s, resp.data(), resp.size())) return;

  WebSession ws(s);
  ws.deviceIp = deviceIp;
  uint8_t hostNonce[32];
  auto sendChallenge = [&] {
    RandomBytes(hostNonce, 32);
    auto c = host_->GetWebChallenge();
    ws.SendText("{\"t\":\"challenge\",\"host\":\"" + JEsc(c.hostName) + "\",\"salt\":\"" + ToHex(c.salt, 16) +
                "\",\"iters\":" + std::to_string(c.iterations) + ",\"nonce\":\"" + ToHex(hostNonce, 32) +
                "\",\"busy\":" + (c.busy ? "true" : "false") + "}");
  };
  sendChallenge();

  bool inSession = false;
  std::string msg, frame;
  int opcode = 0;
  for (;;) {
    uint8_t h[2];
    if (!RecvAll(s, h, 2)) break;
    const bool fin = h[0] & 0x80;
    const int op = h[0] & 0x0F;
    uint64_t n = h[1] & 0x7F;
    if (n == 126) {
      uint8_t e[2];
      if (!RecvAll(s, e, 2)) break;
      n = (uint64_t)e[0] << 8 | e[1];
    } else if (n == 127) {
      uint8_t e[8];
      if (!RecvAll(s, e, 8)) break;
      n = 0;
      for (int i = 0; i < 8; ++i) n = n << 8 | e[i];
    }
    if (n > (1u << 20)) break;
    uint8_t mask[4] = {};
    if ((h[1] & 0x80) && !RecvAll(s, mask, 4)) break;
    frame.resize((size_t)n);
    if (n && !RecvAll(s, &frame[0], (size_t)n)) break;
    for (size_t i = 0; i < n; ++i) frame[i] ^= mask[i & 3];

    if (op == 8) break;                                      // close
    if (op == 9) { ws.Push({10, frame, false}); continue; }  // ping -> pong
    if (op == 10) continue;                                  // pong
    if (op != 0) { opcode = op; msg.clear(); }               // first fragment
    if (msg.size() + frame.size() > (1u << 20)) break;
    msg += frame;
    if (!fin) continue;

    if (opcode == 2 && inSession && !msg.empty() && (uint8_t)msg[0] == 3) {
      size_t cnt = (msg.size() - 1) / sizeof(InputEvent);
      std::vector<InputEvent> evs(cnt);
      memcpy(evs.data(), msg.data() + 1, cnt * sizeof(InputEvent));
      host_->WebInput(evs.data(), cnt);
      continue;
    }
    if (opcode != 1) continue;
    const std::string t = JStr(msg, "t");
    if (t == "ping") {
      if (inSession) host_->WebAlive();
      char b[96];
      snprintf(b, sizeof(b), "{\"t\":\"pong\",\"ts\":%.3f}", JNum(msg, "ts"));
      ws.SendText(b);
    } else if (t == "key") {
      if (inSession) host_->WebRequestKeyframe();
    } else if (t == "bye") {
      break;
    } else if (t == "auth" && !inSession) {
      uint8_t cn[32], proof[32], hostProof[32];
      if (!FromHex(JStr(msg, "cn"), cn, 32) || !FromHex(JStr(msg, "proof"), proof, 32)) break;
      std::string why;
      if (!host_->VerifyWebAuth(cn, hostNonce, proof, hostProof, &why)) {
        ws.SendText("{\"t\":\"reject\",\"reason\":\"password\",\"text\":\"" + JEsc(why) + "\"}");
        sendChallenge();  // fresh nonce for the next attempt
        continue;
      }
      ws.name = JStr(msg, "name");
      if (ws.name.empty()) ws.name = "Web browser";
      if (!host_->BeginWebSession(&ws, (int)JNum(msg, "w"), (int)JNum(msg, "h"), (int)JNum(msg, "fps", 60), &why)) {
        ws.SendText("{\"t\":\"reject\",\"reason\":\"busy\",\"text\":\"" + JEsc(why) + "\"}");
        sendChallenge();
        continue;
      }
      inSession = true;
      ws.SendText("{\"t\":\"welcome\",\"host\":\"" + JEsc(host_->GetWebChallenge().hostName) + "\",\"proof\":\"" +
                  ToHex(hostProof, 32) + "\"}");
    }
  }
  if (inSession) host_->EndWebSession(&ws, "browser disconnected");
  ws.Close();
}

}  // namespace td
