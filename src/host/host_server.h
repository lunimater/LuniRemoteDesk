#pragma once
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "../common/config.h"
#include "../common/crypto.h"
#include "../common/net.h"
#include "../common/clipboard.h"
#include "../common/protocol.h"
#include "../common/reliable.h"
#include "../common/util.h"
#include "audio_capture.h"
#include "default_mic.h"
#include "display_mode.h"
#include "file_receiver.h"
#include "app_filter.h"
#include "input_injector.h"
#include "mic_player.h"
#include "privacy_mode.h"
#include "speaker_mute.h"
#include "virtual_gamepads.h"
#include "web_server.h"

namespace td {

struct HostStatus {
  bool running = false;
  std::string error;
  std::string listenAddress;   // "100.x.y.z:47800" or "port 47800"
  int port = 0;
  bool guestConnected = false;
  std::string guestName, guestAddress, encoder;
  int width = 0, height = 0;
  double fps = 0, mbps = 0;
  int targetKbps = 0;
  bool privacyActive = false;
  bool chroma444 = false, virtualDisplay = false;
  int fecPct = 0;
  std::string micDevice;
  bool micReceiving = false;
};

class HostServer {
 public:
  ~HostServer() { Stop(); }
  // Reads settings from `configPath` (created with defaults if missing).
  bool Start(const std::string& configPath);
  void Stop();
  bool Running() const { return running_; }
  bool GuestConnected() const { return streaming_; }
  void Kick();
  HostStatus Status();

  // Browser guests (see web_server.h).
  struct WebChallenge {
    uint8_t salt[16];
    uint32_t iterations;
    std::string hostName;
    bool busy;
  };
  WebChallenge GetWebChallenge();
  bool VerifyWebAuth(const uint8_t cn[32], const uint8_t hn[32], const uint8_t proof[32], uint8_t hostProof[32],
                     std::string* why);
  bool BeginWebSession(WebSession* ws, int maxW, int maxH, int fps, std::string* why);
  void EndWebSession(WebSession* ws, const char* why);
  void WebInput(const InputEvent* ev, size_t n);
  void WebAlive() { lastRecvUs_ = NowUs(); }
  void WebRequestKeyframe() { keyRequested_ = true; }

  // Hashes a new password into the config (used by the settings UI).
  static void SetPassword(Config& cfg, const std::string& password);

 private:
  void NetLoop();
  void VideoLoop();
  void HandleHello(const Endpoint& from, const uint8_t* p, size_t n);
  void HandleAuth(const Endpoint& from, const uint8_t* p, size_t n);
  void HandleSealed(uint8_t* pkt, size_t n);
  void HandleControl(const ControlMsg& m);
  void HandleWake(const Endpoint& from, const uint8_t* p, size_t n);
  void HandleReliable(uint8_t type, std::vector<uint8_t>& data);
  void SendFileResult(uint32_t id, bool ok, const std::string& text);
  void SetupDisplay();
  void StartSession(const Endpoint& from, const AuthMsg& auth);
  void BeginCommon();
  void EndSession(const char* why, ControlKind notify, bool lock = true);
  void SendPlain(const Endpoint& to, PacketType t, const void* payload, size_t len);
  void SendSealed(PacketType t, const void* payload, size_t len);
  void Reject(const Endpoint& to, RejectReason r, const char* text);

  Config cfg_;
  uint8_t pwKey_[32] = {};
  uint8_t salt_[16] = {};
  UdpSocket sock_;
  std::thread net_, video_;
  std::atomic<bool> running_{false}, streaming_{false};
  std::string error_;
  std::string listen_;
  int port_ = 0;
  std::atomic<bool> kickRequested_{false};

  struct Pending {
    Endpoint ep;
    uint8_t clientNonce[32], hostNonce[32];
    char clientName[64];
    uint64_t timeUs = 0;
    bool valid = false;
  } pending_;
  std::map<uint32_t, std::pair<int, uint64_t>> failures_;  // ip -> (count, last failure)

  // Session (touched by net thread; video/audio threads only read)
  std::unique_ptr<SecureChannel> chan_;
  Endpoint peer_;
  uint8_t sessionClientNonce_[32] = {};
  uint8_t sessionClientProof_[32] = {};
  WelcomeMsg welcome_{};
  std::atomic<uint64_t> lastRecvUs_{0}, lastInputUs_{0};
  uint64_t lastRateChangeUs_ = 0;
  std::recursive_mutex sessionMu_;
  std::mutex injMu_, webAuthMu_;
  std::atomic<WebSession*> web_{nullptr};
  bool endingFromWeb_ = false;
  WebServer webServer_;
  int webFailures_ = 0;
  uint64_t webLastFailUs_ = 0;
  uint32_t lastInputSeq_ = 0;
  int fps_ = 60, maxKbps_ = 50000;
  bool hevc_ = true;
  void History(const std::string& line);  // appends to sessions.log next to the host settings
  uint64_t sessionStartedUs_ = 0;
  std::string historyWho_;
  // Device approval: besides the password, a device must be on the host's approved list.
  // A device is identified by its address, which on a tailnet belongs to exactly one device.
  bool DeviceApproved(const std::string& ip, const std::string& name);
  std::atomic<int> displayIndex_{-1};  // monitor picked by the guest for this session (-1: the host's setting)
  std::atomic<bool> av1_{false}, encoderReset_{false}, no10Bit_{false};
  AudioCodec audioCodec_ = AudioCodec::Opus;
  std::atomic<int> targetKbps_{20000};
  std::atomic<int> maxW_{0}, maxH_{0};  // client's requested max stream size
  uint64_t lastInfoUs_ = 0;
  std::atomic<bool> keyRequested_{false};

  InputInjector injector_;
  AppFilter appFilter_;
  uint64_t appNoteUs_ = 0;
  void Inject(const InputEvent& e);
  VirtualGamepads gamepads_;
  bool gamepadWarned_ = false;
  void HandleGamepad(const InputEvent& e);
  std::mutex rectMu_;
  RECT rect_{};
  std::atomic<bool> rectDirty_{false};
  // Reliable side channel and what rides on it (desktop guests only).
  ReliableChannel rel_;
  ClipboardSync clipboard_;
  FileReceiver files_;
  MicPlayer mic_;
  uint32_t lastMicSeq_ = 0;
  std::atomic<uint64_t> micPackets_{0};
  DefaultMicSwitch defaultMic_;
  std::string micAs_;  // recording device apps on this PC see the guest as
  uint64_t lastWakeUs_ = 0;
  // Display changes for the session.
  DisplayModeSwitch modeSwitch_;
  VirtualDisplaySession vdisplay_;
  std::wstring sessionDisplay_;  // capture this display instead of the configured one
  int reqScreenW_ = 0, reqScreenH_ = 0, reqScreenHz_ = 0;
  uint8_t reqFlags_ = 0;
  // Bitrate control: the rate at which packets last went missing becomes a
  // ceiling, which is raised again slowly and carefully (see HandleControl).
  int futileCuts_ = 0, rateBeforeCuts_ = 0;
  int bestRttMs_ = 0, slowRun_ = 0;
  uint64_t cleanBusyUs_ = 0, rateStampUs_ = 0, rateStampBytes_ = 0;  // time spent sending near the target without loss  // delay-based slowdown (see ControlKind::Delay)
  uint64_t lastCutUs_ = 0, holdCutsUntilUs_ = 0;
  double lastCutDelivered_ = 0;
  int ceilingKbps_ = 0, lastGoodKbps_ = 0, mildLossRun_ = 0, lossHits_ = 0, provenKbps_ = 0, fecHold_ = 0;
  uint64_t lastLossUs_ = 0, lastProbeUs_ = 0, probeWaitUs_ = 20'000'000ull, fecHoldUntilUs_ = 0;
  std::map<uint32_t, std::pair<int, uint64_t>> learnedKbps_;  // per guest address: ceiling, when
  std::atomic<bool> stalled_{false};  // nothing heard from the guest for a moment; session kept
  std::atomic<int> fecPct_{0};
  double lossAvg_ = 0;
  std::atomic<bool> is444_{false};
  PrivacyMode privacy_;
  AudioCapture audio_;
  SpeakerMute speakers_;
  uint32_t audioSeq_ = 0;

  // Stats
  std::mutex statsMu_;
  std::string guestName_, encoderName_;
  int width_ = 0, height_ = 0;
  std::atomic<uint64_t> bytesSent_{0}, framesSent_{0};
  uint64_t statBytes_ = 0, statFrames_ = 0, statTimeUs_ = 0;
  double fps_measured_ = 0, mbps_measured_ = 0;
};

}  // namespace td
