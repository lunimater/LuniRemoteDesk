#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../common/clipboard.h"
#include "../common/crypto.h"
#include "../common/net.h"
#include "../common/protocol.h"
#include "recorder.h"
#include "../common/reliable.h"
#include "audio_player.h"
#include "video_decoder.h"

struct AVFrame;

namespace td {

struct ClientOptions {
  std::string host;
  uint16_t port = kDefaultHostPort;
  int portSpan = 1;          // >1: also try port+1 .. port+portSpan-1
  std::string password;
  uint16_t localPort = 0;
  int fps = 0;               // 0 = host decides
  int maxBitrateKbps = 0;    // 0 = host decides
  int maxWidth = 0, maxHeight = 0;  // 0 = host's native resolution
  bool hevc = true;
  bool av1 = false;          // ask for AV1 (host falls back to H.265/H.264 if it can't)
  bool hardwareDecode = true;
  AudioCodec audio = AudioCodec::Opus;
  bool clipboard = true;         // keep both clipboards in sync
  int screenWidth = 0, screenHeight = 0, screenHz = 0;  // this PC's screen
  bool matchResolution = false;  // ask the host to switch its display to our screen mode
  bool chroma444 = false;        // ask for full-resolution colour (sharper text)
  bool tenBit = false;           // ask for 10-bit colour (smoother gradients)
};

// The host's mouse cursor image (straight-alpha BGRA).
struct CursorUpdate {
  uint32_t id = 0;
  int width = 0, height = 0, hotX = 0, hotY = 0;
  std::vector<uint8_t> bgra;
};

struct FileProgress {
  bool active = false;
  std::string name;
  uint64_t sent = 0, total = 0;
  int queued = 0;
};

enum class ClientState { Idle, Connecting, Streaming, Failed, Ended };

struct ClientStats {
  double fps = 0, mbps = 0, lossPct = 0, rttMs = 0, decodeMs = 0;
  int width = 0, height = 0;
  int bitrateKbps = 0;
  std::string decoder, hostName;
  uint64_t keyframeRequests = 0;
  uint64_t framesRecovered = 0;  // frames rebuilt from parity packets
  int fecPct = 0;
  bool chroma444 = false;
};

// One video frame being put together from its fragments.
struct PendingFrame {
  std::vector<uint8_t> data;  // fragCount * kVideoChunk, zero padded
  std::vector<bool> have;
  std::map<int, std::vector<uint8_t>> parity;  // parity index -> bytes
  uint16_t got = 0, count = 0;
  uint32_t size = 0;
  uint8_t fecPct = 0;
  bool key = false, is444 = false, ten = false;
  int codec = 0;  // VideoCodec value
  uint64_t firstUs = 0;
};

class ClientSession {
 public:
  ~ClientSession() { Stop(); }
  // userEventType: SDL user event pushed when a new frame is ready.
  void Start(const ClientOptions& opt, uint32_t userEventType);
  void Stop();
  ClientState State() const { return state_; }
  std::string Message();
  ClientStats Stats();
  // Latest decoded frame (caller frees with av_frame_free), or null.
  AVFrame* TakeFrame();
  void SendInput(const std::vector<InputEvent>& events);
  uint16_t LocalPort() const { return localPort_; }
  // -1 unknown, 0 = a game on the host hid the cursor, 1 = visible.
  // 0: the host says the game wants raw mouse movement. 1: normal pointer. -1: unknown.
  int CursorVisible() const { return cursorVisible_; }
  // The host cursor is hidden (the game draws its own, or none).
  bool CursorHidden() const { return cursorHidden_; }
  // Where the host's cursor was when it last became visible (0-65535 across the picture).
  bool CursorPos(int& nx, int& ny) const {
    const uint64_t v = cursorPos_;
    if (!(v & 2)) return false;
    nx = (int)(v >> 16 & 0xFFFF);
    ny = (int)(v >> 32 & 0xFFFF);
    return true;
  }
  bool GamepadUnavailable() const { return gamepadUnavailable_; }
  // Counts the host's "that window isn't an allowed app" notes.
  int AppLimitNotes() const { return appLimitNotes_; }
  // True once 10-bit was switched off because this PC could not decode it fast enough.
  bool TenBitDropped() const { return tenBitDropped_; }
  // The lower frame rate this PC asked for because it could not decode faster; 0 if it never had to.
  int FpsLowered() const { return fpsLowered_; }
  // Latest rumble request from the host for pad `index` (consumed on read).
  bool TakeRumble(int index, uint8_t& large, uint8_t& small);
  uint16_t HostPort() const { return hostPort_; }
  // Milliseconds since the host was last heard from (0 while all is well).
  int SilenceMs() const { return silenceMs_; }
  // The session ended because the host was unreachable for 30 seconds.
  bool Lost() const { return lost_; }
  // The host answered and said no (wrong password, busy): retrying won't help.
  bool Rejected() const { return rejected_; }
  // New cursor shape from the host, if any (call from the UI thread).
  bool TakeCursor(CursorUpdate& out);
  // Sends a file to the host's Downloads folder. Returns false if the host doesn't allow it.
  bool QueueFile(const std::wstring& path);
  void CancelFiles();
  FileProgress Progress();
  // Finished transfers: text is the saved path or the reason it failed.
  bool TakeFileEvent(bool& ok, std::string& text);
  // One Opus packet from the microphone (any thread).
  void SendMic(const uint8_t* opus, size_t len);
  // What the host told us about itself.
  std::string HostMacs();
  std::string HostMicDevice();
  // The recording device that became the host's default microphone ("" if none).
  std::string HostMicAs();
  // The host confirmed that our microphone packets arrive.
  bool HostHearsMic() const { return hostMicRx_; }
  bool HostAllowsFiles();
  int HostDisplays() const { return hostDisplays_; }   // monitors on the host the guest may switch between
  int HostDisplay() const { return hostDisplay_; }
  void SelectDisplay(int index);
  // Record the session to an .mkv file (video as received, plus sound). Starts at the next full frame.
  void StartRecording(const std::string& utf8Path) { recorder_.Start(utf8Path); RequestKeyframe(); }
  void StopRecording() { recorder_.Stop(); }
  bool Recording() { return recorder_.Active(); }
  double RecordingSeconds() { return recorder_.Seconds(); }
  std::string RecordingError() { return recorder_.Error(); }
  void SendCtrlAltDel() { SendControl(ControlKind::SendSas); }
  void RestartHost() { SendControl(ControlKind::RestartHost); }

 private:
  void NetLoop();
  bool Handshake();
  void OnVideo(const uint8_t* p, size_t n);
  void DeliverFrame(std::vector<uint8_t>&& data, bool key, int codec, bool is444, bool ten);
  void RequestKeyframe();
  void SendControl(ControlKind k, uint32_t v1 = 0, uint64_t v2 = 0);
  void DecodeLoop();
  void FileLoop();
  void HandleReliable(uint8_t type, std::vector<uint8_t>& data);
  bool TryRecover(PendingFrame& f);
  void Fail(const std::string& msg);

  ClientOptions opt_;
  uint32_t userEvent_ = 0;
  UdpSocket sock_;
  Endpoint host_;
  std::unique_ptr<SecureChannel> chan_;
  std::thread net_, decode_;
  std::atomic<bool> run_{false};
  std::atomic<uint16_t> localPort_{0}, hostPort_{0};
  std::atomic<int> cursorVisible_{-1};
  std::atomic<bool> cursorHidden_{false};
  std::atomic<uint64_t> cursorPos_{0};
  std::atomic<bool> gamepadUnavailable_{false};
  std::atomic<int> appLimitNotes_{0};
  // Decoder overload: how often the queue overflowed, and whether 10-bit was given up because of it.
  std::atomic<int> behind_{0};
  std::atomic<bool> stream10_{false}, tenBitDropped_{false};
  std::atomic<int> fpsLowered_{0};  // frame rate asked for because of overload; 0 = not lowered
  uint64_t behindTimes_[3] = {0, 0, 0};
  uint64_t behindSentUs_ = 0;
  std::atomic<uint64_t> decReadyUs_{~0ull >> 1};  // far future until the first decoder exists
  std::mutex rumbleMu_;
  struct Rumble { bool pending = false; uint8_t large = 0, small = 0; } rumble_[4];
  std::atomic<ClientState> state_{ClientState::Idle};
  std::mutex msgMu_;
  std::string message_;
  WelcomeMsg welcome_{};

  // Reassembly
  std::map<uint32_t, PendingFrame> pending_;
  uint32_t lastDelivered_ = 0;
  bool waitingKey_ = true;
  uint64_t lastKeyReqUs_ = 0;

  // Decode queue
  struct EncodedFrame { std::vector<uint8_t> data; bool key; int codec; bool is444; bool ten; };
  std::mutex qMu_;
  std::condition_variable qCv_;
  std::deque<EncodedFrame> queue_;
  std::mutex frameMu_;
  AVFrame* latest_ = nullptr;
  AudioPlayer audio_;

  // Reliable side channel: clipboard, files, cursor shapes, host info
  ReliableChannel rel_;
  ClipboardSync clipboard_;
  std::mutex cursorMu_;
  std::map<uint32_t, CursorUpdate> cursorCache_;
  CursorUpdate cursorPending_;
  bool cursorDirty_ = false;
  std::mutex infoMu_;
  std::string hostMacs_, hostMic_, hostMicAs_;
  std::atomic<bool> hostMicRx_{false};
  bool hostFiles_ = false;
  Recorder recorder_;
  std::atomic<int> hostDisplays_{1}, hostDisplay_{0};
  std::thread files_;
  std::mutex fileMu_;
  std::condition_variable fileCv_;
  std::deque<std::wstring> fileQueue_;
  std::deque<std::pair<bool, std::string>> fileEvents_;
  FileProgress progress_;
  std::atomic<bool> fileCancel_{false};
  std::atomic<uint32_t> fileRefused_{0};  // id the host turned down: stop sending it
  std::atomic<int> silenceMs_{0};
  uint64_t hostDeafSinceUs_ = 0;  // the host says it stopped hearing us (it sends KeepAlive instead of video)
  std::atomic<bool> lost_{false}, rejected_{false};
  std::atomic<uint32_t> micSeq_{0};
  std::atomic<uint64_t> recovered_{0};
  std::atomic<int> fecPct_{0};
  std::atomic<bool> is444_{false};

  // Input
  std::mutex inputMu_;
  uint32_t inputSeq_ = 0;

  // Stats
  std::mutex statsMu_;
  ClientStats stats_;
  std::atomic<uint64_t> bytesRecv_{0}, framesDecoded_{0}, decodeUsTotal_{0}, keyReqs_{0};
  uint64_t packetsRecv_ = 0, seqBase_ = 0;
};

}  // namespace td
