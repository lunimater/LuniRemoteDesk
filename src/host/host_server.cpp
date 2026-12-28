#include "host_server.h"
#include "../common/upnp.h"

#include <wtsapi32.h>

#include <objbase.h>

#include <mmsystem.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "../common/paths.h"
#include "../common/tailscale.h"
#include "../common/fec.h"
#include "../common/util.h"
#include "../common/wol.h"
#include "capture_dxgi.h"
#include "cursor_shape.h"
#include "game_mouse.h"
#include "gpu_scaler.h"
#include "video_encoder.h"

namespace td {

constexpr uint32_t kPbkdf2Iterations = 200000;
// A guest that goes silent keeps its session this long (Wi-Fi dropouts, network
// switches), then it is ended. After kStallUs of silence the video is paused.
// The client restarts its connection after 30 seconds without contact; the
// extra 30 seconds here let that reconnect take over this session, so the PC
// is not locked in between. Privacy mode stays on the whole time.
constexpr uint64_t kSessionTimeoutUs = 60'000'000;
constexpr uint64_t kStallUs = 2'000'000;

void HostServer::SetPassword(Config& cfg, const std::string& password) {
  uint8_t salt[16], key[32];
  RandomBytes(salt, sizeof(salt));
  Pbkdf2Sha256(password, salt, sizeof(salt), kPbkdf2Iterations, key);
  cfg.Set("password", "");
  cfg.Set("password_salt", ToHex(salt, 16));
  cfg.Set("password_key", ToHex(key, 32));
  cfg.Save();
}

bool HostServer::Start(const std::string& configPath) {
  Stop();
  error_.clear();
  cfg_.Load(configPath, kHostDefaults);
  UpnpStart(configPath);
  UpnpSetWanted(cfg_.GetBool("upnp", false));

  if (!cfg_.Get("password").empty()) SetPassword(cfg_, cfg_.Get("password"));
  if (!FromHex(cfg_.Get("password_salt"), salt_, 16) || !FromHex(cfg_.Get("password_key"), pwKey_, 32)) {
    error_ = "Set a host password first (Hosting > Security).";
    Log("host: %s", error_.c_str());
    return false;
  }
  if (!cfg_.GetBool("hosting_enabled", true)) {
    error_ = "Hosting is disabled.";
    return false;
  }
  NetInit();
  {
    std::string dir = configPath.substr(0, configPath.find_last_of("\\/"));
    speakers_.SetMarkerPath(dir + "\\speakers-muted.flag");
    speakers_.RecoverIfNeeded();
    defaultMic_.SetMarkerPath(dir + "\\default-mic.flag");
    defaultMic_.RecoverIfNeeded();
    vdisplay_.SetMarkerPath(dir + "\\virtual-display.flag");
    vdisplay_.RecoverIfNeeded();
  }
  // "Host Start Port": use the first free port in [start, start + kHostPortSpan).
  int start = cfg_.GetInt("host_port", kDefaultHostPort);
  if (start <= 1024 || start > 65535 - kHostPortSpan) start = kDefaultHostPort;
  int port = 0;
  for (int p = start; p < start + kHostPortSpan && !port; ++p)
    if (sock_.Open((uint16_t)p)) port = p;
  if (!port) {
    error_ = "Could not open any UDP port from " + std::to_string(start) + " to " +
             std::to_string(start + kHostPortSpan - 1) + ".";
    Log("host: %s", error_.c_str());
    return false;
  }
  port_ = port;
  std::string ts = TailscaleSelfIPv4();
  listen_ = ts.empty() ? "port " + std::to_string(port) : ts + ":" + std::to_string(port);
  if (ts.empty() && cfg_.GetBool("tailscale_only", true))
    Log("host: Tailscale address not found; only tailnet clients are accepted, so start Tailscale");
  Log("host: listening on %s (tailscale_only=%d)", listen_.c_str(), cfg_.GetBool("tailscale_only", true));
  running_ = true;
  net_ = std::thread([this] { NetLoop(); });
  if (cfg_.GetBool("web_access", false)) webServer_.Start(this, (uint16_t)cfg_.GetInt("web_port", 47880));
  return true;
}

// ------------------------------------------------------------------ web guests

HostServer::WebChallenge HostServer::GetWebChallenge() {
  WebChallenge c;
  memcpy(c.salt, salt_, 16);
  c.iterations = kPbkdf2Iterations;
  std::string name = cfg_.Get("host_name");
  c.hostName = name.empty() ? ComputerName() : name;
  c.busy = streaming_;
  return c;
}

bool HostServer::VerifyWebAuth(const uint8_t cn[32], const uint8_t hn[32], const uint8_t proof[32], uint8_t hostProof[32],
                               std::string* why) {
  std::lock_guard<std::mutex> lk(webAuthMu_);
  const uint64_t now = NowUs();
  if (webFailures_ >= 5 && now - webLastFailUs_ < 60'000'000ull) {
    *why = "Too many wrong passwords. Try again in a minute.";
    return false;
  }
  uint8_t expect[32];
  HandshakeMac(pwKey_, "td-client", cn, hn, expect);
  if (!ConstantTimeEqual(expect, proof, 32)) {
    webFailures_ = now - webLastFailUs_ > 300'000'000ull ? 1 : webFailures_ + 1;
    webLastFailUs_ = now;
    Log("web: wrong password from a browser");
    *why = "Wrong password.";
    return false;
  }
  webFailures_ = 0;
  HandshakeMac(pwKey_, "td-host", cn, hn, hostProof);
  return true;
}

bool HostServer::BeginWebSession(WebSession* ws, int maxW, int maxH, int fps, std::string* why) {
  std::lock_guard<std::recursive_mutex> lk(sessionMu_);
  if (!cfg_.GetBool("web_access", false)) {
    *why = "Web access is turned off on this PC.";
    return false;
  }
  if (!ws->deviceIp.empty() && !DeviceApproved(ws->deviceIp, ws->name)) {
    *why = "This device is not approved on the host yet. Approve it on the host PC (Hosting > Security > Devices), then try again.";
    return false;
  }
  if (streaming_) {
    *why = "Someone else is connected to this PC right now.";
    return false;
  }
  cfg_.Load(cfg_.Path(), kHostDefaults);
  chan_.reset();
  peer_ = Endpoint{};
  fps_ = std::clamp(fps > 0 ? fps : 60, 10, 120);
  maxKbps_ = std::max(2000, cfg_.GetInt("web_bitrate_mbps", 20) * 1000);
  targetKbps_ = maxKbps_;
  hevc_ = false;  // H.264 decodes in every browser
  av1_ = false;
  maxW_ = std::clamp(maxW, 0, 7680);
  maxH_ = std::clamp(maxH, 0, 4320);
  audioCodec_ = AudioCodec::Opus;
  reqScreenW_ = reqScreenH_ = reqScreenHz_ = 0;
  reqFlags_ = 0;
  {
    std::lock_guard<std::mutex> slk(statsMu_);
    guestName_ = ws->name + " (web)";
  }
  web_ = ws;
  Log("host: %s connected through the browser (%d fps, H.264, up to %d Mbps, fits %dx%d)", guestName_.c_str(), fps_,
      maxKbps_ / 1000, (int)maxW_, (int)maxH_);
  BeginCommon();
  return true;
}

void HostServer::EndWebSession(WebSession* ws, const char* why) {
  std::lock_guard<std::recursive_mutex> lk(sessionMu_);
  if (web_ != ws || !streaming_) return;
  endingFromWeb_ = true;
  EndSession(why, ControlKind::Bye);
  endingFromWeb_ = false;
}

// Guest keyboard/mouse input, after the "Allowed apps" check.
void HostServer::Inject(const InputEvent& e) {
  if (appFilter_.Allows(e)) {
    injector_.Apply(e);
    return;
  }
  const uint64_t now = NowUs();
  if (now - appNoteUs_ < 3'000'000) return;  // tell the guest why nothing happens, at most every 3 s
  appNoteUs_ = now;
  if (WebSession* w = web_) {
    w->SendText("{\"t\":\"note\",\"text\":\"The host only allows control inside certain apps. This window isn't one of them.\"}");
  } else {
    ControlMsg m{};
    m.kind = (uint8_t)ControlKind::AppLimit;
    SendSealed(PacketType::Control, &m, sizeof(m));
  }
}

void HostServer::WebInput(const InputEvent* ev, size_t n) {
  if (!streaming_ || !web_) return;
  lastRecvUs_ = lastInputUs_ = NowUs();
  if (rectDirty_) {
    std::lock_guard<std::mutex> lk(rectMu_);
    injector_.SetTargetRect(rect_);
    rectDirty_ = false;
  }
  FollowInputDesktop();
  std::lock_guard<std::mutex> lk(injMu_);
  for (size_t i = 0; i < n; ++i) {
    if (ev[i].kind >= (uint8_t)InputKind::Gamepad && ev[i].kind <= (uint8_t)InputKind::GamepadRemove)
      HandleGamepad(ev[i]);
    else
      Inject(ev[i]);
  }
}

void HostServer::Stop() {
  if (!running_) return;
  running_ = false;
  if (net_.joinable()) net_.join();  // NetLoop ends the session on exit
  webServer_.Stop();
  sock_.Close();
  Log("host: stopped");
}

void HostServer::Kick() { kickRequested_ = true; }

HostStatus HostServer::Status() {
  HostStatus s;
  s.running = running_;
  s.error = error_;
  s.listenAddress = listen_;
  s.port = port_;
  s.guestConnected = streaming_;
  s.privacyActive = privacy_.Active();
  s.targetKbps = targetKbps_;
  s.chroma444 = streaming_ && is444_;
  s.virtualDisplay = vdisplay_.Active();
  s.fecPct = streaming_ ? (int)fecPct_ : 0;
  s.micDevice = mic_.Device();
  s.micReceiving = streaming_ && micPackets_ > 0;
  std::lock_guard<std::mutex> lk(statsMu_);
  uint64_t now = NowUs();
  if (now - statTimeUs_ > 1'000'000) {
    uint64_t b = bytesSent_, f = framesSent_;
    double dt = (now - statTimeUs_) / 1e6;
    if (statTimeUs_) {
      mbps_measured_ = (b - statBytes_) * 8 / dt / 1e6;
      fps_measured_ = (f - statFrames_) / dt;
    }
    statBytes_ = b;
    statFrames_ = f;
    statTimeUs_ = now;
  }
  s.fps = streaming_ ? fps_measured_ : 0;
  s.mbps = streaming_ ? mbps_measured_ : 0;
  s.guestName = guestName_;
  s.guestAddress = streaming_ ? peer_.ToString() : "";
  s.encoder = encoderName_;
  s.width = width_;
  s.height = height_;
  return s;
}

void HostServer::SendPlain(const Endpoint& to, PacketType t, const void* payload, size_t len) {
  uint8_t buf[kMaxDatagram];
  PacketHeader h{};
  h.type = (uint8_t)t;
  memcpy(buf, &h, sizeof(h));
  memcpy(buf + sizeof(h), payload, len);
  sock_.SendTo(to, buf, sizeof(h) + len);
}

void HostServer::SendSealed(PacketType t, const void* payload, size_t len) {
  if (!chan_) return;
  uint8_t buf[kMaxDatagram];
  size_t n = chan_->Seal(t, payload, len, buf);
  if (n && sock_.SendTo(peer_, buf, n)) bytesSent_ += n;
}

void HostServer::Reject(const Endpoint& to, RejectReason r, const char* text) {
  RejectMsg m{};
  m.reason = (uint8_t)r;
  CopyStr(m.text, sizeof(m.text), text);
  SendPlain(to, PacketType::Reject, &m, sizeof(m));
}

void HostServer::NetLoop() {
  // This thread injects keyboard and mouse input, and to reach the login
  // screen it must be able to move to another desktop, which Windows refuses
  // for a thread that owns a window. Audio libraries started from here would
  // otherwise make it a single-threaded COM apartment (which owns a hidden
  // window). Claiming the multi-threaded apartment first prevents that.
  const bool comOk = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  std::vector<uint8_t> buf(65536);
  while (running_) {
    Endpoint from;
    // Short waits while a guest is connected keep the reliable channel responsive.
    int n = sock_.RecvFrom(buf.data(), buf.size(), from, streaming_ ? 4 : 50);
    uint64_t now = NowUs();
    if (n >= (int)sizeof(PacketHeader)) {
      PacketHeader h;
      memcpy(&h, buf.data(), sizeof(h));
      const uint8_t* body = buf.data() + sizeof(h);
      size_t bodyLen = n - sizeof(h);
      switch ((PacketType)h.type) {
        case PacketType::Hello: HandleHello(from, body, bodyLen); break;
        case PacketType::Auth: HandleAuth(from, body, bodyLen); break;
        case PacketType::WakeRequest: HandleWake(from, body, bodyLen); break;
        case PacketType::Probe: {
          // "Is LuniRemoteDesk here?" from a client's device list. Same rule as
          // for connecting: only tailnet devices get an answer.
          const uint32_t pip = from.HostOrderIp();
          if (cfg_.GetBool("tailscale_only", true) && !IsTailnetIPv4(pip) && !IsLoopbackIPv4(pip)) break;
          uint8_t ok = 1;
          SendPlain(from, PacketType::ProbeAck, &ok, 1);
          break;
        }
        default:
          if (streaming_ && from == peer_) HandleSealed(buf.data(), n);
          break;
      }
    }

    if (streaming_ && chan_ && now - lastInfoUs_ > 1'000'000ull) {
      lastInfoUs_ = now;
      ControlMsg m{};
      m.kind = (uint8_t)ControlKind::BitrateInfo;
      m.value1 = (uint32_t)targetKbps_;
      {
        std::lock_guard<std::mutex> lk(statsMu_);
        m.value2 = ((uint64_t)width_ << 16) | (uint64_t)height_;
      }
      SendSealed(PacketType::Control, &m, sizeof(m));
    }
    if (streaming_ && chan_)
      rel_.Tick(NowUs(), [this](const uint8_t* p, size_t len) { SendSealed(PacketType::Reliable, p, len); });
    // Re-read the clock: handling the packet may have just set lastRecvUs_ to a
    // later time than `now`, and unsigned subtraction would wrap around.
    now = NowUs();
    if (streaming_) {
      const uint64_t silent = now > lastRecvUs_ ? now - lastRecvUs_ : 0;
      if (silent > kSessionTimeoutUs) {
        EndSession("guest timed out (no contact for 60 seconds)", ControlKind::Bye);
      } else if (silent > kStallUs && !stalled_) {
        stalled_ = true;
        {
          std::lock_guard<std::mutex> ilk(injMu_);
          injector_.ReleaseAll();  // no stuck keys or buttons while the guest is away
        }
        Log("host: no contact with the guest; keeping the session for up to 60 seconds");
      } else if (silent < kStallUs && stalled_) {
        stalled_ = false;
        keyRequested_ = true;  // start the picture again from a full frame
        Log("host: the guest is back");
      }
      int idleMin = cfg_.GetInt("idle_kick_minutes", 0);
      if (streaming_ && idleMin >= 5 && now > lastInputUs_ && now - lastInputUs_ > (uint64_t)idleMin * 60'000'000ull)
        EndSession("guest idle", ControlKind::Kicked);
      if (streaming_ && kickRequested_) EndSession("kicked by host", ControlKind::Kicked);
    }
    kickRequested_ = false;
  }
  EndSession("host stopped", ControlKind::Bye);
  if (comOk) CoUninitialize();
}

void HostServer::HandleHello(const Endpoint& from, const uint8_t* p, size_t n) {
  if (n < sizeof(HelloMsg)) return;
  HelloMsg hello;
  memcpy(&hello, p, sizeof(hello));
  hello.clientName[63] = 0;
  uint32_t ip = from.HostOrderIp();
  if (cfg_.GetBool("tailscale_only", true) && !IsTailnetIPv4(ip) && !IsLoopbackIPv4(ip)) {
    Log("host: refused %s (not a Tailscale address)", from.ToString().c_str());
    Reject(from, RejectReason::NotTailnet, "This host only accepts connections over Tailscale.");
    return;
  }
  if (hello.version != kProtocolVersion) {
    Reject(from, RejectReason::Version, "Protocol version mismatch; update LuniRemoteDesk on both PCs.");
    return;
  }
  auto f = failures_.find(ip);
  if (f != failures_.end() && f->second.first >= 5 && NowUs() - f->second.second < 60'000'000ull) {
    Reject(from, RejectReason::Locked, "Too many wrong passwords. Try again in a minute.");
    return;
  }
  // Busy, unless it is the same device coming back after its connection dropped.
  if (streaming_ && from != peer_ && !(stalled_ && !web_ && from.HostOrderIp() == peer_.HostOrderIp())) {
    Reject(from, RejectReason::Busy, "Another guest is connected.");
    return;
  }
  // Re-use the challenge if this is a retransmit of the same hello.
  if (!(pending_.valid && pending_.ep == from && memcmp(pending_.clientNonce, hello.clientNonce, 32) == 0)) {
    pending_.ep = from;
    memcpy(pending_.clientNonce, hello.clientNonce, 32);
    memcpy(pending_.clientName, hello.clientName, 64);
    RandomBytes(pending_.hostNonce, 32);
    pending_.timeUs = NowUs();
    pending_.valid = true;
  }
  ChallengeMsg c{};
  memcpy(c.hostNonce, pending_.hostNonce, 32);
  memcpy(c.salt, salt_, 16);
  c.pbkdf2Iterations = kPbkdf2Iterations;
  std::string name = cfg_.Get("host_name");
  CopyStr(c.hostName, sizeof(c.hostName), name.empty() ? ComputerName() : name);
  SendPlain(from, PacketType::Challenge, &c, sizeof(c));
}

void HostServer::HandleAuth(const Endpoint& from, const uint8_t* p, size_t n) {
  if (n < sizeof(AuthMsg)) return;
  AuthMsg a;
  memcpy(&a, p, sizeof(a));
  // Retransmitted auth for the session we already started: resend Welcome.
  if (streaming_ && from == peer_ && ConstantTimeEqual(a.proof, sessionClientProof_, 32)) {
    SendPlain(from, PacketType::Welcome, &welcome_, sizeof(welcome_));
    return;
  }
  if (!pending_.valid || pending_.ep != from || NowUs() - pending_.timeUs > 30'000'000ull) return;
  uint8_t expect[32];
  HandshakeMac(pwKey_, "td-client", pending_.clientNonce, pending_.hostNonce, expect);
  if (!ConstantTimeEqual(expect, a.proof, 32)) {
    auto& f = failures_[from.HostOrderIp()];
    f.first = NowUs() - f.second > 300'000'000ull ? 1 : f.first + 1;
    f.second = NowUs();
    pending_.valid = false;
    Log("host: wrong password from %s", from.ToString().c_str());
    Reject(from, RejectReason::BadPassword, "Wrong password.");
    return;
  }
  failures_.erase(from.HostOrderIp());
  {
    const std::string full = from.ToString();
    if (!DeviceApproved(full.substr(0, full.find(':')), std::string(pending_.clientName, strnlen(pending_.clientName, 64)))) {
      pending_.valid = false;
      Reject(from, RejectReason::NotApproved,
             "This device is not approved. Allow it on the host (Hosting > Security > Devices) and reconnect.");  // must fit RejectMsg::text (95 characters)
      return;
    }
  }
  memcpy(sessionClientProof_, a.proof, 32);
  // The same device reconnecting after a dropout replaces its old session; no need to lock the PC for that.
  if (streaming_) EndSession("the guest reconnected", ControlKind::Bye, false);
  StartSession(from, a);
}

// ---- device approval ----
// host.ini:  approved_devices = ip|name;ip|name     pending_devices = ip|name;...
// (written here and by the app's Hosting > Security page; both go through the same file)
static std::vector<std::pair<std::string, std::string>> ParseDevices(const std::string& s) {
  std::vector<std::pair<std::string, std::string>> out;
  size_t pos = 0;
  while (pos < s.size()) {
    size_t end = s.find(';', pos);
    if (end == std::string::npos) end = s.size();
    const std::string item = s.substr(pos, end - pos);
    const size_t bar = item.find('|');
    if (!item.empty()) out.push_back({item.substr(0, bar), bar == std::string::npos ? "" : item.substr(bar + 1)});
    pos = end + 1;
  }
  return out;
}

static std::string JoinDevices(const std::vector<std::pair<std::string, std::string>>& v) {
  std::string out;
  for (auto& d : v) {
    std::string name = d.second;
    for (char& ch : name)
      if (ch == ';' || ch == '|' || ch == '\n' || ch == '\r') ch = ' ';
    out += (out.empty() ? "" : ";") + d.first + "|" + name;
  }
  return out;
}

static std::atomic<bool> gAsking{false};  // one question on screen at a time

bool HostServer::DeviceApproved(const std::string& ip, const std::string& name) {
  cfg_.Load(cfg_.Path(), kHostDefaults);  // the list may just have been changed in the app
  if (!cfg_.GetBool("require_approval", true)) return true;
  const bool selfTest = cfg_.GetBool("selftest", false);  // the self-test checks this logic over the loopback address
  if (ip == "127.0.0.1" && !selfTest) return true;  // this PC itself
  auto approved = ParseDevices(cfg_.Get("approved_devices"));
  for (auto& d : approved)
    if (d.first == ip) return true;
  if (approved.empty()) {
    // Nothing approved yet: the first device that knows the password is trusted and remembered.
    // (Also what keeps existing setups working after updating to a version with approval.)
    approved.push_back({ip, name});
    cfg_.Set("approved_devices", JoinDevices(approved));
    cfg_.Save();
    Log("host: %s (%s) is the first device and was approved automatically", name.c_str(), ip.c_str());
    return true;
  }
  // Remember the request for the app's list, and ask whoever is at the PC (or connected to it).
  auto pending = ParseDevices(cfg_.Get("pending_devices"));
  bool known = false;
  for (auto& d : pending) known |= d.first == ip;
  if (!known) {
    pending.push_back({ip, name});
    if (pending.size() > 8) pending.erase(pending.begin());
    cfg_.Set("pending_devices", JoinDevices(pending));
    cfg_.Save();
  }
  Log("host: %s (%s) knows the password but is not an approved device; asking", name.c_str(), ip.c_str());
  if (!selfTest && !gAsking.exchange(true)) {
    const std::string path = cfg_.Path();
    std::thread([path, ip, name] {
      DWORD session = 0, answer = 0;
      ProcessIdToSessionId(GetCurrentProcessId(), &session);
      std::wstring title = L"LuniRemoteDesk: new device";
      std::wstring text = L"\"" + Widen(name) + L"\" (" + Widen(ip) + L") knows the password and wants to connect to this PC.\n\n"
                          L"Allow this device from now on?\n\nIf you don't recognise it, choose No and change the host password.";
      const BOOL ok = WTSSendMessageW(WTS_CURRENT_SERVER_HANDLE, session, title.data(), (DWORD)(title.size() * sizeof(wchar_t)),
                                      text.data(), (DWORD)(text.size() * sizeof(wchar_t)),
                                      MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST, 120, &answer, TRUE);
      if (ok && (answer == IDYES || answer == IDNO)) {
        Config cfg;
        cfg.Load(path, kHostDefaults);
        auto pend = ParseDevices(cfg.Get("pending_devices"));
        for (size_t i = 0; i < pend.size(); ++i)
          if (pend[i].first == ip) { pend.erase(pend.begin() + i); break; }
        cfg.Set("pending_devices", JoinDevices(pend));
        if (answer == IDYES) {
          auto appr = ParseDevices(cfg.Get("approved_devices"));
          bool have = false;
          for (auto& d : appr) have |= d.first == ip;
          if (!have) appr.push_back({ip, name});
          cfg.Set("approved_devices", JoinDevices(appr));
        }
        cfg.Save();
        Log("host: %s (%s) was %s at this PC", name.c_str(), ip.c_str(), answer == IDYES ? "approved" : "refused");
      }
      gAsking = false;
    }).detach();  // uses nothing of this object, so it may outlive a host restart
  }
  return false;
}

void HostServer::StartSession(const Endpoint& from, const AuthMsg& auth) {
  std::lock_guard<std::recursive_mutex> lk(sessionMu_);
  cfg_.Load(cfg_.Path(), kHostDefaults);  // settings changed in the app apply from the next connection
  appFilter_.Configure(cfg_.GetBool("allowed_apps_on", false), cfg_.Get("allowed_apps"));
  web_ = nullptr;
  uint8_t key[32];
  HandshakeMac(pwKey_, "td-session", pending_.clientNonce, pending_.hostNonce, key);
  uint32_t sid;
  RandomBytes(&sid, sizeof(sid));
  chan_ = std::make_unique<SecureChannel>();
  if (!chan_->Init(key, sid, 0)) {
    chan_.reset();
    return;
  }
  SecureZeroMemory(key, sizeof(key));
  peer_ = from;
  memcpy(sessionClientNonce_, pending_.clientNonce, 32);

  const StreamRequest& rq = auth.request;
  fps_ = rq.fps ? rq.fps : cfg_.GetInt("fps", 120);
  fps_ = std::clamp(fps_, 10, 240);
  maxKbps_ = cfg_.GetInt("bandwidth_mbps", 50) * 1000;
  if (rq.maxBitrateKbps) maxKbps_ = std::min<int>(maxKbps_, (int)rq.maxBitrateKbps);
  maxKbps_ = std::max(maxKbps_, 2000);
  targetKbps_ = maxKbps_;
  // A guest that asks for AV1 gets H.265 if AV1 isn't possible here, and H.264 after that.
  av1_ = rq.codec == (uint8_t)VideoCodec::AV1 && cfg_.GetBool("allow_av1", true);
  no10Bit_ = false;
  hevc_ = rq.codec >= (uint8_t)VideoCodec::HEVC && cfg_.GetBool("allow_hevc", true);
  maxW_ = rq.maxWidth;
  maxH_ = rq.maxHeight;
  audioCodec_ = (AudioCodec)rq.audioCodec;
  reqScreenW_ = rq.screenWidth;
  reqScreenH_ = rq.screenHeight;
  reqScreenHz_ = rq.screenHz;
  reqFlags_ = rq.flags;

  welcome_ = WelcomeMsg{};
  welcome_.session = sid;
  HandshakeMac(pwKey_, "td-host", pending_.clientNonce, pending_.hostNonce, welcome_.proof);
  welcome_.fps = (uint16_t)fps_;
  welcome_.codec = hevc_ ? 1 : 0;
  welcome_.audioCodec = (uint8_t)audioCodec_;
  welcome_.bitrateKbps = (uint32_t)maxKbps_;
  std::string name = cfg_.Get("host_name");
  CopyStr(welcome_.hostName, sizeof(welcome_.hostName), name.empty() ? ComputerName() : name);
  pending_.valid = false;

  {
    std::lock_guard<std::mutex> lk(statsMu_);
    guestName_ = std::string(pending_.clientName, strnlen(pending_.clientName, 64));
  }
  SendPlain(from, PacketType::Welcome, &welcome_, sizeof(welcome_));
  Log("host: guest asks for at most %dx%d (0 = native)", (int)maxW_, (int)maxH_);
  Log("host: %s connected from %s (%d fps, %s, up to %d Mbps)", guestName_.c_str(), from.ToString().c_str(),
      fps_, av1_ ? "AV1" : hevc_ ? "HEVC" : "H.264", maxKbps_ / 1000);
  BeginCommon();
}

// Session start shared by desktop (UDP) and browser (WebSocket) guests.
void HostServer::History(const std::string& line) {
  std::string path = cfg_.Path();
  path = path.substr(0, path.find_last_of("\\/") + 1) + "sessions.log";
  SYSTEMTIME t;
  GetLocalTime(&t);
  char stamp[40];
  snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
  if (FILE* f = _wfopen(Widen(path).c_str(), L"ab")) {
    fprintf(f, "%s | %s\r\n", stamp, line.c_str());
    fclose(f);
  }
}

void HostServer::BeginCommon() {
  {
    // Who is connecting, for the session history and the "someone connected" notice.
    std::string name, addr;
    {
      std::lock_guard<std::mutex> lk(statsMu_);
      name = guestName_;
    }
    if (WebSession* ws = web_.load()) addr = ws->deviceIp.empty() ? "browser" : ws->deviceIp + ", browser";
    else { addr = peer_.ToString(); addr = addr.substr(0, addr.find(':')); }
    historyWho_ = (name.empty() ? "A device" : name) + " (" + addr + ")";
    sessionStartedUs_ = NowUs();
    if (!cfg_.GetBool("selftest", false) && addr != "127.0.0.1") History("connected | " + historyWho_);
  }
  lastRecvUs_ = lastInputUs_ = lastRateChangeUs_ = NowUs();
  lastInputSeq_ = 0;
  gamepadWarned_ = false;
  gamepads_.SetRumbleCallback([this](int index, uint8_t large, uint8_t small) {
    if (!streaming_ || web_) return;  // browsers get no rumble
    ControlMsg m{};
    m.kind = (uint8_t)ControlKind::GamepadRumble;
    m.value1 = (uint32_t)index;
    m.value2 = ((uint64_t)large << 8) | small;
    SendSealed(PacketType::Control, &m, sizeof(m));
  });
  keyRequested_ = true;
  lastMicSeq_ = 0;
  lossAvg_ = 0;
  is444_ = false;
  {
    const std::string lr = cfg_.Get("loss_recovery", "auto");
    fecPct_ = web_ ? 0 : lr == "off" ? 0 : lr == "auto" ? 5 : std::clamp(atoi(lr.c_str()), 0, 50);
  }
  SetupDisplay();
  streaming_ = true;

  // Bitrate ceiling: start from what this guest's connection managed last time (within half an hour).
  ceilingKbps_ = lastGoodKbps_ = maxKbps_;
  mildLossRun_ = lossHits_ = provenKbps_ = futileCuts_ = rateBeforeCuts_ = 0;
  bestRttMs_ = slowRun_ = 0;
  cleanBusyUs_ = rateStampUs_ = rateStampBytes_ = 0;
  lastCutUs_ = holdCutsUntilUs_ = 0;
  lastCutDelivered_ = 0;
  lastLossUs_ = lastProbeUs_ = 0;
  probeWaitUs_ = 20'000'000ull;
  fecHold_ = 0;
  fecHoldUntilUs_ = 0;
  if (chan_) {
    auto it = learnedKbps_.find(peer_.HostOrderIp());
    if (it != learnedKbps_.end() && NowUs() - it->second.second < 1'800'000'000ull && it->second.first < maxKbps_) {
      ceilingKbps_ = std::max(std::max(3000, maxKbps_ / 6), it->second.first);
      targetKbps_ = ceilingKbps_;
      lastLossUs_ = NowUs();
      Log("host: starting at %d Mbps, which this guest's connection carried last time (limit %d)", ceilingKbps_ / 1000,
          maxKbps_ / 1000);
    }
  }
  if (chan_) {  // desktop guest: reliable side channel
    rel_.Reset();
    rel_.SetRateLimit((size_t)std::clamp(cfg_.GetInt("transfer_mbps", 20), 1, 200) * 125000);
    micPackets_ = 0;
    micAs_.clear();
    if (mic_.Start(cfg_.Get("mic_device", "auto")) && cfg_.GetBool("mic_set_default", true))
      micAs_ = defaultMic_.Apply(mic_.Device());
    std::string info = "mac=" + MacsToString(LocalMacs()) + "\n";
    info += "displays=" + std::to_string(cfg_.GetBool("allow_display_switch", true) ? (int)DxgiCapture::EnumerateDisplays().size() : 1) +
            "\ndisplay=" + std::to_string(cfg_.GetInt("display", 0)) + "\n";
    info += std::string("files=") + (cfg_.GetBool("file_transfer", true) ? "1" : "0") + "\n";
    info += std::string("clipboard=") + (cfg_.GetBool("clipboard_sync", true) ? "1" : "0") + "\n";
    info += "mic=" + mic_.Device() + "\n";
    info += "micas=" + micAs_ + "\n";
    info += std::string("vdisplay=") + (vdisplay_.Active() ? "1" : "0") + "\n";
    info += "xfer=" + std::to_string(std::clamp(cfg_.GetInt("transfer_mbps", 20), 1, 200)) + "\n";
    rel_.Send((uint8_t)RelMsg::HostInfo, info.data(), info.size());
    if (cfg_.GetBool("clipboard_sync", true)) {
      clipboard_.Start([this](uint8_t format, std::vector<uint8_t>& data) {
        if (!streaming_ || !chan_) return;
        std::vector<uint8_t> m(1 + data.size());
        m[0] = format;
        memcpy(m.data() + 1, data.data(), data.size());
        rel_.Send((uint8_t)RelMsg::Clipboard, m.data(), m.size());
      });
    }
  }

  if (cfg_.GetBool("privacy_mode", true)) {
    if (!privacy_.Enable(cfg_.GetBool("privacy_block_local_input", true), Widen(cfg_.Get("privacy_message"))))
      Log("host: privacy mode could not be enabled");
  }
  video_ = std::thread([this] { VideoLoop(); });
  if (cfg_.GetBool("audio", true)) {
    const bool muteHost = cfg_.GetBool("mute_host_audio", true);
    audio_.Start(audioCodec_, [this](AudioCodec c, const uint8_t* d, size_t len, int samples) {
      if (!streaming_) return;
      if (WebSession* w = web_) {
        w->QueueAudio((uint8_t)c, d, len);
        return;
      }
      if (len + sizeof(AudioHeader) > kMaxPayload) return;
      uint8_t buf[kMaxPayload];
      AudioHeader h{audioSeq_++, (uint16_t)samples, (uint8_t)c, 2};
      memcpy(buf, &h, sizeof(h));
      memcpy(buf + sizeof(h), d, len);
      SendSealed(PacketType::Audio, buf, sizeof(h) + len);
    }, /*preferProcessLoopback=*/true);
    if (muteHost) {
      // Only mute when audio is captured per app: device loopback is silenced
      // by a speaker mute on some audio drivers.
      if (audio_.WaitForSource(1500) == AudioCapture::Source::ProcessLoopback)
        speakers_.Mute();
      else
        Log("audio: not muting host speakers (per-app capture unavailable; muting could silence the stream)");
    }
  }
}

void HostServer::EndSession(const char* why, ControlKind notify, bool lock) {
  std::lock_guard<std::recursive_mutex> lk(sessionMu_);
  if (!streaming_) return;
  if (sessionStartedUs_ && historyWho_.find("(127.0.0.1)") == std::string::npos && !cfg_.GetBool("selftest", false)) {
    const uint64_t secs = (NowUs() - sessionStartedUs_) / 1'000'000ull;
    char dur[48];
    if (secs < 90) snprintf(dur, sizeof(dur), "%llu s", (unsigned long long)secs);
    else snprintf(dur, sizeof(dur), "%llu min", (unsigned long long)((secs + 30) / 60));
    History("ended     | " + historyWho_ + " | " + dur + " | " + why);
  }
  sessionStartedUs_ = 0;
  WebSession* web = web_;
  if (web) {
    web->SendText(notify == ControlKind::Kicked ? "{\"t\":\"bye\",\"text\":\"The host ended the session.\"}"
                                                : "{\"t\":\"bye\",\"text\":\"The host closed the connection.\"}");
  }
  if (chan_) {
    ControlMsg m{};
    m.kind = (uint8_t)notify;
    for (int i = 0; i < 3; ++i) SendSealed(PacketType::Control, &m, sizeof(m));
  }
  streaming_ = false;
  if (video_.joinable()) video_.join();
  clipboard_.Stop();
  mic_.Stop();
  defaultMic_.Restore();
  files_.Abort();
  audio_.Stop();
  speakers_.Restore();
  gamepads_.Shutdown();  // unplug the virtual controllers
  bool hadPrivacy = privacy_.Active();
  privacy_.Disable();
  {
    std::lock_guard<std::mutex> ilk(injMu_);
    injector_.ReleaseAll();
  }
  if (chan_) {  // remember what this guest's connection could carry
    if (ceilingKbps_ > 0 && ceilingKbps_ < maxKbps_) learnedKbps_[peer_.HostOrderIp()] = {ceilingKbps_, NowUs()};
    else learnedKbps_.erase(peer_.HostOrderIp());
  }
  chan_.reset();
  web_ = nullptr;
  modeSwitch_.Restore();
  vdisplay_.Restore();
  sessionDisplay_.clear();
  if (web && !endingFromWeb_) {
    Sleep(50);  // let the goodbye message go out
    web->Close();
  }
  Log("host: session ended (%s)", why);
  stalled_ = false;
  if (lock && (hadPrivacy || cfg_.GetBool("lock_on_disconnect", true))) LockWorkStation();
}

void HostServer::HandleSealed(uint8_t* pkt, size_t n) {
  PacketHeader h;
  uint8_t* p;
  size_t len;
  if (!chan_ || !chan_->Open(pkt, n, h, p, len)) return;
  lastRecvUs_ = NowUs();
  switch ((PacketType)h.type) {
    case PacketType::Input: {
      if (len < sizeof(InputPacketHeader)) return;
      InputPacketHeader ih;
      memcpy(&ih, p, sizeof(ih));
      if (ih.inputSeq <= lastInputSeq_) return;  // duplicate copy
      lastInputSeq_ = ih.inputSeq;
      if (ih.count > kMaxInputEvents || sizeof(ih) + ih.count * sizeof(InputEvent) > len) return;
      if (rectDirty_) {
        std::lock_guard<std::mutex> lk(rectMu_);
        injector_.SetTargetRect(rect_);
        rectDirty_ = false;
      }
      lastInputUs_ = NowUs();
      FollowInputDesktop();
      for (int i = 0; i < ih.count; ++i) {
        InputEvent e;
        memcpy(&e, p + sizeof(ih) + i * sizeof(InputEvent), sizeof(e));
        if (e.kind >= (uint8_t)InputKind::Gamepad && e.kind <= (uint8_t)InputKind::GamepadRemove)
          HandleGamepad(e);
        else
          Inject(e);
      }
      break;
    }
    case PacketType::Control: {
      if (len < sizeof(ControlMsg)) return;
      ControlMsg m;
      memcpy(&m, p, sizeof(m));
      HandleControl(m);
      break;
    }
    case PacketType::Reliable:
      rel_.OnPacket(p, len, NowUs(), [this](uint8_t type, std::vector<uint8_t>& data) { HandleReliable(type, data); });
      break;
    case PacketType::Mic: {
      if (len <= sizeof(MicHeader)) return;
      MicHeader mh;
      memcpy(&mh, p, sizeof(mh));
      if (lastMicSeq_ && (int32_t)(mh.seq - lastMicSeq_) <= 0) return;  // late or duplicate
      lastMicSeq_ = mh.seq;
      if (micPackets_++ == 0) {
        // Tell the guest their voice arrives, so problems can be told apart.
        Log("mic: receiving the guest's microphone%s", mic_.Active() ? "" : " (but there is no virtual cable to play it into)");
        const std::string rx = "micrx=1\n";
        rel_.Send((uint8_t)RelMsg::HostInfo, rx.data(), rx.size());
      }
      mic_.Push(p + sizeof(mh), len - sizeof(mh));
      break;
    }
    default:
      break;
  }
}

// Wake-on-LAN relay: another device on the tailnet asks this PC to wake a
// sleeping PC on this PC's local network.
void HostServer::HandleWake(const Endpoint& from, const uint8_t* p, size_t n) {
  if (n < sizeof(WakeMsg) || !cfg_.GetBool("wake_relay", true)) return;
  const uint32_t ip = from.HostOrderIp();
  if (!IsTailnetIPv4(ip) && !IsLoopbackIPv4(ip)) return;  // tailnet members only, whatever tailscale_only says
  const uint64_t now = NowUs();
  if (now - lastWakeUs_ < 300'000ull) return;
  lastWakeUs_ = now;
  WakeMsg w;
  memcpy(&w, p, sizeof(w));
  const int count = std::min<int>(w.count, 4);
  for (int i = 0; i < count; ++i) {
    Mac m;
    memcpy(m.data(), w.mac[i], 6);
    SendMagicPacket(m);
  }
  Log("host: sent %d wake-up packet(s) on the local network for %s", count, from.ToString().c_str());
  uint8_t ok = 1;
  SendPlain(from, PacketType::WakeAck, &ok, 1);
}

void HostServer::SendFileResult(uint32_t id, bool ok, const std::string& text) {
  std::vector<uint8_t> m(5 + text.size());
  memcpy(m.data(), &id, 4);
  m[4] = ok ? 1 : 0;
  memcpy(m.data() + 5, text.data(), text.size());
  rel_.Send((uint8_t)RelMsg::FileResult, m.data(), m.size());
}

void HostServer::HandleReliable(uint8_t type, std::vector<uint8_t>& data) {
  bool done = false, ok = false;
  uint32_t id = 0;
  std::string text;
  switch ((RelMsg)type) {
    case RelMsg::Clipboard:
      if (data.size() > 1 && cfg_.GetBool("clipboard_sync", true))
        clipboard_.SetRemote(data[0], data.data() + 1, data.size() - 1);
      return;
    case RelMsg::FileBegin: text = files_.Begin(data, cfg_.GetBool("file_transfer", true), &done, &ok, &id); break;
    case RelMsg::FileData: text = files_.Data(data, &done, &ok, &id); break;
    case RelMsg::FileEnd: text = files_.End(data, &done, &ok, &id); break;
    default: return;
  }
  if (done) SendFileResult(id, ok, text);
}

// Display changes for this session: virtual display and/or the guest's resolution.
void HostServer::SetupDisplay() {
  sessionDisplay_.clear();
  bool virtualOn = false;
  if (cfg_.GetBool("virtual_display", false)) {
    std::wstring dev;
    std::string err;
    if (vdisplay_.Activate(&dev, &err)) {
      sessionDisplay_ = dev;
      virtualOn = true;
    } else {
      Log("display: virtual display not used: %s", err.c_str());
    }
  }
  // A virtual display has no resolution of its own, so it always takes the guest's.
  const bool match = (reqFlags_ & kStreamMatchResolution) && cfg_.GetBool("allow_match_resolution", true);
  if ((match || virtualOn) && reqScreenW_ >= 640 && reqScreenH_ >= 480) {
    const std::wstring dev = virtualOn ? sessionDisplay_ : DxgiCapture::DeviceNameOf(cfg_.GetInt("display", 0));
    modeSwitch_.Apply(dev, reqScreenW_, reqScreenH_, std::max(reqScreenHz_, fps_));
  }
}

void HostServer::HandleGamepad(const InputEvent& e) {
  PadState s;
  bool ok = true;
  switch ((InputKind)e.kind) {
    case InputKind::Gamepad:
      s.buttons = e.b;
      s.lx = (int16_t)(e.x & 0xFFFF);
      s.ly = (int16_t)((uint32_t)e.x >> 16);
      s.rx = (int16_t)(e.y & 0xFFFF);
      s.ry = (int16_t)((uint32_t)e.y >> 16);
      ok = gamepads_.Update(e.a, s, true, false);
      break;
    case InputKind::GamepadTriggers:
      s.lt = (uint8_t)(e.b & 0xFF);
      s.rt = (uint8_t)(e.b >> 8);
      ok = gamepads_.Update(e.a, s, false, true);
      break;
    case InputKind::GamepadRemove:
      gamepads_.Remove(e.a);
      break;
    default:
      break;
  }
  if (!ok && !gamepadWarned_) {
    gamepadWarned_ = true;
    if (WebSession* w = web_)
      w->SendText("{\"t\":\"note\",\"text\":\"Controllers need the ViGEmBus driver on the PC (Hosting > Video & Audio).\"}");
    ControlMsg m{};
    m.kind = (uint8_t)ControlKind::GamepadUnavailable;
    SendSealed(PacketType::Control, &m, sizeof(m));
  }
}

void HostServer::HandleControl(const ControlMsg& m) {
  switch ((ControlKind)m.kind) {
    case ControlKind::RequestKeyframe:
      keyRequested_ = true;
      break;
    case ControlKind::Delay: {
      // Packet loss is not the only sign of sending too much. A path with big buffers (a Tailscale
      // relay above all) loses nothing: it queues, and everything arrives later and later. So a round
      // trip that stays well above the best one seen in this session also means "too fast".
      const int rtt = (int)m.value1;
      if (rtt <= 0 || rtt > 5000 || web_) break;
      if (bestRttMs_ == 0 || rtt < bestRttMs_) bestRttMs_ = rtt;
      const bool high = rtt > bestRttMs_ * 8 / 5 + 25;
      slowRun_ = high ? slowRun_ + 1 : 0;
      if (slowRun_ >= 3) {
        slowRun_ = 0;
        const uint64_t now = NowUs();
        const int floorKbps = std::max(3000, maxKbps_ / 6);
        const int cur = targetKbps_;
        if (cur > floorKbps && now - lastRateChangeUs_ > 1'000'000ull) {
          if (lastProbeUs_ && now - lastProbeUs_ < 30'000'000ull) probeWaitUs_ = std::min<uint64_t>(120'000'000ull, probeWaitUs_ * 2);
          targetKbps_ = std::max(floorKbps, cur * 8 / 10);
          ceilingKbps_ = std::min(ceilingKbps_, targetKbps_.load());
          provenKbps_ = std::min(provenKbps_, targetKbps_.load());
          lastLossUs_ = now;
          lastRateChangeUs_ = now;
          Log("host: the delay to the guest rose from %d to %d ms, so the connection is queueing (typical of a relayed path); "
              "lowering the bitrate from %d to %d Mbps",
              bestRttMs_, rtt, cur / 1000, targetKbps_.load() / 1000);
        }
      }
      break;
    }
    case ControlKind::SendSas: {
      if (appFilter_.On()) break;  // Ctrl+Alt+Del leads out of the allowed apps
      // Ctrl+Alt+Del can't be typed remotely; Windows only takes it from a service.
      bool sent = false;
      if (HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Global\\LuniRemoteDeskSAS")) {
        sent = SetEvent(e) != 0;
        CloseHandle(e);
      }
      if (!sent) {
        if (HMODULE sas = LoadLibraryW(L"sas.dll")) {
          if (auto fn = (void(WINAPI*)(BOOL))GetProcAddress(sas, "SendSAS")) { fn(FALSE); sent = true; }
          FreeLibrary(sas);
        }
      }
      Log("host: Ctrl+Alt+Del requested by the guest%s", sent ? "" : " (not possible: needs Start with Windows / the background service)");
      break;
    }
    case ControlKind::RestartHost:
      if (cfg_.GetBool("allow_remote_restart", true)) {
        Log("host: the guest asked to restart this PC");
        History("restart   | requested by " + historyWho_);
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        std::string out;
        RunHidden(L"\"" + std::wstring(sys) + L"\\shutdown.exe\" /r /t 5 /c \"Restart requested through LuniRemoteDesk\"", out, 8000, nullptr);
      } else {
        Log("host: restart refused (switched off under Hosting > Privacy)");
      }
      break;
    case ControlKind::SelectDisplay:
      if (!web_ && cfg_.GetBool("allow_display_switch", true) && sessionDisplay_.empty()) {
        displayIndex_ = (int)m.value1;
        Log("host: the guest switched to monitor %d", (int)m.value1 + 1);
      }
      break;
    case ControlKind::SetFps: {
      const int want = std::clamp((int)m.value1, 30, 240);
      if (want < fps_) {  // only ever down: the guest's PC can't decode the current rate
        Log("host: the guest's PC can't keep up at %d fps; sending %d fps", fps_, want);
        fps_ = want;
        encoderReset_ = true;
        keyRequested_ = true;
      }
      break;
    }
    case ControlKind::No10Bit:
      if (!no10Bit_.exchange(true)) {
        Log("host: 10-bit is too heavy for the guest's PC; switching to 8-bit");
        encoderReset_ = true;
        keyRequested_ = true;
      }
      break;
    case ControlKind::DecoderBehind:
      Log("host: the guest's PC is not keeping up with decoding (%u times so far)", m.value1);
      break;
    case ControlKind::CodecFallback:
      if (av1_) {
        Log("host: the guest's PC cannot decode AV1; switching to %s", hevc_ ? "H.265" : "H.264");
        av1_ = false;
        encoderReset_ = true;
        keyRequested_ = true;
      }
      break;
    case ControlKind::Ping: {
      ControlMsg r = m;
      r.kind = (uint8_t)ControlKind::Pong;
      SendSealed(PacketType::Control, &r, sizeof(r));
      break;
    }
    case ControlKind::Stats: {
      const int loss = (int)m.value1;  // permille
      const uint64_t now = NowUs();
      // How much is really being sent? A calm screen needs a fraction of the allowed bitrate, and a
      // connection that was never loaded has proven nothing. Only time spent sending close to the
      // target, without loss, counts as evidence that this rate (or a higher one) fits.
      {
        const uint64_t bytes = bytesSent_;
        const uint64_t dt = now - rateStampUs_;
        if (rateStampUs_ && dt > 100'000 && dt < 5'000'000) {
          const int sentKbps = (int)((bytes - rateStampBytes_) * 8000 / dt);
          if (loss >= 4) cleanBusyUs_ = 0;
          else if (sentKbps >= targetKbps_ * 7 / 10) cleanBusyUs_ += dt;
        }
        rateStampUs_ = now;
        rateStampBytes_ = bytes;
      }
      // Repair packets follow the measured loss: 5% on a clean link, up to 40%.
      // After any real loss they stay raised for a minute, because loss on
      // Wi-Fi comes in bursts and the next burst is usually not far away.
      lossAvg_ = lossAvg_ * 0.7 + loss * 0.3;
      if (cfg_.Get("loss_recovery", "auto") == "auto" && !web_) {
        if (loss >= 5) {
          fecHold_ = std::max(fecHold_, std::min(30, 10 + loss / 4));
          fecHoldUntilUs_ = now + 60'000'000ull;
        } else if (now > fecHoldUntilUs_) {
          fecHold_ = 0;
        }
        const int base = lossAvg_ < 1.0 ? 5 : std::min(40, 10 + (int)(lossAvg_ * 0.25));
        fecPct_ = std::max(base, fecHold_);
      }
      std::string mode = cfg_.Get("congestion", "relaxed");
      if (mode == "off") break;
      const bool aggressive = mode == "aggressive";
      const int cur = targetKbps_;
      // Never fall below a sixth of the limit: a starved encoder looks far worse
      // than an occasional lost frame.
      const int floorKbps = std::max(3000, maxKbps_ / 6);
      if (ceilingKbps_ <= 0 || ceilingKbps_ > maxKbps_) ceilingKbps_ = maxKbps_;
      // Two kinds of trouble: a burst of heavy loss, or a steady trickle (a few
      // reports in a row), which means the rate sits just above what fits.
      const bool heavy = loss > (aggressive ? 80 : 30);
      mildLossRun_ = loss >= 4 ? mildLossRun_ + 1 : 0;
      if ((heavy || mildLossRun_ >= 4) && now < holdCutsUntilUs_) {
        // Lowering the rate was shown not to help with this loss (see below): leave the rate alone for now.
        lastLossUs_ = now;
        mildLossRun_ = 0;
      } else if (heavy || mildLossRun_ >= 4) {
        // Did the last cut help? When a link is too slow, what gets through stays the same after a cut
        // (the excess is what was lost). When the loss has nothing to do with the rate (interference),
        // a cut just delivers less. Two cuts in a row that only delivered less: stop cutting, go back
        // to the rate from before them, and let the repair packets do the work.
        const double delivered = cur * (1.0 - loss / 1000.0);
        if (lastCutUs_ && now - lastCutUs_ < 5'000'000ull && delivered < lastCutDelivered_ * 0.93) ++futileCuts_;
        else { futileCuts_ = 0; rateBeforeCuts_ = cur; }
        lastCutUs_ = now;
        lastCutDelivered_ = delivered;
        if (futileCuts_ >= 2) {
          futileCuts_ = 0;
          holdCutsUntilUs_ = now + 60'000'000ull;
          ceilingKbps_ = std::max(ceilingKbps_, std::min(maxKbps_, rateBeforeCuts_));
          targetKbps_ = ceilingKbps_;
          provenKbps_ = std::max(provenKbps_, ceilingKbps_);
          lastLossUs_ = now;
          lastRateChangeUs_ = now;
          mildLossRun_ = 0;
          Log("host: lowering the bitrate does not reduce this packet loss, so it is not caused by the rate; back to %d Mbps "
              "and relying on repair packets", targetKbps_ / 1000);
          break;
        }
        // The rate that just lost packets is more than this link carries right
        // now. Remember a little less as the ceiling instead of climbing
        // straight back up into the same wall.
        const int before = ceilingKbps_;
        // Loss also happens for reasons that have nothing to do with the rate
        // (Wi-Fi interference). If packets go missing now and then at a rate
        // this link has already carried cleanly, cutting further only costs
        // picture quality; the repair packets are what deals with that. Only
        // when loss keeps coming back quickly has the link really got worse.
        if (lastProbeUs_ && now - lastProbeUs_ < 30'000'000ull) {
          // Trying higher is what caused it: go back to what worked, and wait longer before the next try.
          ceilingKbps_ = std::max(floorKbps, std::min(ceilingKbps_, lastGoodKbps_));
          probeWaitUs_ = std::min<uint64_t>(120'000'000ull, probeWaitUs_ * 2);
        } else {
          lossHits_ = (now - lastLossUs_ < 30'000'000ull) ? lossHits_ + 1 : 1;
          if (lossHits_ >= 3) provenKbps_ = std::min(provenKbps_, (int)(cur * 0.85));
          const int keep = std::max(floorKbps, provenKbps_ * 85 / 100);
          ceilingKbps_ = std::max(keep, std::min(ceilingKbps_, (int)(cur * (heavy ? 0.9 : 0.95))));
        }
        targetKbps_ = std::max(floorKbps, std::min((int)(cur * (heavy ? (aggressive ? 0.9 : 0.85) : 0.95)), ceilingKbps_));
        lastLossUs_ = now;
        lastRateChangeUs_ = now;
        mildLossRun_ = 0;
        if (ceilingKbps_ < before * 97 / 100)
          Log("host: packet loss at %d Mbps; holding at %d Mbps (limit %d) and trying higher again in %d s", cur / 1000,
              ceilingKbps_ / 1000, maxKbps_ / 1000, (int)(probeWaitUs_ / 1'000'000ull));
      } else if (loss < 4) {
        // A rate that has run for half a minute without trouble is one this link carries.
        if (cur >= ceilingKbps_ && now - lastLossUs_ > 30'000'000ull && now - lastRateChangeUs_ > 30'000'000ull &&
            cleanBusyUs_ > 30'000'000ull)
          provenKbps_ = std::max(provenKbps_, cur);
        if (cur < ceilingKbps_ && now - lastRateChangeUs_ > (aggressive ? 500'000u : 1'000'000u)) {
          targetKbps_ = std::min(ceilingKbps_, (int)(cur * (aggressive ? 1.15 : 1.10)) + 500);
          lastRateChangeUs_ = now;
        } else if (cur >= ceilingKbps_ && ceilingKbps_ < maxKbps_ && now - lastLossUs_ > probeWaitUs_ &&
                   cleanBusyUs_ > probeWaitUs_ && now - lastProbeUs_ > 5'000'000ull) {
          // Clean for a while *while really sending this much*: carefully try a little more.
          cleanBusyUs_ = 0;
          lastGoodKbps_ = ceilingKbps_;
          ceilingKbps_ = std::min(maxKbps_, ceilingKbps_ + std::max(1000, ceilingKbps_ / 20));
          targetKbps_ = ceilingKbps_;
          lastProbeUs_ = now;
          lastRateChangeUs_ = now;
          if (ceilingKbps_ >= maxKbps_) {
            probeWaitUs_ = 20'000'000ull;  // made it back to the top
            Log("host: bitrate back at the %d Mbps limit", maxKbps_ / 1000);
          }
        }
      }
      break;
    }
    case ControlKind::Bye:
      EndSession("guest disconnected", ControlKind::Bye);
      break;
    default:
      break;
  }
}

void HostServer::VideoLoop() {
  timeBeginPeriod(1);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  DxgiCapture cap;
  GpuScaler scaler;
  VideoEncoder enc;
  int display = cfg_.GetInt("display", 0);
  displayIndex_ = -1;
  const bool constantFps = cfg_.GetBool("constant_fps", false);
  const auto quality = cfg_.Get("quality", "balanced");
  uint64_t interval = 1'000'000ull / fps_;
  uint32_t frameId = 0;
  uint64_t lastEncode = 0;
  bool dirty = false, needInit = true;
  int appliedKbps = 0;
  std::vector<EncodedPacket> packets;
  std::vector<uint8_t> buf(kMaxPayload);
  int cursorSent = -1;
  uint64_t cursorCheckUs = 0, cursorSentUs = 0, shapeCheckUs = 0;
  HCURSOR lastCursor = nullptr;
  GameMouseDetector gameMouse;
  bool pinned = false;
  uint64_t detectUs = 0;
  std::map<HCURSOR, uint32_t> cursorIds;  // shapes this guest already has
  uint32_t nextCursorId = 1;
  int appliedFec = -1;
  std::vector<uint8_t> tail(kVideoChunk);
  std::vector<std::vector<uint8_t>> parity;

  uint64_t keepAliveUs = 0;
  while (streaming_) {
    // The guest went silent: stop sending video nobody receives, but keep
    // saying "still here" so the client knows the session is alive.
    if (stalled_) {
      if (NowUs() - keepAliveUs > 500'000ull) {
        keepAliveUs = NowUs();
        ControlMsg m{};
        m.kind = (uint8_t)ControlKind::KeepAlive;
        SendSealed(PacketType::Control, &m, sizeof(m));
      }
      Sleep(50);
      continue;
    }
    // Tell the client whether the game wants raw mouse movement. A hidden
    // cursor alone is not enough (games draw their own cursor in menus); the
    // detector also checks whether the game keeps the cursor pinned.
    if (NowUs() - cursorCheckUs > 8'000ull) {
      const bool detect = NowUs() - detectUs > 30'000ull;  // the pin detector expects ~30 ms steps
      if (detect) detectUs = NowUs();
      cursorCheckUs = NowUs();
      CURSORINFO ci{sizeof(ci)};
      MouseSample ms;
      // Only a cursor that an app really hid counts. Windows also "suppresses"
      // the cursor on the lock and login screens and after touch input.
      if (GetCursorInfo(&ci) && ci.flags == 0 && !InputDesktopIsSecure()) {
        ms.hidden = true;
        ms.x = ci.ptScreenPos.x;
        ms.y = ci.ptScreenPos.y;
        RECT clip{};
        if (GetClipCursor(&clip)) ms.clipTiny = clip.right - clip.left <= 16 || clip.bottom - clip.top <= 16;
        ms.absRecent = injector_.RecentAbsolute(ms.absX, ms.absY);
      }
      if (detect) pinned = gameMouse.Update(ms);
      else if (!ms.hidden) pinned = false;
      const int visible = pinned ? 0 : 1;  // 0 = "hidden and held in place"
      const int state = visible | (ms.hidden ? 2 : 0);
      if (state != cursorSent || cursorCheckUs - cursorSentUs > 2'000'000ull) {
        ControlMsg m{};
        m.kind = (uint8_t)ControlKind::CursorVisibility;
        m.value1 = (uint32_t)visible;
        // bit 0: hidden. When visible: bit 1 plus where the cursor is on the
        // streamed display (0-65535 each way), so the client can put its own
        // pointer there when it takes over again.
        uint64_t v2 = ms.hidden ? 1 : 0;
        if (!ms.hidden) {
          RECT r;
          {
            std::lock_guard<std::mutex> lk(rectMu_);
            r = rect_;
          }
          const long w = r.right - r.left, h = r.bottom - r.top;
          if (w > 1 && h > 1 && ci.ptScreenPos.x >= r.left && ci.ptScreenPos.x < r.right && ci.ptScreenPos.y >= r.top &&
              ci.ptScreenPos.y < r.bottom) {
            const uint64_t nx = (uint64_t)(ci.ptScreenPos.x - r.left) * 65535 / (uint64_t)(w - 1);
            const uint64_t ny = (uint64_t)(ci.ptScreenPos.y - r.top) * 65535 / (uint64_t)(h - 1);
            v2 |= 2 | (nx << 16) | (ny << 32);
          }
        }
        m.value2 = v2;
        SendSealed(PacketType::Control, &m, sizeof(m));
        cursorSent = state;
        cursorSentUs = cursorCheckUs;
      }
    }

    // Cursor shape (text beam, resize arrows, game cursors) for desktop guests.
    if (chan_ && NowUs() - shapeCheckUs > 8'000ull) {
      shapeCheckUs = NowUs();
      CURSORINFO ci{sizeof(ci)};
      if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor && ci.hCursor != lastCursor) {
        lastCursor = ci.hCursor;
        CursorShapeMsg cm{};
        auto known = cursorIds.find(ci.hCursor);
        if (known != cursorIds.end()) {
          cm.id = known->second;
          rel_.Send((uint8_t)RelMsg::CursorShape, &cm, sizeof(cm));
        } else {
          CursorImage img;
          if (ReadCursorImage(ci.hCursor, img)) {
            if (cursorIds.size() >= 200) cursorIds.clear();
            cm.id = nextCursorId++;
            cursorIds[ci.hCursor] = cm.id;
            cm.width = (uint16_t)img.width;
            cm.height = (uint16_t)img.height;
            cm.hotX = (uint16_t)img.hotX;
            cm.hotY = (uint16_t)img.hotY;
            cm.hasImage = 1;
            std::vector<uint8_t> m(sizeof(cm) + img.bgra.size());
            memcpy(m.data(), &cm, sizeof(cm));
            memcpy(m.data() + sizeof(cm), img.bgra.data(), img.bgra.size());
            rel_.Send((uint8_t)RelMsg::CursorShape, m.data(), m.size());
          }
        }
      }
    }

    if (const int want = displayIndex_.load(); want >= 0 && want != display) {
      display = want;  // the guest picked another monitor
      needInit = true;
      keyRequested_ = true;
    }
    if (needInit) {
      enc.Shutdown();
      scaler.Shutdown();
      FollowInputDesktop(true);  // lock screen / UAC (works when running as SYSTEM)
      if (!cap.Init(display, sessionDisplay_)) {
        Sleep(250);  // secure desktop (UAC/lock screen) or display change
        continue;
      }
      {
        std::lock_guard<std::mutex> lk(rectMu_);
        rect_ = cap.DesktopRect();
        rectDirty_ = true;
      }
      needInit = false;
      dirty = false;
      keyRequested_ = true;
    }

    uint64_t now = NowUs();
    interval = 1'000'000ull / std::max(1, fps_);  // the guest may lower the frame rate during a session
    uint64_t due = lastEncode + interval;
    unsigned timeout = now >= due ? 0 : (unsigned)((due - now) / 1000);
    // Idle desktop: block until something changes (a new frame returns at once).
    if (!dirty && !constantFps && !keyRequested_) timeout = now >= due ? 16u : std::max(timeout, 1u);
    int r = cap.Capture(timeout);
    if (r < 0) {
      needInit = true;
      continue;
    }
    if (r == 1) dirty = true;
    now = NowUs();
    // Wait out the remainder of the frame slot precisely (sub-ms).
    if (now < due && (dirty || keyRequested_)) {
      if (due - now > 1500) continue;
      while (NowUs() < due) YieldProcessor();
      now = NowUs();
    }
    if (now < due || !cap.Latest()) continue;
    if (!dirty && !constantFps && !keyRequested_) continue;

    // Stream size: the client's screen size (if smaller than ours), aspect kept.
    int outW = cap.Width(), outH = cap.Height();
    if (maxW_ > 0 && maxH_ > 0 && (outW > maxW_ || outH > maxH_)) {
      double sc = std::min((double)maxW_ / outW, (double)maxH_ / outH);
      outW = std::max(320, (int)(outW * sc + 0.5));
      outH = std::max(240, (int)(outH * sc + 0.5));
    }
    outW &= ~1;
    outH &= ~1;
    const bool wantScale = outW != (cap.Width() & ~1) || outH != (cap.Height() & ~1);
    if (wantScale && (!scaler.Ready() || scaler.InW() != cap.Width() || scaler.InH() != cap.Height() ||
                      scaler.OutW() != outW || scaler.OutH() != outH)) {
      if (!scaler.Init(cap.Device(), cap.Context(), cap.Width(), cap.Height(), outW, outH, fps_)) {
        Log("host: GPU scaling unavailable, streaming at native %dx%d", cap.Width(), cap.Height());
        maxW_ = maxH_ = 0;  // don't retry every frame
        continue;
      }
    } else if (!wantScale && scaler.Ready()) {
      scaler.Shutdown();
    }
    if (!enc.Name().size() || enc.Width() != outW || enc.Height() != outH || encoderReset_.exchange(false)) {
      EncoderSettings es;
      es.width = outW;
      es.height = outH;
      // The monitor delivers at most its refresh rate. Telling the encoder a higher rate than
      // frames really arrive at halves the data it spends on each frame (a 60 Hz screen streamed
      // "at 120 fps" got half its bitrate and blurrier full frames).
      es.fps = fps_;
      if (cap.RefreshHz() > 1 && es.fps > (int)(cap.RefreshHz() + 0.5)) es.fps = (int)(cap.RefreshHz() + 0.5);
      es.bitrateKbps = targetKbps_ * 100 / (100 + fecPct_);
      es.hevc = hevc_;
      es.av1 = av1_;
      es.vendor = cfg_.Get("encoder", "auto");
      es.chroma444 = (reqFlags_ & kStream444) && !web_ && cfg_.GetBool("allow_444", true);
      es.tenBit = (reqFlags_ & kStream10Bit) && !web_ && !no10Bit_ && cfg_.GetBool("allow_10bit", true);
      es.quality = quality == "lowlatency" ? EncodeQuality::LowLatency
                   : quality == "quality"  ? EncodeQuality::Quality
                                           : EncodeQuality::Balanced;
      if (!enc.Init(cap.Device(), cap.Context(), es)) {
        Sleep(1000);
        continue;
      }
      appliedKbps = targetKbps_;
      appliedFec = fecPct_;
      is444_ = enc.Is444();
      std::lock_guard<std::mutex> lk(statsMu_);
      encoderName_ = enc.Name();
      width_ = enc.Width();
      height_ = enc.Height();
    }
    // Parity packets come out of the same budget as the video.
    if (appliedKbps != targetKbps_ || appliedFec != fecPct_) {
      appliedKbps = targetKbps_;
      appliedFec = fecPct_;
      enc.SetBitrate(appliedKbps * 100 / (100 + appliedFec));
    }

    bool key = keyRequested_.exchange(false);
    packets.clear();
    ID3D11Texture2D* frame = scaler.Ready() ? scaler.Scale(cap.Latest()) : cap.Latest();
    if (!frame) {
      Log("host: GPU scaling failed, streaming at native resolution");
      scaler.Shutdown();
      maxW_ = maxH_ = 0;
      continue;
    }
    if (!enc.Encode(frame, key, packets)) {
      Log("host: encode failed, reinitialising");
      needInit = true;
      continue;
    }
    lastEncode = (now - lastEncode < 2 * interval) ? lastEncode + interval : now;
    dirty = false;

    for (auto& pk : packets) {
      const uint32_t id = ++frameId;
      const uint32_t size = (uint32_t)pk.data.size();
      if (WebSession* w = web_) {
        // Browser: one WebSocket message per frame: [1][flags][w][h][frame id] + H.264.
        const uint16_t ew = (uint16_t)enc.Width(), eh = (uint16_t)enc.Height();
        uint8_t hdr[10] = {1, (uint8_t)(pk.key ? 1 : 0), (uint8_t)ew, (uint8_t)(ew >> 8), (uint8_t)eh, (uint8_t)(eh >> 8),
                           (uint8_t)id, (uint8_t)(id >> 8), (uint8_t)(id >> 16), (uint8_t)(id >> 24)};
        w->QueueVideo(hdr, sizeof(hdr), pk.data, pk.key);
        if (w->NeedsKeyframe()) keyRequested_ = true;
        bytesSent_ += size;
        ++framesSent_;
        continue;
      }
      const uint16_t count = (uint16_t)((size + kVideoChunk - 1) / kVideoChunk);
      VideoFragHeader vh{};
      vh.frameId = id;
      vh.fragCount = count;
      vh.frameSize = size;
      vh.flags = (pk.key ? kVideoKeyframe : 0) | (enc.Is444() ? kVideo444 : 0) | (enc.Is10Bit() ? kVideo10Bit : 0);
      const int fecPct = appliedFec > 0 ? appliedFec : 0;
      vh.fecPct = (uint8_t)fecPct;
      const int parityTotal = fec::TotalParity(count, fecPct);
      vh.codec = (uint8_t)enc.Codec();
      vh.width = (uint16_t)enc.Width();
      vh.height = (uint16_t)enc.Height();
      vh.hostTimeUs = now;
      // Spread big frames (keyframes) over half a frame interval instead of
      // bursting hundreds of datagrams, which Wi-Fi and tunnels tend to drop.
      const uint64_t sendStart = NowUs();
      const int totalFrags = count + parityTotal;
      const uint64_t perFrag = totalFrags > 8 ? (interval / 2) / totalFrags : 0;
      for (uint16_t i = 0; i < count && streaming_; ++i) {
        if (perFrag && (i & 3) == 0) {
          const uint64_t at = sendStart + perFrag * i;
          while (NowUs() < at) YieldProcessor();
        }
        vh.fragIndex = i;
        size_t off = (size_t)i * kVideoChunk;
        size_t len = std::min<size_t>(kVideoChunk, size - off);
        memcpy(buf.data(), &vh, sizeof(vh));
        memcpy(buf.data() + sizeof(vh), pk.data.data() + off, len);
        SendSealed(PacketType::Video, buf.data(), sizeof(vh) + len);
      }
      // Parity fragments, block by block (see fec.h). The last data fragment
      // is zero-padded to full length for the maths.
      int parityIndex = 0;
      for (int b = 0; b < fec::BlockCount(count) && parityTotal && streaming_; ++b) {
        const int first = b * fec::kBlock, kb = fec::BlockData(count, b), m = fec::BlockParity(kb, fecPct);
        const size_t plen = std::min<size_t>(kVideoChunk, size - (size_t)first * kVideoChunk);
        const uint8_t* src[fec::kBlock];
        for (int i = 0; i < kb; ++i) {
          const size_t off = (size_t)(first + i) * kVideoChunk;
          if (off + plen <= size) {
            src[i] = pk.data.data() + off;
          } else {
            std::fill(tail.begin(), tail.end(), 0);
            memcpy(tail.data(), pk.data.data() + off, size - off);
            src[i] = tail.data();
          }
        }
        if ((int)parity.size() < m) parity.resize(m);
        uint8_t* dst[fec::kMaxParity];
        for (int j = 0; j < m; ++j) {
          parity[j].resize(kVideoChunk);
          dst[j] = parity[j].data();
        }
        fec::Encode(src, kb, plen, m, dst);
        for (int j = 0; j < m && streaming_; ++j, ++parityIndex) {
          const int n = count + parityIndex;
          if (perFrag && (n & 3) == 0) {
            const uint64_t at = sendStart + perFrag * n;
            while (NowUs() < at) YieldProcessor();
          }
          vh.fragIndex = (uint16_t)n;
          memcpy(buf.data(), &vh, sizeof(vh));
          memcpy(buf.data() + sizeof(vh), dst[j], plen);
          SendSealed(PacketType::Video, buf.data(), sizeof(vh) + plen);
        }
      }
      ++framesSent_;
    }
  }
  enc.Shutdown();
  cap.Shutdown();
  timeEndPeriod(1);
}

}  // namespace td
