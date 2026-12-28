#pragma once
#include <SDL.h>
#include <windows.h>

#include <future>
#include <utility>
#include <map>
#include <string>
#include <vector>

#include "../client/client_session.h"
#include "../client/mic_capture.h"
#include "tray.h"
#include "../common/config.h"
#include "../common/tailscale.h"
#include "../host/capture_dxgi.h"
#include "../host/host_server.h"
#include "updater.h"

struct AVFrame;

namespace td {

// Last lines of a text file (the end of a log).
std::vector<std::string> ReadLogTail(const std::string& path, size_t maxBytes = 48 * 1024);

class App {
 public:
  int Run();
  void SetJustUpdated(bool v) { justUpdated_ = v; }
  void SetStartHidden(bool v) { startHidden_ = v; }
  // Picture mode for the documentation: opens with made-up example devices and fresh
  // default settings (nothing of this PC is shown), saves a PNG of each page into
  // `dir` and exits. Hosting, the tray and all system changes are off in this mode.
  void SetDemoShots(const std::string& dir) { demo_ = true; shotDir_ = dir; }

 private:
  enum class Page { Computers, ClientSettings, HostSettings, Updates, Log, Tutorial };

  bool InitWindow();
  void Shutdown();
  void ApplyStyle(float scale);
  void SetTheme(bool light);
  void RefreshTailscale();
  void PollTailscale();
  void DrawTailscaleTab();
  void HandleEvent(const SDL_Event& e);
  void HandleStreamInput(const SDL_Event& e);
  void FlushInput();
  void UpdateTexture(AVFrame* f);
  void SetGrab(bool on);
  void SetOverlay(bool on);
  void SetFullscreen(bool on);
  void SetImmersive(bool on);
  // Game controllers & game-friendly helpers
  void OpenPad(int deviceIndex);
  void ClosePad(SDL_JoystickID id);
  void HandlePadEvent(const SDL_Event& e);
  void QueuePads(bool all);
  void UpdateGameHelpers();
  void Toast(const std::string& text, uint64_t ms = 3500);
  // Cursor shapes, file transfer results, microphone, Wake-on-LAN
  void UpdateSideChannel();
  void ApplyCursor();
  void StartMic();
  void StopMic();
  void PickAndSendFile();
  void WakePeer(const std::string& name, const std::string& macs);
  std::string SavedMacs(const TailscalePeer& peer);
  void DrawHud();

  void DrawUi();
  void DrawSidebar();
  void DrawComputers();
  void DrawClientSettings();
  void DrawHostSettings();
  void DrawHostStatusTab(const HostStatus& hs);
  void DrawWebAccessTab();
  // Start with Windows (see startup.h)
  void RefreshStartupState();
  void SetStartWithWindows(bool on);
  bool SetOpenAtSignIn(bool on, std::string* error);
  void DrawLog();
  // Tutorial page and changelog (guide.cpp)
  void DrawTutorial();
  void DrawWhatsNew();
  void DrawChangelog(const std::string& since, bool all);
  void CheckVersionChange();
  void DrawUpdates();
  void InspectUpdateFile(const std::wstring& path);
  void InstallUpdate(bool rollback);
  void CheckUpdateFolder();
  void DrawOverlay();
  void DrawConnecting();

  void Connect(const std::string& host);
  void Disconnect();
  void RefreshPeers();
  void StartHosting();
  void StopHosting();
  bool HostOwnedElsewhere() const { return serviceInstalled_ || hostMutex_ == nullptr; }
  void ReloadHostConfig();
  bool AcquireHostRole();
  void ReleaseHostRole();
  void TakeOverHosting();
  int CloseOtherCopies();

  SDL_Window* win_ = nullptr;
  SDL_Renderer* ren_ = nullptr;
  SDL_Texture* tex_ = nullptr;
  int texW_ = 0, texH_ = 0;
  uint32_t texFmt_ = 0;
  SDL_YUV_CONVERSION_MODE texYuv_ = SDL_YUV_CONVERSION_BT709;
  SDL_Rect videoRect_{};
  uint32_t frameEvent_ = 0;
  bool quit_ = false;

  Config clientCfg_, hostCfg_;
  HostServer host_;
  void* hostMutex_ = nullptr;
  ClientSession client_;
  Page page_ = Page::Computers;

  bool streaming_ = false;      // client window is showing a remote desktop
  bool overlay_ = false;
  bool immersive_ = false;
  bool relativeMouse_ = false;
  bool fullscreen_ = false;
  bool grabApplied_ = false;
  bool needRedraw_ = true;
  float scale_ = 1.0f;
  bool light_ = false;

  // Tailscale account state
  TailscaleState ts_;
  std::future<TailscaleState> tsFuture_;
  bool tsLoading_ = false, tsChecked_ = false, tsLoginWasActive_ = false;
  uint64_t tsLastPollUs_ = 0;
  TailscaleLogin tsLogin_;
  bool selectTsTab_ = false, selectAddrTab_ = false;
  int compTab_ = 0, clientTab_ = 0, hostTab_ = 0, updTab_ = 0, logTab_ = 0, tutTab_ = 0;
  bool showWhatsNew_ = false;
  std::string whatsNewSince_;  // version before this update ("" = unknown)
  bool startupService_ = false, startupTask_ = false, startupMsgOk_ = false;
  std::string startupMsg_;
  std::string webMsg_;
  // Web access: `tailscale serve` runs off the UI thread.
  std::future<std::string> webJob_;
  bool webJobEnabling_ = false, webServed_ = false, webServeChecked_ = false;
  std::string webEnableUrl_;
  void ApplyHostChange();
  bool webMsgOk_ = false;

  struct Pad {
    SDL_GameController* c = nullptr;
    SDL_JoystickID id = -1;
    bool dirty = false;
    uint16_t buttons = 0;
    uint8_t lt = 0, rt = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    std::string name;
  } pads_[4];
  uint64_t lastPadRefreshUs_ = 0;
  int lastCursorVisible_ = -1;
  bool hud_ = false;
  bool padWarnShown_ = false;
  int appLimitSeen_ = 0;
  bool tenBitNoteShown_ = false, fpsNoteShown_ = false;
  std::vector<std::string> runningApps_;  // for Hosting > Privacy > Allowed apps
  bool vigemOk_ = true;
  MicCapture mic_;
  // Notification-area icon: the app can run with no window or taskbar button.
  TrayIcon tray_;
  bool hidden_ = false, startHidden_ = false, trayHintShown_ = false, lastGuest_ = false;
  uint64_t trayTipUs_ = 0;
  void HideToTray();
  void ShowFromTray();
  void UpdateTray();
  // Unstable connection: warning icon first, automatic reconnect after 30 s without contact.
  ClientOptions lastOpts_;        // kept (in memory only) while connected, for reconnecting
  bool reconnecting_ = false;
  uint64_t reconnectUntilUs_ = 0, reconnectRetryUs_ = 0, unstableSinceUs_ = 0;
  int reconnectTries_ = 0;
  bool linkUnstable_ = false;
  void Reconnect();
  void DrawLinkBadge();
  // Toolbar shown at the top of the stream when the pointer touches the top edge.
  bool barHot_ = false;       // the pointer is on the toolbar: clicks belong to it, not to the host
  uint64_t barUntilUs_ = 0;
  void DrawSessionBar();
  void ToggleMic();
  std::string micTestMsg_;
  // Direct or through a Tailscale relay? Checked in the background while connected.
  std::future<std::string> pathJob_;
  std::string linkPath_;
  uint64_t pathCheckUs_ = 0;
  int pendingCursorVisible_ = -1;
  uint64_t pendingCursorUs_ = 0;
  SDL_Cursor* blankCursor_ = nullptr;  // shown while a game hides the cursor and draws its own
  SDL_Cursor* hostCursor_ = nullptr;
  SDL_Cursor* appliedCursor_ = nullptr;
  std::string connectedHost_;
  bool macSaved_ = false, knownSaved_ = false, peersLoaded_ = false;
  uint64_t peersRefreshedUs_ = 0;
  void MarkKnown(const std::string& id);
  bool KnownDevice(const TailscalePeer& peer);
  std::future<int> wakeJob_;
  std::string wakeMsg_, wakeName_;
  bool wakeMsgOk_ = false;
  std::vector<std::string> micList_, playbackList_;
  std::string cableName_;
  uint64_t audioListUs_ = 0;
  void RefreshAudioLists();
  std::string virtualDisplayName_;
  uint64_t virtualCheckUs_ = 0;
  std::string toast_;
  uint64_t toastUntilUs_ = 0;
  uint64_t streamStartUs_ = 0;

  std::vector<InputEvent> input_;
  bool absPending_ = false;
  InputEvent absEvent_{};
  int relX_ = 0, relY_ = 0;

  std::vector<TailscalePeer> peers_;
  std::string peersError_, selfIp_;
  std::future<std::pair<std::vector<TailscalePeer>, std::string>> peersFuture_;
  bool peersLoading_ = false;
  char addr_[256] = {};
  char password_[128] = {};
  bool remember_ = true;
  std::string connectError_;

  char newPw_[128] = {}, newPw2_[128] = {};
  std::string hostMsg_;
  std::vector<DisplayInfo> displays_;
  bool serviceInstalled_ = false;
  bool hostWritable_ = true;
  bool firewallOk_ = true;
  bool hostMsgOk_ = false;
  HANDLE hostStopEvent_ = nullptr;

  // Local updates
  bool justUpdated_ = false;
  UpdateCandidate update_;
  std::string updateMsg_;
  std::future<UpdateCandidate> folderCheck_;
  bool folderChecking_ = false;
  // Per-device extras on the Computers page: nickname, favourite, last use, own stream settings, connection test.
  std::string DevKey(const char* prefix, const std::string& id);
  std::string Pref(const std::string& host, const char* key, const std::string& def);
  std::future<std::string> testJob_;
  std::string testIp_;
  std::map<std::string, std::string> testResult_;
  bool recErrorShown_ = false;
  bool shotPending_ = false, restartPending_ = false;
  uint64_t restartArmedUs_ = 0;
  long long historySize_ = -1;
  void SaveRemoteScreenshot();
  void ToggleRecording();
  bool demo_ = false;
  std::string shotDir_;
  void SetupDemo();
  bool DemoStep();  // called once per frame after drawing; true when all pictures are saved
  uint64_t selfTestStartedUs_ = 0;
  // Online update check (GitHub releases of the repository set in Updates).
  bool onlineChecking_ = false, onlineDownloading_ = false;
  std::future<OnlineRelease> onlineCheck_;
  std::future<UpdateCandidate> onlineDownload_;
  OnlineRelease online_;
  std::string onlineMsg_;
  void PollUpdateJobs();
  void CheckOnline();
  void DownloadOnline();
  std::string UpdateRepo();
  bool allowDowngrade_ = false;
};

}  // namespace td
