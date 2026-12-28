#include "client_session.h"

#include <SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <algorithm>
#include <cstring>

#include "../common/fec.h"
#include "../common/tailscale.h"
#include "../common/util.h"

namespace td {

void ClientSession::Start(const ClientOptions& opt, uint32_t userEventType) {
  Stop();
  opt_ = opt;
  userEvent_ = userEventType;
  state_ = ClientState::Connecting;
  {
    std::lock_guard<std::mutex> lk(msgMu_);
    message_ = "Connecting to " + opt.host + "...";
  }
  {
    std::lock_guard<std::mutex> lk(statsMu_);
    stats_ = ClientStats{};
  }
  pending_.clear();
  cursorVisible_ = -1;
  cursorHidden_ = false;
  cursorPos_ = 0;
  gamepadUnavailable_ = false;
  lastDelivered_ = 0;
  waitingKey_ = true;
  inputSeq_ = 0;
  rel_.Reset();
  silenceMs_ = 0;
  hostDeafSinceUs_ = 0;
  lost_ = rejected_ = false;
  micSeq_ = 0;
  recovered_ = 0;
  fecPct_ = 0;
  is444_ = false;
  fileCancel_ = false;
  {
    std::lock_guard<std::mutex> lk(cursorMu_);
    cursorCache_.clear();
    cursorDirty_ = false;
  }
  {
    std::lock_guard<std::mutex> lk(infoMu_);
    hostMacs_.clear();
    hostMic_.clear();
    hostMicAs_.clear();
    hostMicRx_ = false;
    hostFiles_ = false;
  }
  {
    std::lock_guard<std::mutex> lk(fileMu_);
    fileQueue_.clear();
    fileEvents_.clear();
    progress_ = FileProgress{};
  }
  run_ = true;
  net_ = std::thread([this] { NetLoop(); });
  decode_ = std::thread([this] { DecodeLoop(); });
  files_ = std::thread([this] { FileLoop(); });
}

void ClientSession::Stop() {
  recorder_.Stop();  // finishes the video file properly
  if (run_ && chan_ && state_ == ClientState::Streaming) {
    for (int i = 0; i < 3; ++i) SendControl(ControlKind::Bye);
  }
  run_ = false;
  qCv_.notify_all();
  fileCv_.notify_all();
  if (files_.joinable()) files_.join();
  if (net_.joinable()) net_.join();  // may have just started the clipboard watcher
  clipboard_.Stop();
  if (decode_.joinable()) decode_.join();
  sock_.Close();
  chan_.reset();
  audio_.Shutdown();
  {
    std::lock_guard<std::mutex> lk(qMu_);
    queue_.clear();
  }
  std::lock_guard<std::mutex> lk(frameMu_);
  av_frame_free(&latest_);
  if (state_ == ClientState::Streaming || state_ == ClientState::Connecting) state_ = ClientState::Ended;
}

std::string ClientSession::Message() {
  std::lock_guard<std::mutex> lk(msgMu_);
  return message_;
}

void ClientSession::Fail(const std::string& msg) {
  {
    std::lock_guard<std::mutex> lk(msgMu_);
    message_ = msg;
  }
  Log("client: %s", msg.c_str());
  state_ = ClientState::Failed;
  run_ = false;
  qCv_.notify_all();
  fileCv_.notify_all();
}

ClientStats ClientSession::Stats() {
  std::lock_guard<std::mutex> lk(statsMu_);
  ClientStats s = stats_;
  s.keyframeRequests = keyReqs_;
  s.framesRecovered = recovered_;
  s.fecPct = fecPct_;
  s.chroma444 = is444_;
  return s;
}

// ---------------------------------------------------------------- side channel

bool ClientSession::TakeCursor(CursorUpdate& out) {
  std::lock_guard<std::mutex> lk(cursorMu_);
  if (!cursorDirty_) return false;
  cursorDirty_ = false;
  out = cursorPending_;
  return true;
}

std::string ClientSession::HostMacs() {
  std::lock_guard<std::mutex> lk(infoMu_);
  return hostMacs_;
}
std::string ClientSession::HostMicAs() {
  std::lock_guard<std::mutex> lk(infoMu_);
  return hostMicAs_;
}
std::string ClientSession::HostMicDevice() {
  std::lock_guard<std::mutex> lk(infoMu_);
  return hostMic_;
}
void ClientSession::SelectDisplay(int index) {
  if (index < 0 || index >= hostDisplays_) return;
  hostDisplay_ = index;
  SendControl(ControlKind::SelectDisplay, (uint32_t)index);
}

bool ClientSession::HostAllowsFiles() {
  std::lock_guard<std::mutex> lk(infoMu_);
  return hostFiles_;
}

void ClientSession::SendMic(const uint8_t* opus, size_t len) {
  if (!run_ || state_ != ClientState::Streaming || !chan_ || len + sizeof(MicHeader) > kMaxPayload) return;
  uint8_t payload[kMaxPayload];
  MicHeader h{++micSeq_};
  memcpy(payload, &h, sizeof(h));
  memcpy(payload + sizeof(h), opus, len);
  uint8_t buf[kMaxDatagram];
  size_t n = chan_->Seal(PacketType::Mic, payload, sizeof(h) + len, buf);
  if (n) sock_.SendTo(host_, buf, n);
}

void ClientSession::HandleReliable(uint8_t type, std::vector<uint8_t>& data) {
  switch ((RelMsg)type) {
    case RelMsg::HostInfo: {
      std::string text(data.begin(), data.end());
      std::lock_guard<std::mutex> lk(infoMu_);
      size_t pos = 0;
      while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        const size_t eq = line.find('=');
        if (eq != std::string::npos) {
          const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
          if (k == "mac") hostMacs_ = v;
          else if (k == "mic") hostMic_ = v;
          else if (k == "micas") hostMicAs_ = v;
          else if (k == "micrx") hostMicRx_ = v == "1";
          else if (k == "files") hostFiles_ = v == "1";
          else if (k == "displays") hostDisplays_ = std::max(1, atoi(v.c_str()));
          else if (k == "display") hostDisplay_ = atoi(v.c_str());
          else if (k == "xfer" && atoi(v.c_str()) > 0) rel_.SetRateLimit((size_t)atoi(v.c_str()) * 125000);
        }
        pos = end + 1;
      }
      break;
    }
    case RelMsg::CursorShape: {
      if (data.size() < sizeof(CursorShapeMsg)) break;
      CursorShapeMsg m;
      memcpy(&m, data.data(), sizeof(m));
      std::lock_guard<std::mutex> lk(cursorMu_);
      if (m.hasImage) {
        const size_t need = (size_t)m.width * m.height * 4;
        if (!m.width || !m.height || m.width > 256 || m.height > 256 || data.size() < sizeof(m) + need) break;
        if (cursorCache_.size() > 256) cursorCache_.clear();
        CursorUpdate& c = cursorCache_[m.id];
        c.id = m.id;
        c.width = m.width;
        c.height = m.height;
        c.hotX = m.hotX;
        c.hotY = m.hotY;
        c.bgra.assign(data.begin() + sizeof(m), data.begin() + sizeof(m) + need);
      }
      auto it = cursorCache_.find(m.id);
      if (it == cursorCache_.end()) break;
      cursorPending_ = it->second;
      cursorDirty_ = true;
      break;
    }
    case RelMsg::Clipboard:
      if (data.size() > 1 && opt_.clipboard) clipboard_.SetRemote(data[0], data.data() + 1, data.size() - 1);
      break;
    case RelMsg::FileResult: {
      if (data.size() < 5) break;
      if (!data[4]) {
        uint32_t id;
        memcpy(&id, data.data(), 4);
        fileRefused_ = id;
      }
      std::lock_guard<std::mutex> lk(fileMu_);
      fileEvents_.emplace_back(data[4] != 0, std::string(data.begin() + 5, data.end()));
      break;
    }
    default:
      break;
  }
}

bool ClientSession::QueueFile(const std::wstring& path) {
  if (state_ != ClientState::Streaming || !HostAllowsFiles()) return false;
  {
    std::lock_guard<std::mutex> lk(fileMu_);
    fileQueue_.push_back(path);
    progress_.queued = (int)fileQueue_.size();
  }
  fileCancel_ = false;
  fileCv_.notify_all();
  return true;
}

void ClientSession::CancelFiles() {
  fileCancel_ = true;
  std::lock_guard<std::mutex> lk(fileMu_);
  fileQueue_.clear();
  progress_.queued = 0;
}

FileProgress ClientSession::Progress() {
  std::lock_guard<std::mutex> lk(fileMu_);
  return progress_;
}

bool ClientSession::TakeFileEvent(bool& ok, std::string& text) {
  std::lock_guard<std::mutex> lk(fileMu_);
  if (fileEvents_.empty()) return false;
  ok = fileEvents_.front().first;
  text = fileEvents_.front().second;
  fileEvents_.pop_front();
  return true;
}

void ClientSession::FileLoop() {
  uint32_t nextId = 1;
  std::vector<uint8_t> buf(4 + 60000);
  while (run_) {
    std::wstring path;
    {
      std::unique_lock<std::mutex> lk(fileMu_);
      fileCv_.wait(lk, [&] { return !run_ || !fileQueue_.empty(); });
      if (!run_) break;
      path = fileQueue_.front();
      fileQueue_.pop_front();
      progress_.queued = (int)fileQueue_.size();
    }
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    LARGE_INTEGER size{};
    const size_t slash = path.find_last_of(L"\\/");
    const std::string name = Narrow(slash == std::wstring::npos ? path : path.substr(slash + 1));
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &size)) {
      if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
      std::lock_guard<std::mutex> lk(fileMu_);
      fileEvents_.emplace_back(false, "Could not read " + name + " (folders can't be sent).");
      continue;
    }
    const uint32_t id = nextId++;
    {
      std::lock_guard<std::mutex> lk(fileMu_);
      progress_.active = true;
      progress_.name = name;
      progress_.sent = 0;
      progress_.total = (uint64_t)size.QuadPart;
    }
    std::vector<uint8_t> begin(12 + name.size());
    const uint64_t total = (uint64_t)size.QuadPart;
    memcpy(begin.data(), &id, 4);
    memcpy(begin.data() + 4, &total, 8);
    memcpy(begin.data() + 12, name.data(), name.size());
    rel_.Send((uint8_t)RelMsg::FileBegin, begin.data(), begin.size());
    bool ok = true;
    uint64_t sent = 0;
    memcpy(buf.data(), &id, 4);
    while (run_ && !fileCancel_ && fileRefused_ != id && sent < total) {
      // Don't read the whole file into memory: wait for the channel to drain.
      if (rel_.Backlog() > 1'500'000) {
        Sleep(2);
        continue;
      }
      DWORD got = 0;
      if (!ReadFile(f, buf.data() + 4, 60000, &got, nullptr) || got == 0) {
        ok = false;
        break;
      }
      rel_.Send((uint8_t)RelMsg::FileData, buf.data(), 4 + got);
      sent += got;
      std::lock_guard<std::mutex> lk(fileMu_);
      progress_.sent = sent;
    }
    CloseHandle(f);
    if (fileRefused_ == id) {  // the host already reported why
      std::lock_guard<std::mutex> lk(fileMu_);
      progress_.active = false;
      continue;
    }
    ok = ok && sent == total && !fileCancel_;
    uint8_t end[5];
    memcpy(end, &id, 4);
    end[4] = ok ? 1 : 0;
    rel_.Send((uint8_t)RelMsg::FileEnd, end, 5);
    // The host confirms with FileResult; keep the progress bar until the data has left.
    while (run_ && ok && rel_.Backlog() > 0) Sleep(5);
    std::lock_guard<std::mutex> lk(fileMu_);
    progress_.active = false;
  }
}

bool ClientSession::TakeRumble(int index, uint8_t& large, uint8_t& small) {
  if (index < 0 || index >= 4) return false;
  std::lock_guard<std::mutex> lk(rumbleMu_);
  if (!rumble_[index].pending) return false;
  rumble_[index].pending = false;
  large = rumble_[index].large;
  small = rumble_[index].small;
  return true;
}

AVFrame* ClientSession::TakeFrame() {
  std::lock_guard<std::mutex> lk(frameMu_);
  AVFrame* f = latest_;
  latest_ = nullptr;
  return f;
}

void ClientSession::SendControl(ControlKind k, uint32_t v1, uint64_t v2) {
  if (!chan_) return;
  ControlMsg m{};
  m.kind = (uint8_t)k;
  m.value1 = v1;
  m.value2 = v2;
  uint8_t buf[kMaxDatagram];
  size_t n = chan_->Seal(PacketType::Control, &m, sizeof(m), buf);
  if (n) sock_.SendTo(host_, buf, n);
}

void ClientSession::SendInput(const std::vector<InputEvent>& events) {
  if (state_ != ClientState::Streaming || !chan_ || events.empty()) return;
  std::lock_guard<std::mutex> lk(inputMu_);
  for (size_t start = 0; start < events.size(); start += kMaxInputEvents) {
    size_t count = std::min<size_t>(kMaxInputEvents, events.size() - start);
    uint8_t payload[sizeof(InputPacketHeader) + kMaxInputEvents * sizeof(InputEvent)];
    InputPacketHeader h{++inputSeq_, (uint16_t)count, 0};
    memcpy(payload, &h, sizeof(h));
    memcpy(payload + sizeof(h), &events[start], count * sizeof(InputEvent));
    // Sent twice: losing a key-up would leave a key stuck on the host.
    for (int copy = 0; copy < 2; ++copy) {
      uint8_t buf[kMaxDatagram];
      size_t n = chan_->Seal(PacketType::Input, payload, sizeof(h) + count * sizeof(InputEvent), buf);
      if (n) sock_.SendTo(host_, buf, n);
    }
  }
}

bool ClientSession::Handshake() {
  NetInit();
  if (!Resolve(opt_.host, opt_.port, host_)) {
    Fail("Could not resolve '" + opt_.host + "'. Use the Tailscale IP or MagicDNS name.");
    return false;
  }
  if (!sock_.Open(opt_.localPort)) {
    Fail("Could not open local UDP port " + std::to_string(opt_.localPort) + " (in use?). Set Client Port to 0.");
    return false;
  }
  localPort_ = sock_.LocalPort();
  char ipBuf[64] = {};
  inet_ntop(AF_INET, &host_.addr.sin_addr, ipBuf, sizeof(ipBuf));
  const std::string ip = ipBuf;

  // Probe the host's port range until one answers.
  std::vector<Endpoint> targets;
  for (int i = 0; i < std::max(1, opt_.portSpan); ++i) {
    Endpoint e = host_;
    e.addr.sin_port = htons((uint16_t)(opt_.port + i));
    targets.push_back(e);
  }
  const std::string portText = targets.size() > 1 ? "UDP ports " + std::to_string(opt_.port) + "-" +
                                                        std::to_string(opt_.port + targets.size() - 1)
                                                  : "UDP port " + std::to_string(opt_.port);

  auto sendPlain = [&](const Endpoint& to, PacketType t, const void* p, size_t n) {
    uint8_t buf[kMaxDatagram];
    PacketHeader h{};
    h.type = (uint8_t)t;
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), p, n);
    sock_.SendTo(to, buf, sizeof(h) + n);
  };

  // Resends `msg` to every target every 400 ms until one replies with `want`.
  std::vector<uint8_t> rx(65536);
  auto exchange = [&](PacketType st, const void* msg, size_t len, PacketType want, void* out, size_t outLen) {
    uint64_t start = NowUs(), lastSend = 0;
    while (run_ && NowUs() - start < 6'000'000ull) {
      if (NowUs() - lastSend > 400'000ull) {
        for (auto& t : targets) sendPlain(t, st, msg, len);
        lastSend = NowUs();
      }
      Endpoint from;
      int n = sock_.RecvFrom(rx.data(), rx.size(), from, 50);
      if (n < (int)sizeof(PacketHeader)) continue;
      bool known = false;
      for (auto& t : targets) known |= from == t;
      if (!known) continue;
      PacketHeader h;
      memcpy(&h, rx.data(), sizeof(h));
      if (h.type == (uint8_t)PacketType::Reject && n >= (int)(sizeof(h) + sizeof(RejectMsg))) {
        RejectMsg r;
        memcpy(&r, rx.data() + sizeof(h), sizeof(r));
        r.text[sizeof(r.text) - 1] = 0;
        rejected_ = true;
        Fail(std::string("Host refused: ") + r.text);
        return false;
      }
      if (h.type == (uint8_t)want && n >= (int)(sizeof(h) + outLen)) {
        memcpy(out, rx.data() + sizeof(h), outLen);
        host_ = from;
        targets = {from};  // lock onto the port that answered
        hostPort_ = ntohs(from.addr.sin_port);
        return true;
      }
    }
    if (!run_) return false;
    {
      std::lock_guard<std::mutex> lk(msgMu_);
      message_ = "No answer yet. Checking the Tailscale connection...";
    }
    std::string why;
    if (IsTailnetIPv4(ntohl(host_.addr.sin_addr.s_addr))) {
      if (TailscalePing(ip))
        why = "This PC reaches " + ip + " over Tailscale, but nothing answered on " + portText +
              ". On that PC: open LuniRemoteDesk > Host settings, check it says \"Hosting on ...\", and click "
              "\"Allow through Windows Firewall\".";
      else
        why = "Can't reach " + ip + " over Tailscale. Check that PC is on, signed in to Tailscale, and in the "
              "same tailnet (try `tailscale ping " + ip + "`).";
    } else {
      why = "No answer from " + ip + " on " + portText + ". Check that LuniRemoteDesk is hosting there and "
            "that Windows Firewall allows it.";
    }
    Fail(why);
    return false;
  };

  HelloMsg hello{};
  hello.version = kProtocolVersion;
  RandomBytes(hello.clientNonce, 32);
  CopyStr(hello.clientName, sizeof(hello.clientName), ComputerName());
  ChallengeMsg ch{};
  if (!exchange(PacketType::Hello, &hello, sizeof(hello), PacketType::Challenge, &ch, sizeof(ch))) return false;

  {
    std::lock_guard<std::mutex> lk(msgMu_);
    message_ = "Authenticating...";
  }
  uint8_t pwKey[32];
  if (ch.pbkdf2Iterations < 10000 || ch.pbkdf2Iterations > 5'000'000 ||
      !Pbkdf2Sha256(opt_.password, ch.salt, 16, ch.pbkdf2Iterations, pwKey)) {
    Fail("Bad challenge from host.");
    return false;
  }
  AuthMsg auth{};
  HandshakeMac(pwKey, "td-client", hello.clientNonce, ch.hostNonce, auth.proof);
  auth.request.fps = (uint16_t)opt_.fps;
  auth.request.codec = opt_.av1 ? 2 : opt_.hevc ? 1 : 0;
  auth.request.audioCodec = (uint8_t)opt_.audio;
  auth.request.maxBitrateKbps = (uint32_t)opt_.maxBitrateKbps;
  auth.request.maxWidth = (uint16_t)opt_.maxWidth;
  auth.request.maxHeight = (uint16_t)opt_.maxHeight;
  auth.request.screenWidth = (uint16_t)opt_.screenWidth;
  auth.request.screenHeight = (uint16_t)opt_.screenHeight;
  auth.request.screenHz = (uint16_t)opt_.screenHz;
  auth.request.flags = (opt_.matchResolution ? kStreamMatchResolution : 0) | (opt_.chroma444 ? kStream444 : 0) |
                       (opt_.tenBit ? kStream10Bit : 0);
  if (!exchange(PacketType::Auth, &auth, sizeof(auth), PacketType::Welcome, &welcome_, sizeof(welcome_)))
    return false;

  uint8_t expect[32];
  HandshakeMac(pwKey, "td-host", hello.clientNonce, ch.hostNonce, expect);
  if (!ConstantTimeEqual(expect, welcome_.proof, 32)) {
    Fail("Host failed to prove it knows the password. Not connecting.");
    return false;
  }
  uint8_t key[32];
  HandshakeMac(pwKey, "td-session", hello.clientNonce, ch.hostNonce, key);
  chan_ = std::make_unique<SecureChannel>();
  chan_->Init(key, welcome_.session, 1);
  SecureZeroMemory(key, 32);
  SecureZeroMemory(pwKey, 32);
  welcome_.hostName[63] = 0;
  {
    std::lock_guard<std::mutex> lk(statsMu_);
    stats_.hostName = welcome_.hostName;
    stats_.bitrateKbps = (int)welcome_.bitrateKbps;
  }
  Log("client: connected to %s (%s), %u fps, %s", welcome_.hostName, host_.ToString().c_str(), welcome_.fps,
      welcome_.codec ? "HEVC" : "H.264");
  return true;
}

void ClientSession::NetLoop() {
  if (!Handshake()) return;
  audio_.Init();
  state_ = ClientState::Streaming;
  {
    std::lock_guard<std::mutex> lk(msgMu_);
    message_ = std::string("Connected to ") + welcome_.hostName;
  }
  RequestKeyframe();
  if (opt_.clipboard) {
    clipboard_.Start([this](uint8_t format, std::vector<uint8_t>& data) {
      if (!run_ || state_ != ClientState::Streaming) return;
      std::vector<uint8_t> m(1 + data.size());
      m[0] = format;
      memcpy(m.data() + 1, data.data(), data.size());
      rel_.Send((uint8_t)RelMsg::Clipboard, m.data(), m.size());
    });
  }
  auto relSend = [this](const uint8_t* p, size_t len) {
    uint8_t out[kMaxDatagram];
    size_t n = chan_->Seal(PacketType::Reliable, p, len, out);
    if (n) sock_.SendTo(host_, out, n);
  };

  std::vector<uint8_t> buf(65536);
  uint64_t lastRecv = NowUs(), lastPing = 0, lastStats = NowUs();
  uint64_t statBytes = 0, statFrames = 0, statDecodeUs = 0, statPackets = 0;
  seqBase_ = 0;
  packetsRecv_ = 0;
  while (run_) {
    Endpoint from;
    int n = sock_.RecvFrom(buf.data(), buf.size(), from, 5);
    uint64_t now = NowUs();
    if (n > 0 && from == host_) {
      PacketHeader h;
      uint8_t* p;
      size_t len;
      if (chan_->Open(buf.data(), n, h, p, len)) {
        lastRecv = now;
        bytesRecv_ += n;
        ++packetsRecv_;
        switch ((PacketType)h.type) {
          case PacketType::Video: OnVideo(p, len); break;
          case PacketType::Reliable:
            rel_.OnPacket(p, len, now, [this](uint8_t type, std::vector<uint8_t>& d) { HandleReliable(type, d); });
            break;
          case PacketType::Audio:
            if (len > sizeof(AudioHeader)) {
              AudioHeader ah;
              memcpy(&ah, p, sizeof(ah));
              audio_.Push((AudioCodec)ah.codec, p + sizeof(ah), len - sizeof(ah));
              if ((AudioCodec)ah.codec == AudioCodec::Opus) recorder_.OnAudio(p + sizeof(ah), len - sizeof(ah));
            }
            break;
          case PacketType::Control:
            if (len >= sizeof(ControlMsg)) {
              ControlMsg m;
              memcpy(&m, p, sizeof(m));
              if (m.kind == (uint8_t)ControlKind::BitrateInfo) {
                std::lock_guard<std::mutex> lk(statsMu_);
                stats_.bitrateKbps = (int)m.value1;
              } else if (m.kind == (uint8_t)ControlKind::CursorVisibility) {
                cursorVisible_ = m.value1 ? 1 : 0;
                cursorHidden_ = (m.value2 & 1) != 0;
                cursorPos_ = m.value2;
              } else if (m.kind == (uint8_t)ControlKind::GamepadRumble && m.value1 < 4) {
                std::lock_guard<std::mutex> lk(rumbleMu_);
                rumble_[m.value1] = {true, (uint8_t)(m.value2 >> 8), (uint8_t)(m.value2 & 0xFF)};
              } else if (m.kind == (uint8_t)ControlKind::GamepadUnavailable) {
                gamepadUnavailable_ = true;
              } else if (m.kind == (uint8_t)ControlKind::AppLimit) {
                ++appLimitNotes_;
              } else if (m.kind == (uint8_t)ControlKind::Pong) {
                std::lock_guard<std::mutex> lk(statsMu_);
                stats_.rttMs = (now - m.value2) / 1000.0;
              } else if (m.kind == (uint8_t)ControlKind::KeepAlive) {
                // Our packets are not reaching the host: the link is broken in one direction.
                if (!hostDeafSinceUs_) hostDeafSinceUs_ = now;
              } else if (m.kind == (uint8_t)ControlKind::Bye && hostDeafSinceUs_) {
                // The host gave up waiting for us. Same as losing the connection: reconnect.
                lost_ = true;
                Fail("Connection lost.");
              } else if (m.kind == (uint8_t)ControlKind::Bye || m.kind == (uint8_t)ControlKind::Kicked) {
                {
                  std::lock_guard<std::mutex> lk(msgMu_);
                  message_ = m.kind == (uint8_t)ControlKind::Kicked ? "The host ended the session."
                                                                    : "The host closed the connection.";
                }
                state_ = ClientState::Ended;
                run_ = false;
              }
            }
            break;
          default: break;
        }
      }
    }

    now = NowUs();  // packet handling may have stored later timestamps than `now`
    rel_.Tick(now, relSend);
    if (now - lastPing > 1'000'000ull) {
      SendControl(ControlKind::Ping, 0, now);
      lastPing = now;
    }
    if (now - lastStats > 500'000ull) {
      uint64_t highest = chan_->HighestRecvSeq();
      uint64_t expected = seqBase_ ? highest - seqBase_ : 0;
      uint64_t got = packetsRecv_ - statPackets;
      uint32_t lossPermille = expected > got && expected ? (uint32_t)((expected - got) * 1000 / expected) : 0;
      SendControl(ControlKind::Stats, lossPermille, (bytesRecv_ - statBytes) * 8 / 500);
      {
        double rtt;
        {
          std::lock_guard<std::mutex> lk(statsMu_);
          rtt = stats_.rttMs;
        }
        if (rtt > 0) SendControl(ControlKind::Delay, (uint32_t)(rtt + 0.5));
      }
      double dt = (now - lastStats) / 1e6;
      uint64_t frames = framesDecoded_ - statFrames;
      {
        std::lock_guard<std::mutex> lk(statsMu_);
        stats_.mbps = (bytesRecv_ - statBytes) * 8 / dt / 1e6;
        stats_.fps = frames / dt;
        stats_.lossPct = lossPermille / 10.0;
        stats_.decodeMs = frames ? (decodeUsTotal_ - statDecodeUs) / 1000.0 / frames : 0;
      }
      seqBase_ = highest;
      statPackets = packetsRecv_;
      statBytes = bytesRecv_;
      statFrames = framesDecoded_;
      statDecodeUs = decodeUsTotal_;
      lastStats = now;
    }
    // Drop frames that will never complete.
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (now > it->second.firstUs && now - it->second.firstUs > 150'000ull) {
        waitingKey_ = true;
        it = pending_.erase(it);
      } else {
        ++it;
      }
    }
    if (waitingKey_) RequestKeyframe();
    // A silent host is not the end: the session survives dropouts of up to
    // 30 seconds (the app shows a small warning icon meanwhile).
    uint64_t silent = now > lastRecv ? now - lastRecv : 0;
    // The host pauses video about 2 s after it stops hearing us, then sends KeepAlive.
    if (hostDeafSinceUs_ && now > hostDeafSinceUs_) silent = std::max(silent, now - hostDeafSinceUs_ + 2'000'000ull);
    silenceMs_ = silent > 700'000ull ? (int)(silent / 1000) : 0;
    if (silent > 30'000'000ull) {
      lost_ = true;
      Fail("Connection lost.");
    }
  }
}

void ClientSession::RequestKeyframe() {
  uint64_t now = NowUs();
  if (now - lastKeyReqUs_ < 120'000ull) return;
  lastKeyReqUs_ = now;
  ++keyReqs_;
  SendControl(ControlKind::RequestKeyframe);
}

// Rebuilds missing fragments from parity, block by block. True when the frame is complete.
bool ClientSession::TryRecover(PendingFrame& f) {
  int parityStart = 0;
  for (int b = 0; b < fec::BlockCount(f.count); ++b) {
    const int first = b * fec::kBlock, kb = fec::BlockData(f.count, b), m = fec::BlockParity(kb, f.fecPct);
    bool have[fec::kBlock];
    uint8_t* data[fec::kBlock];
    int missing = 0;
    for (int i = 0; i < kb; ++i) {
      have[i] = f.have[first + i];
      data[i] = f.data.data() + (size_t)(first + i) * kVideoChunk;
      missing += !have[i];
    }
    if (missing) {
      const uint8_t* par[fec::kMaxParity];
      int idx[fec::kMaxParity];
      int n = 0;
      for (int j = 0; j < m && n < missing; ++j) {
        auto it = f.parity.find(parityStart + j);
        if (it == f.parity.end()) continue;
        par[n] = it->second.data();
        idx[n++] = j;
      }
      if (n < missing) return false;
      const size_t plen = std::min<size_t>(kVideoChunk, f.size - (size_t)first * kVideoChunk);
      if (!fec::Decode(data, have, kb, par, idx, n, plen)) return false;
      for (int i = 0; i < kb; ++i)
        if (!have[i]) {
          f.have[first + i] = true;
          ++f.got;
        }
    }
    parityStart += m;
  }
  return f.got >= f.count;
}

void ClientSession::OnVideo(const uint8_t* p, size_t n) {
  if (n < sizeof(VideoFragHeader)) return;
  hostDeafSinceUs_ = 0;  // video is flowing, so the host hears us
  VideoFragHeader vh;
  memcpy(&vh, p, sizeof(vh));
  const uint8_t* data = p + sizeof(vh);
  size_t len = n - sizeof(vh);
  if (vh.fragCount == 0 || vh.frameSize == 0 || vh.frameSize > 64u * 1024 * 1024) return;
  if ((vh.frameSize + kVideoChunk - 1) / kVideoChunk != vh.fragCount) return;
  const int parityTotal = fec::TotalParity(vh.fragCount, vh.fecPct);
  if (vh.fragIndex >= vh.fragCount + parityTotal) return;
  if (lastDelivered_ && (int32_t)(vh.frameId - lastDelivered_) <= 0) return;  // stale

  PendingFrame& f = pending_[vh.frameId];
  if (f.count == 0) {
    f.count = vh.fragCount;
    f.size = vh.frameSize;
    f.fecPct = vh.fecPct;
    f.key = vh.flags & kVideoKeyframe;
    f.is444 = vh.flags & kVideo444;
    f.ten = vh.flags & kVideo10Bit;
    f.codec = vh.codec;
    f.data.assign((size_t)vh.fragCount * kVideoChunk, 0);
    f.have.assign(vh.fragCount, false);
    f.firstUs = NowUs();
    fecPct_ = vh.fecPct;
    is444_ = f.is444;
    std::lock_guard<std::mutex> lk(statsMu_);
    stats_.width = vh.width;
    stats_.height = vh.height;
  }
  if (f.count != vh.fragCount || f.size != vh.frameSize || f.fecPct != vh.fecPct) return;
  bool complete = false;
  if (vh.fragIndex < f.count) {
    if (f.have[vh.fragIndex]) return;
    size_t off = (size_t)vh.fragIndex * kVideoChunk;
    if (len > kVideoChunk || off + len > f.size) return;
    memcpy(f.data.data() + off, data, len);
    f.have[vh.fragIndex] = true;
    complete = ++f.got >= f.count;
  } else {
    const int pidx = vh.fragIndex - f.count;
    if (len == 0 || len > kVideoChunk || f.parity.count(pidx)) return;
    f.parity[pidx].assign(data, data + len);
  }
  // Enough pieces in total? Then the missing ones can probably be rebuilt.
  if (!complete && f.got + (int)f.parity.size() >= f.count && !f.parity.empty()) {
    complete = TryRecover(f);
    if (complete) ++recovered_;
  }
  if (!complete) return;

  // Frame complete. Every P-frame depends on the previous one, so a gap
  // means we must wait for the keyframe we're about to ask for.
  bool contiguous = lastDelivered_ == 0 || vh.frameId == lastDelivered_ + 1;
  bool key = f.key, is444 = f.is444, ten = f.ten;
  int hevc = f.codec;
  std::vector<uint8_t> frame = std::move(f.data);
  frame.resize(f.size);
  uint32_t id = vh.frameId;
  pending_.erase(pending_.begin(), pending_.upper_bound(id));
  if (key) {
    waitingKey_ = false;
  } else if (!contiguous) {
    waitingKey_ = true;
  }
  lastDelivered_ = id;
  if (waitingKey_) {
    RequestKeyframe();
    return;
  }
  DeliverFrame(std::move(frame), key, hevc, is444, ten);
}

void ClientSession::DeliverFrame(std::vector<uint8_t>&& data, bool key, int hevc, bool is444, bool ten) {
  {
    int w, h;
    {
      std::lock_guard<std::mutex> lk(statsMu_);
      w = stats_.width;
      h = stats_.height;
    }
    recorder_.OnVideo(data.data(), data.size(), key, hevc, w, h);  // does nothing unless a recording is on
  }
  std::lock_guard<std::mutex> lk(qMu_);
  // (The decoder first catches up by itself: while frames wait it skips showing some of them. Only
  // when even that isn't enough does the queue fill up.)
  if (queue_.size() >= 8 && !key) {
    // Decoder can't keep up: flush and resync on a keyframe.
    queue_.clear();
    waitingKey_ = true;
    RequestKeyframe();
    const uint64_t now = NowUs();
    // Frames pile up for a moment while the decoder is being set up (start of a session, change
    // of codec). That says nothing about its speed, so the first three seconds don't count.
    const uint64_t ready = decReadyUs_;
    if (now < ready || now - ready < 3'000'000ull) return;
    const int n = ++behind_;
    behindTimes_[n % 3] = now;
    // Three overloads within ten seconds while the picture is 10-bit: this PC can't afford the
    // extra work, so ask for the normal 8-bit picture instead of stuttering on.
    if (stream10_ && !tenBitDropped_ && n >= 3 && now - std::min({behindTimes_[0], behindTimes_[1], behindTimes_[2]}) < 10'000'000ull) {
      tenBitDropped_ = true;
      Log("client: 10-bit is too heavy for this PC; asking the host for 8-bit");
      SendControl(ControlKind::No10Bit);
      behindTimes_[0] = behindTimes_[1] = behindTimes_[2] = 0;  // judge the 8-bit picture afresh
    } else if (!fpsLowered_ && welcome_.fps > 60 && n >= 3 &&
               now - std::min({behindTimes_[0], behindTimes_[1], behindTimes_[2]}) < 10'000'000ull) {
      // Still falling behind at a high frame rate: a steady 60 beats a stuttering 120.
      fpsLowered_ = 60;
      Log("client: this PC can't decode %d fps; asking the host for 60", (int)welcome_.fps);
      SendControl(ControlKind::SetFps, 60);
      behindTimes_[0] = behindTimes_[1] = behindTimes_[2] = 0;
    }
    if (now - behindSentUs_ > 5'000'000ull) {
      behindSentUs_ = now;
      SendControl(ControlKind::DecoderBehind, (uint32_t)n);
    }
    return;
  }
  if (key) queue_.clear();
  queue_.push_back({std::move(data), key, hevc, is444, ten});
  qCv_.notify_one();
}

void ClientSession::DecodeLoop() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  VideoDecoder dec;
  int decHevc = -1, dec444 = -1, decTen = -1, av1KeyFails = 0;
  decReadyUs_ = ~0ull >> 1;  // no decoder yet in this session
  behind_ = 0;
  tenBitDropped_ = false;
  fpsLowered_ = 0;
  size_t decNameLen = 0;
  bool av1Refused = false, skipUntilKey = false;
  uint64_t lastCorruptUs = 0;
  int skipRun = 0;
  while (run_) {
    EncodedFrame ef;
    size_t waiting = 0;
    {
      std::unique_lock<std::mutex> lk(qMu_);
      qCv_.wait(lk, [&] { return !run_ || !queue_.empty(); });
      if (!run_) break;
      ef = std::move(queue_.front());
      queue_.pop_front();
      waiting = queue_.size();
    }
    if (ef.codec == 2 && av1Refused) continue;  // waiting for the host to switch away from AV1
    // A change between 8-bit and 10-bit also needs a fresh decoder: one that was set up for
    // 10-bit keeps reading two bytes per pixel, which shows an 8-bit picture squeezed into the
    // left half of the window with wrong colours.
    if (ef.codec != decHevc || (int)ef.is444 != dec444 || (int)ef.ten != decTen) {
      if (!ef.key) continue;
      // 4:4:4 can't be decoded by GPUs through D3D11: use all CPU cores instead.
      // AV1 is the opposite: it is decoded by the GPU only.
      if (!dec.Init(ef.codec, (opt_.hardwareDecode || ef.codec == 2) && !ef.is444)) {
        if (ef.codec == 2) {
          Log("client: this PC cannot decode AV1; asking the host for H.265/H.264");
          av1Refused = true;
          SendControl(ControlKind::CodecFallback);
          continue;
        }
        Fail("No decoder available for this stream.");
        break;
      }
      av1KeyFails = 0;
      decReadyUs_ = NowUs();
      decNameLen = 0;
      stream10_ = false;
      decHevc = ef.codec;
      dec444 = ef.is444;
      decTen = ef.ten;
      std::lock_guard<std::mutex> lk(statsMu_);
      stats_.decoder = dec.Name();
    }
    uint64_t t0 = NowUs();
    // After a damaged frame nothing is shown until the next full frame: a short freeze instead of
    // coloured artifacts.
    if (skipUntilKey && !ef.key) continue;
    skipUntilKey = false;
    // Frames are waiting behind this one: decode it, but don't spend time turning it into a
    // picture. At least every third frame is still shown, so the picture keeps moving.
    const bool show = ef.key || waiting < 2 || skipRun >= 2;
    skipRun = show ? 0 : skipRun + 1;
    AVFrame* f = dec.Decode(ef.data.data(), ef.data.size(), show);
    if (dec.Name().size() != decNameLen) {  // the decoder learns "10-bit" from the first picture
      decNameLen = dec.Name().size();
      stream10_ = dec.Is10Bit();
      std::lock_guard<std::mutex> lk(statsMu_);
      stats_.decoder = dec.Name();
    }
    // (A full frame is shown regardless, and this reacts at most once a second, so a decoder that
    // complains about everything can never freeze the picture for good.)
    if (dec.TakeCorrupt() && !ef.key && NowUs() - lastCorruptUs > 1'000'000ull) {
      lastCorruptUs = NowUs();
      skipUntilKey = true;
      RequestKeyframe();
      if (f) av_frame_free(&f);
      Log("client: a frame did not decode cleanly; asking the host for a full frame");
      continue;
    }
    if (!f && ef.codec == 2 && ef.key && ++av1KeyFails >= 2) {
      // The decoder opened but the graphics card has no AV1 support: full frames keep failing.
      Log("client: AV1 frames do not decode on this PC; asking the host for H.265/H.264");
      av1Refused = true;
      decHevc = -1;
      SendControl(ControlKind::CodecFallback);
      continue;
    }
    if (!f) continue;  // also the frames skipped to catch up
    decodeUsTotal_ += NowUs() - t0;
    ++framesDecoded_;
    {
      std::lock_guard<std::mutex> lk(frameMu_);
      av_frame_free(&latest_);  // renderer was slower than us; drop the older frame
      latest_ = f;
    }
    SDL_Event e{};
    e.type = userEvent_;
    SDL_PushEvent(&e);
  }
}

}  // namespace td
