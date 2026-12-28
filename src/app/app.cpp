#include "app.h"
#include "../common/upnp.h"

#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <commdlg.h>

#include <SDL_syswm.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <cstring>
#include <functional>

#include "../client/keymap.h"
#include "../common/clipboard.h"
#include "../common/crypto.h"
#include "../common/firewall.h"
#include "../common/paths.h"
#include "../common/wol.h"
#include "../host/display_mode.h"
#include "../host/mic_player.h"
#include "../host/service.h"
#include "../host/virtual_gamepads.h"
#include "../version.h"
#include "startup.h"
#include "ui/ui_kit.h"
#include "../common/util.h"

namespace td {

// ---------------------------------------------------------------- helpers

static std::string PasswordKey(const std::string& host) {
  std::string k = "pw_";
  for (char c : host) k.push_back(isalnum((unsigned char)c) ? c : '_');
  return k;
}


// ---------------------------------------------------------------- setup

bool App::InitWindow() {
  std::string renderer = clientCfg_.Get("renderer", "direct3d11");
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, renderer.c_str());
  SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
  SDL_SetHint(SDL_HINT_GRAB_KEYBOARD, "1");
  SDL_SetHint(SDL_HINT_ALLOW_ALT_TAB_WHILE_GRABBED, "0");
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
  SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) {
    MessageBoxA(nullptr, SDL_GetError(), "LuniRemoteDesk", MB_ICONERROR);
    return false;
  }
  frameEvent_ = SDL_RegisterEvents(1);
  win_ = SDL_CreateWindow("LuniRemoteDesk", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 820,
                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                              (clientCfg_.GetBool("app_maximized", true) ? SDL_WINDOW_MAXIMIZED : 0));
  if (!win_) return false;
  {
    // The app always runs as administrator; let normal (non-elevated) Explorer
    // windows still drag files onto it (update .exe/.zip drops).
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (SDL_GetWindowWMInfo(win_, &wm)) {
      HWND h = wm.info.win.window;
      ChangeWindowMessageFilterEx(h, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
      ChangeWindowMessageFilterEx(h, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
      ChangeWindowMessageFilterEx(h, 0x0049 /*WM_COPYGLOBALDATA*/, MSGFLT_ALLOW, nullptr);
    }
  }
  Uint32 flags = SDL_RENDERER_ACCELERATED;
  if (clientCfg_.GetBool("vsync", false)) flags |= SDL_RENDERER_PRESENTVSYNC;
  ren_ = SDL_CreateRenderer(win_, -1, flags);
  if (!ren_) ren_ = SDL_CreateRenderer(win_, -1, 0);
  if (!ren_) return false;
  SDL_RendererInfo info{};
  SDL_GetRendererInfo(ren_, &info);
  Log("ui: renderer %s%s", info.name, (info.flags & SDL_RENDERER_PRESENTVSYNC) ? " (vsync)" : "");

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  float dpi = 96.f;
  SDL_GetDisplayDPI(SDL_GetWindowDisplayIndex(win_), &dpi, nullptr, nullptr);
  float scale = std::max(1.0f, dpi / 96.f);
  ui::LoadFonts(scale);  // embedded Inter + Lucide icons
  ApplyStyle(scale);
  ImGui_ImplSDL2_InitForSDLRenderer(win_, ren_);
  ImGui_ImplSDLRenderer2_Init(ren_);
  return true;
}

// ---------------------------------------------------------------- hosting

bool App::AcquireHostRole() {
  if (hostMutex_) return true;
  if (!hostStopEvent_) hostStopEvent_ = CreateEventW(nullptr, TRUE, FALSE, L"Local\\LuniRemoteDeskHostStop");
  SetLastError(0);
  HANDLE m = CreateMutexW(nullptr, TRUE, L"Local\\LuniRemoteDeskHost");
  if (m && GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(m);
    m = nullptr;
  }
  hostMutex_ = m;
  return m != nullptr;
}

void App::ReleaseHostRole() {
  if (!hostMutex_) return;
  ReleaseMutex((HANDLE)hostMutex_);
  CloseHandle((HANDLE)hostMutex_);
  hostMutex_ = nullptr;
}

void App::TakeOverHosting() {
  hostMsgOk_ = false;
  if (hostStopEvent_) SetEvent(hostStopEvent_);  // the owner (UI or --host) stops and lets go
  bool got = false;
  for (int i = 0; i < 30 && !(got = AcquireHostRole()); ++i) Sleep(200);
  if (hostStopEvent_) ResetEvent(hostStopEvent_);
  if (!got) {
    hostMsg_ = "The other copy didn't respond. Use \"Close other LuniRemoteDesk copies\".";
    return;
  }
  StartHosting();
  if (host_.Running()) {
    hostMsg_ = "Hosting here now.";
    hostMsgOk_ = true;
  }
}

int App::CloseOtherCopies() {
  int closed = 0;
  DWORD self = GetCurrentProcessId();
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32W pe{sizeof(pe)};
  for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
    if (pe.th32ProcessID == self) continue;
    if (_wcsicmp(pe.szExeFile, L"LuniRemoteDesk.exe") != 0 && _wcsicmp(pe.szExeFile, L"TailDesk.exe") != 0)
      continue;
    HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
    if (p && TerminateProcess(p, 0)) ++closed;
    if (p) CloseHandle(p);
  }
  CloseHandle(snap);
  Log("host: closed %d other LuniRemoteDesk/TailDesk process(es)", closed);
  return closed;
}

void App::StartHosting() {
  hostMsg_.clear();
  if (HostOwnedElsewhere()) return;
  if (!host_.Start(hostCfg_.Path())) hostMsg_ = host_.Status().error;
  hostCfg_.Load(hostCfg_.Path(), kHostDefaults);  // pick up hashed password
}

void App::StopHosting() { host_.Stop(); }

void App::ReloadHostConfig() {
  serviceInstalled_ = ServiceInstalled();
  hostCfg_.Load(HostConfigPath(), kHostDefaults);
  UpnpStart(HostConfigPath());
  UpnpSetWanted(hostCfg_.GetBool("upnp", false));
  // In service mode host.ini lives in ProgramData: writable only when elevated.
  HANDLE h = CreateFileW(Widen(hostCfg_.Path()).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_ALWAYS, 0, nullptr);
  hostWritable_ = h != INVALID_HANDLE_VALUE;
  if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

// ---------------------------------------------------------------- connect

void App::Connect(const std::string& host) {
  connectError_.clear();
  if (host_.GuestConnected() && hostCfg_.GetBool("block_daisy_chaining", false)) {
    connectError_ = "A guest is connected to this PC and daisy-chaining is blocked.";
    return;
  }
  std::string h = host;
  uint16_t port = kDefaultHostPort;
  int span = kHostPortSpan;  // no port given: probe the host's whole start-port range
  auto colon = h.rfind(':');
  if (colon != std::string::npos) {
    port = (uint16_t)atoi(h.c_str() + colon + 1);
    h = h.substr(0, colon);
    span = 1;
  }
  std::string pw = password_;
  if (pw.empty()) pw = UnprotectString(clientCfg_.Get(PasswordKey(h)));
  if (pw.empty()) {
    connectError_ = "Enter the host's password.";
    CopyStr(addr_, sizeof(addr_), host);
    return;
  }
  if (remember_) clientCfg_.Set(PasswordKey(h), ProtectString(pw));
  clientCfg_.Set("last_host", host);
  clientCfg_.SetBool("remember_password", remember_);
  clientCfg_.Save();

  ClientOptions o;
  o.host = h;
  o.port = port;
  o.portSpan = span;
  o.password = pw;
  o.localPort = (uint16_t)clientCfg_.GetInt("client_port", 0);
  const std::string hostOnly = h.substr(0, h.rfind(':') == std::string::npos ? h.size() : h.rfind(':'));
  o.fps = atoi(Pref(hostOnly, "fps", "0").c_str());
  o.maxBitrateKbps = atoi(Pref(hostOnly, "bandwidth_mbps", "0").c_str()) * 1000;
  restartPending_ = false;
  {
    std::string res = Pref(hostOnly, "stream_resolution", "display");
    if (res == "display") {
      SDL_DisplayMode dm{};
      if (SDL_GetCurrentDisplayMode(SDL_GetWindowDisplayIndex(win_), &dm) == 0) {
        o.maxWidth = dm.w;
        o.maxHeight = dm.h;
      }
    } else if (res == "1080") { o.maxWidth = 1920; o.maxHeight = 1080; }
    else if (res == "1440") { o.maxWidth = 2560; o.maxHeight = 1440; }
    else if (res == "2160") { o.maxWidth = 3840; o.maxHeight = 2160; }
    // "native": 0 x 0 -> the host's full resolution
  }
  {
    SDL_DisplayMode dm{};
    if (SDL_GetCurrentDisplayMode(SDL_GetWindowDisplayIndex(win_), &dm) == 0) {
      o.screenWidth = dm.w;
      o.screenHeight = dm.h;
      o.screenHz = dm.refresh_rate;
    }
  }
  o.matchResolution = clientCfg_.Get("host_resolution", "keep") == "match";
  o.chroma444 = clientCfg_.GetBool("sharp_text", false);
  o.tenBit = clientCfg_.GetBool("ten_bit", false) && !o.chroma444;
  o.clipboard = clientCfg_.GetBool("clipboard_sync", true);
  {
    // "codec" replaced the old on/off "hevc" setting.
    const std::string codec = Pref(hostOnly, "codec", clientCfg_.GetBool("hevc", true) ? "hevc" : "h264");
    o.av1 = codec == "av1";
    o.hevc = codec != "h264";
  }
  o.hardwareDecode = clientCfg_.Get("decoder", "auto") != "software";
  o.audio = clientCfg_.Get("audio_codec", "opus") == "pcm" ? AudioCodec::PCM16 : AudioCodec::Opus;
  client_.Start(o, frameEvent_);
  lastOpts_ = o;
  reconnecting_ = false;
  linkUnstable_ = false;
  SecureZeroMemory(password_, sizeof(password_));
  connectedHost_ = h;
  linkPath_.clear();
  pathCheckUs_ = 0;
  macSaved_ = knownSaved_ = false;
  if (clientCfg_.GetBool("microphone", false)) StartMic();
  streaming_ = true;
  overlay_ = false;
  grabApplied_ = false;
  streamStartUs_ = NowUs();
  immersive_ = clientCfg_.GetBool("immersive", false);
  relativeMouse_ = false;
  lastCursorVisible_ = pendingCursorVisible_ = -1;
  padWarnShown_ = false;
  tenBitNoteShown_ = false;
  fpsNoteShown_ = false;
  hud_ = clientCfg_.GetBool("show_stats", false);
  Toast("Ctrl+Shift+M menu  |  Ctrl+Shift+S stats  |  Ctrl+Shift+I immersive", 4000);
  for (auto& p : pads_) p.dirty = p.c != nullptr;  // announce connected controllers
  if (immersive_ || clientCfg_.GetBool("fullscreen", false)) SetFullscreen(true);
}

void App::Disconnect() {
  input_.push_back({(uint8_t)InputKind::ReleaseAll, 0, 0, 0, 0});
  FlushInput();
  StopMic();  // before the session goes away: the microphone thread sends through it
  client_.Stop();
  if (!lastOpts_.password.empty()) SecureZeroMemory(lastOpts_.password.data(), lastOpts_.password.size());
  lastOpts_ = ClientOptions{};
  reconnecting_ = false;
  linkUnstable_ = false;
  SDL_SetCursor(SDL_GetDefaultCursor());  // the host's shape or the hidden pointer must not outlive the session
  if (hostCursor_) SDL_FreeCursor(hostCursor_);
  hostCursor_ = appliedCursor_ = nullptr;
  ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
  SetGrab(false);
  SetFullscreen(false);  // back to the normal (maximized) window
  streaming_ = false;
  overlay_ = false;
  if (tex_) SDL_DestroyTexture(tex_);
  tex_ = nullptr;
  texW_ = texH_ = 0;
  if (client_.State() == ClientState::Failed) connectError_ = client_.Message();
}

void App::RefreshPeers() {
  if (peersLoading_ || demo_) return;
  peersLoading_ = true;
  peersFuture_ = std::async(std::launch::async, [] {
    std::string err;
    auto p = TailscalePeers(&err);
    // Ask every online PC whether LuniRemoteDesk is hosting there (phones never host).
    std::vector<std::string> ask;
    for (auto& pr : p)
      if (pr.online && !pr.self && pr.os != "android" && pr.os != "iOS") ask.push_back(pr.ip);
    const auto hosts = FindHosts(ask, kDefaultHostPort);
    for (auto& pr : p) pr.hosting = std::find(hosts.begin(), hosts.end(), pr.ip) != hosts.end();
    return std::make_pair(p, err);
  });
}

// ---------------------------------------------------------------- input

void App::SetGrab(bool on) {
  bool g = on && streaming_ && !overlay_;
  SDL_SetWindowMouseGrab(win_, g && (immersive_ || relativeMouse_) ? SDL_TRUE : SDL_FALSE);
  SDL_SetWindowKeyboardGrab(win_, g && immersive_ ? SDL_TRUE : SDL_FALSE);
  SDL_SetRelativeMouseMode(g && relativeMouse_ ? SDL_TRUE : SDL_FALSE);
  // Without this Windows turns Alt+F4 into "close window" before we can forward it.
  SDL_SetHint(SDL_HINT_WINDOWS_NO_CLOSE_ON_ALT_F4, g && immersive_ ? "1" : "0");
}

void App::SetImmersive(bool on) {
  immersive_ = on;
  // Immersive means fullscreen; leaving it goes back to a window unless the
  // "Start in Fullscreen" setting is on.
  SetFullscreen(on || clientCfg_.GetBool("fullscreen", false));
  SetGrab(true);
}

void App::SetOverlay(bool on) {
  overlay_ = on;
  if (on) {
    input_.push_back({(uint8_t)InputKind::ReleaseAll, 0, 0, 0, 0});
    FlushInput();
  }
  SetGrab(!on);
}

void App::SetFullscreen(bool on) {
  fullscreen_ = on;
  SDL_SetWindowFullscreen(win_, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

void App::HandleStreamInput(const SDL_Event& e) {
  switch (e.type) {
    case SDL_MOUSEMOTION:
      if (relativeMouse_) {
        relX_ += e.motion.xrel;
        relY_ += e.motion.yrel;
      } else if (videoRect_.w > 0 && videoRect_.h > 0) {
        int x = std::clamp(e.motion.x - videoRect_.x, 0, videoRect_.w - 1);
        int y = std::clamp(e.motion.y - videoRect_.y, 0, videoRect_.h - 1);
        absEvent_ = {(uint8_t)InputKind::MouseAbs, 0, 0, (int32_t)((int64_t)x * 65535 / std::max(1, videoRect_.w - 1)),
                     (int32_t)((int64_t)y * 65535 / std::max(1, videoRect_.h - 1))};
        absPending_ = true;
      }
      break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
      FlushInput();  // keep move-then-click ordering
      uint8_t b = e.button.button == SDL_BUTTON_LEFT     ? 1
                  : e.button.button == SDL_BUTTON_MIDDLE ? 2
                  : e.button.button == SDL_BUTTON_RIGHT  ? 3
                  : e.button.button == SDL_BUTTON_X1     ? 4
                                                         : 5;
      input_.push_back({(uint8_t)InputKind::MouseButton, b, 0, e.type == SDL_MOUSEBUTTONDOWN ? 1 : 0, 0});
      break;
    }
    case SDL_MOUSEWHEEL: {
      int wy = (int)(e.wheel.preciseY * 120), wx = (int)(e.wheel.preciseX * 120);
      if (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
        wy = -wy;
        wx = -wx;
      }
      input_.push_back({(uint8_t)InputKind::MouseWheel, 0, 0, wx, wy});
      break;
    }
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
      uint16_t scan;
      bool ext;
      if (!SdlToWinScancode(e.key.keysym.scancode, scan, ext)) break;
      FlushInput();
      input_.push_back({(uint8_t)InputKind::Key, (uint8_t)ext, scan, e.type == SDL_KEYDOWN ? 1 : 0, 0});
      break;
    }
  }
}

void App::FlushInput() {
  if (streaming_ && !overlay_ && client_.State() == ClientState::Streaming) {
    uint64_t now = NowUs();
    bool refresh = now - lastPadRefreshUs_ > 200'000ull;  // resend state in case a packet was lost
    if (refresh) lastPadRefreshUs_ = now;
    QueuePads(refresh);
  }
  if (absPending_) {
    input_.insert(input_.begin(), absEvent_);
    absPending_ = false;
  }
  if (relX_ || relY_) {
    input_.insert(input_.begin(), {(uint8_t)InputKind::MouseRel, 0, 0, relX_, relY_});
    relX_ = relY_ = 0;
  }
  if (!input_.empty()) client_.SendInput(input_);
  input_.clear();
}

void App::HandleEvent(const SDL_Event& e) {
  if (e.type == SDL_QUIT) {
    quit_ = true;
    return;
  }
  // The X button: keep running in the notification area (if enabled), otherwise quit.
  if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE) {
    if (clientCfg_.GetBool("tray", true)) {
      if (streaming_) Disconnect();
      HideToTray();
    } else {
      quit_ = true;
    }
    return;
  }
  // Minimizing is an ordinary minimize to the taskbar, unless the user asked for it to hide the window too.
  if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_MINIMIZED && !streaming_ &&
      clientCfg_.GetBool("tray", true) && clientCfg_.GetBool("tray_on_minimize", false)) {
    HideToTray();
    return;
  }
  if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST && streaming_) {
    input_.push_back({(uint8_t)InputKind::ReleaseAll, 0, 0, 0, 0});
    FlushInput();
  }
  if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED && streaming_) SetGrab(true);
  if (e.type == SDL_WINDOWEVENT) needRedraw_ = true;
  if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F11 && !streaming_) {
    SetFullscreen(!fullscreen_);
    return;
  }
  if (e.type == SDL_DROPFILE) {
    if (!streaming_) {
      InspectUpdateFile(Widen(e.drop.file));
      page_ = Page::Updates;
    } else if (client_.QueueFile(Widen(e.drop.file))) {
      Toast("Sending to the host's Downloads folder...", 2500);
    } else {
      Toast("This host doesn't accept files (Hosting > Privacy > File transfer).", 5000);
    }
    SDL_free(e.drop.file);
    return;
  }

  switch (e.type) {
    case SDL_CONTROLLERDEVICEADDED: OpenPad(e.cdevice.which); return;
    case SDL_CONTROLLERDEVICEREMOVED: ClosePad(e.cdevice.which); return;
    case SDL_CONTROLLERAXISMOTION:
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: HandlePadEvent(e); return;
  }

  bool streamingActive = streaming_ && client_.State() == ClientState::Streaming;
  if (streamingActive && e.type == SDL_KEYDOWN) {
    const SDL_Keymod m = (SDL_Keymod)e.key.keysym.mod;
    // Ctrl+Alt+End is the usual stand-in for Ctrl+Alt+Del in remote desktop programs: the real
    // Ctrl+Alt+Del always goes to the PC you are sitting at and never reaches an app.
    if ((m & KMOD_CTRL) && (m & KMOD_ALT) && e.key.keysym.sym == SDLK_END) {
      client_.SendCtrlAltDel();
      Log("Ctrl+Alt+Del sent to the host (Ctrl+Alt+End)");
      if (clientCfg_.GetBool("shortcut_notices", true)) Toast("Ctrl+Alt+Del sent to the host", 2200);
      return;
    }
    if ((m & KMOD_CTRL) && (m & KMOD_SHIFT)) {
      // A short on-screen line saying what the shortcut just did (Client > Input & Gaming > Shortcut messages).
      auto say = [&](const std::string& text) {
        if (clientCfg_.GetBool("shortcut_notices", true)) Toast(text, 2200);
      };
      switch (e.key.keysym.sym) {
        case SDLK_m: SetOverlay(!overlay_); return;
        case SDLK_q: Disconnect(); return;
        case SDLK_p:  // picture of the remote screen
          shotPending_ = true;
          Log("screenshot requested (shortcut)");
          return;
        case SDLK_v: ToggleRecording(); return;              // video of the session
        case SDLK_DELETE:  // Ctrl+Shift+Del -> Ctrl+Alt+Del on the host
          client_.SendCtrlAltDel();
          Log("Ctrl+Alt+Del sent to the host (shortcut)");
          say("Ctrl+Alt+Del sent to the host");
          return;
        case SDLK_d:  // next monitor of the host
          if (client_.HostDisplays() > 1) {
            const int next = (client_.HostDisplay() + 1) % client_.HostDisplays();
            client_.SelectDisplay(next);
            Toast("Host monitor " + std::to_string(next + 1) + " of " + std::to_string(client_.HostDisplays()), 2000);
          }
          return;
        case SDLK_f:
          SetFullscreen(!fullscreen_);
          say(fullscreen_ ? "Fullscreen on" : "Fullscreen off");
          return;
        case SDLK_i:
          SetImmersive(!immersive_);
          say(immersive_ ? "Immersive mode on  (Ctrl+Shift+I to leave)" : "Immersive mode off");
          return;
        case SDLK_r:
          relativeMouse_ = !relativeMouse_;
          SetGrab(true);
          say(relativeMouse_ ? "Game mouse on" : "Game mouse off");
          return;
        case SDLK_s:
          hud_ = !hud_;
          clientCfg_.SetBool("show_stats", hud_);
          clientCfg_.Save();
          say(hud_ ? "Performance overlay on" : "Performance overlay off");
          return;
        default: break;
      }
    }
  }
  if (!streamingActive || overlay_) {
    ImGui_ImplSDL2_ProcessEvent(&e);
    return;
  }
  // Session toolbar: touching the top edge (middle part) reveals it, and
  // while the pointer is on it, mouse input goes to the toolbar, not the host.
  if (!relativeMouse_ && clientCfg_.GetBool("session_bar", true)) {
    const bool mouse = e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP ||
                       e.type == SDL_MOUSEWHEEL;
    if (e.type == SDL_MOUSEMOTION) {
      ImGui_ImplSDL2_ProcessEvent(&e);  // lets the toolbar see where the pointer is
      const float w = ImGui::GetIO().DisplaySize.x;
      if (e.motion.y <= (int)ui::S(4) && std::abs((float)e.motion.x - w / 2) < ui::S(190)) {
        barUntilUs_ = NowUs() + 1'500'000ull;
        needRedraw_ = true;
      }
    }
    if (barHot_ && mouse) {
      if (e.type != SDL_MOUSEMOTION) ImGui_ImplSDL2_ProcessEvent(&e);
      needRedraw_ = true;
      return;
    }
  } else {
    barHot_ = false;
  }
  HandleStreamInput(e);
}

// ---------------------------------------------------------------- video

void App::UpdateTexture(AVFrame* f) {
  uint32_t fmt = f->format == AV_PIX_FMT_NV12 ? SDL_PIXELFORMAT_NV12
                 : (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) ? SDL_PIXELFORMAT_IYUV
                 : f->format == AV_PIX_FMT_BGRA ? SDL_PIXELFORMAT_ARGB8888  // 4:4:4 streams, converted by the decoder
                                                : 0;
  if (!fmt) return;
  SDL_YUV_CONVERSION_MODE yuv = f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M
                                    ? SDL_YUV_CONVERSION_BT601
                                    : SDL_YUV_CONVERSION_BT709;
  if (!tex_ || texW_ != f->width || texH_ != f->height || texFmt_ != fmt || texYuv_ != yuv) {
    if (tex_) SDL_DestroyTexture(tex_);
    SDL_SetYUVConversionMode(yuv);
    tex_ = SDL_CreateTexture(ren_, fmt, SDL_TEXTUREACCESS_STREAMING, f->width, f->height);
    texW_ = f->width;
    texH_ = f->height;
    texFmt_ = fmt;
    texYuv_ = yuv;
    SDL_SetTextureScaleMode(tex_, SDL_ScaleModeBest);
  }
  if (!tex_) return;
  if (fmt == SDL_PIXELFORMAT_ARGB8888)
    SDL_UpdateTexture(tex_, nullptr, f->data[0], f->linesize[0]);
  else if (fmt == SDL_PIXELFORMAT_NV12)
    SDL_UpdateNVTexture(tex_, nullptr, f->data[0], f->linesize[0], f->data[1], f->linesize[1]);
  else
    SDL_UpdateYUVTexture(tex_, nullptr, f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2],
                         f->linesize[2]);
}

// ---------------------------------------------------------------- UI pages

void App::InspectUpdateFile(const std::wstring& path) {
  update_ = InspectUpdate(path);
  updateMsg_ = update_.valid ? "" : update_.error;
}

void App::CheckUpdateFolder() {
  if (folderChecking_) return;
  folderChecking_ = true;
  std::string folder = clientCfg_.Get("update_folder");
  folderCheck_ = std::async(std::launch::async, [folder] { return FindUpdateInFolder(folder); });
}

std::string App::UpdateRepo() {
  std::string r = clientCfg_.Get("update_repo");
  if (r.empty()) r = LRD_GITHUB_REPO;
  // Accept a pasted address too.
  const std::string web = "github.com/";
  size_t p = r.find(web);
  if (p != std::string::npos) r = r.substr(p + web.size());
  while (!r.empty() && (r.back() == '/' || r.back() == ' ')) r.pop_back();
  return r;
}

void App::CheckOnline() {
  if (onlineChecking_ || onlineDownloading_) return;
  const std::string repo = UpdateRepo();
  if (repo.empty()) {
    onlineMsg_ = "Enter the GitHub repository first.";
    return;
  }
  onlineChecking_ = true;
  onlineMsg_.clear();
  onlineCheck_ = std::async(std::launch::async, [repo] { return CheckGitHubRelease(repo); });
}

void App::DownloadOnline() {
  if (onlineDownloading_ || online_.url.empty()) return;
  onlineDownloading_ = true;
  onlineMsg_ = "Downloading version " + online_.version + "...";
  const std::string url = online_.url;
  onlineDownload_ = std::async(std::launch::async, [url] { return DownloadUpdate(url); });
}

void App::InstallUpdate(bool rollback) {
  // Stop everything first so the new copy can take over hosting cleanly.
  if (streaming_) Disconnect();
  StopHosting();
  ReleaseHostRole();

  std::string err;
  ApplyResult r = rollback ? Rollback(err) : ApplyUpdate(update_.exePath, err);
  if (r == ApplyResult::Ok) {
    FinishUpdateAndRelaunch(L"--updated");
    quit_ = true;
    return;
  }
  if (r == ApplyResult::NeedsElevation) {
    std::wstring args = rollback ? L"--rollback" : L"--apply-update \"" + update_.exePath + L"\"";
    if (RunElevated(args.c_str())) {
      quit_ = true;
      return;
    }
    err = "Administrator permission is needed to update this install folder.";
  }
  updateMsg_ = err;
  // Update failed: resume hosting in this copy.
  ReloadHostConfig();
  if (!serviceInstalled_) {
    if (AcquireHostRole() && hostCfg_.GetBool("hosting_enabled", true)) StartHosting();
  }
}

// ---------------------------------------------------------------- reconnect

// Starts the same connection again, keeping the window, fullscreen and the last picture as they are.
void App::Reconnect() {
  input_.clear();
  StopMic();
  client_.Stop();
  client_.Start(lastOpts_, frameEvent_);
  if (clientCfg_.GetBool("microphone", false)) StartMic();
  grabApplied_ = false;
  macSaved_ = true;  // same host as before
  lastCursorVisible_ = pendingCursorVisible_ = -1;
  relativeMouse_ = false;
  SetGrab(false);
  for (auto& p : pads_) p.dirty = p.c != nullptr;
  ++reconnectTries_;
  reconnectRetryUs_ = 0;
  linkUnstable_ = false;
}

// ---------------------------------------------------------------- notification area

void App::HideToTray() {
  if (hidden_ || !tray_.Create()) {
    if (!hidden_) SDL_MinimizeWindow(win_);  // no tray available: stay on the taskbar
    return;
  }
  SDL_HideWindow(win_);  // also removes the taskbar button
  hidden_ = true;
  if (!trayHintShown_ && !clientCfg_.GetBool("tray_hint_shown", false)) {
    trayHintShown_ = true;
    clientCfg_.SetBool("tray_hint_shown", true);
    clientCfg_.Save();
    tray_.Notify(L"LuniRemoteDesk is still running",
                 L"Find it next to the clock, under the hidden icons arrow. Right-click the icon to quit.");
  }
}

void App::ShowFromTray() {
  SDL_ShowWindow(win_);
  SDL_RestoreWindow(win_);
  if (clientCfg_.GetBool("app_maximized", true) && !fullscreen_) SDL_MaximizeWindow(win_);
  SDL_RaiseWindow(win_);
  hidden_ = false;
  needRedraw_ = true;
}

void App::UpdateTray() {
  switch (tray_.Take()) {
    case TrayIcon::Action::Open: ShowFromTray(); break;
    case TrayIcon::Action::Quit: quit_ = true; break;
    default: break;
  }
  const uint64_t now = NowUs();
  if (now - trayTipUs_ < 1'000'000ull) return;
  trayTipUs_ = now;
  const bool guest = host_.GuestConnected();
  std::wstring tip = L"LuniRemoteDesk " LRD_VERSION_STRING L"\n";
  if (streaming_) tip += L"Connected to " + Widen(connectedHost_);
  else if (guest) tip += L"A guest is connected to this PC";
  else if (host_.Running()) tip += L"Hosting: ready for connections";
  else if (startupService_) tip += L"Hosting in the background (service)";
  else tip += L"Not hosting";
  tray_.SetTip(tip);
  if (guest && !lastGuest_ && hidden_)
    tray_.Notify(L"Someone connected to this PC", Widen(host_.Status().guestName) + L" is now controlling this PC.");
  lastGuest_ = guest;
}

// ---------------------------------------------------------------- side channel

void App::StartMic() {
  mic_.Start(clientCfg_.Get("microphone_device"), [this](const uint8_t* d, size_t n) { client_.SendMic(d, n); });
}

void App::StopMic() { mic_.Stop(); }

void App::ToggleMic() {
  if (!mic_.Active()) {
    StartMic();
    mic_.SetMuted(false);
  } else {
    mic_.SetMuted(!mic_.Muted());
  }
}

// The host's cursor shape replaces ours while the mouse is over the stream.
void App::ApplyCursor() {
  const bool active = streaming_ && !overlay_ && !barHot_ && client_.State() == ClientState::Streaming;
  SDL_Cursor* want = active ? hostCursor_ : nullptr;
  // The game hid the Windows cursor and draws its own in the picture: hide
  // ours as well, or there would be two pointers.
  if (active && !relativeMouse_ && client_.CursorHidden()) {
    if (!blankCursor_) {
      static const Uint8 zero[4] = {0, 0, 0, 0};
      blankCursor_ = SDL_CreateCursor(zero, zero, 8, 1, 0, 0);  // 8x1, fully transparent
    }
    if (blankCursor_) want = blankCursor_;
  }
  if (want == appliedCursor_) return;
  appliedCursor_ = want;
  ImGuiIO& io = ImGui::GetIO();
  if (want) io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // or ImGui would put the arrow back
  else io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
  SDL_SetCursor(want ? want : SDL_GetDefaultCursor());
}

void App::UpdateSideChannel() {
  CursorUpdate cu;
  if (client_.TakeCursor(cu) && cu.width > 0 && cu.height > 0) {
    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormatFrom(cu.bgra.data(), cu.width, cu.height, 32, cu.width * 4,
                                                           SDL_PIXELFORMAT_ARGB8888);
    if (surf) {
      SDL_Cursor* c = SDL_CreateColorCursor(surf, std::min(cu.hotX, cu.width - 1), std::min(cu.hotY, cu.height - 1));
      SDL_FreeSurface(surf);
      if (c) {
        SDL_Cursor* old = hostCursor_;
        hostCursor_ = c;
        appliedCursor_ = nullptr;  // force ApplyCursor to switch to the new one
        ApplyCursor();
        if (old) SDL_FreeCursor(old);
      }
    }
  }
  ApplyCursor();

  // Is the connection direct, or going through a Tailscale relay?
  {
    const uint64_t tnow = NowUs();
    if (pathJob_.valid() && pathJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      const std::string was = linkPath_;
      linkPath_ = pathJob_.get();
      if (linkPath_ == "relay" && was != "relay")
        Toast("This connection goes through a Tailscale relay: expect more delay and packet loss. See the menu (Ctrl+Shift+M).", 7000);
    }
    if (!pathJob_.valid() && tnow - pathCheckUs_ > (pathCheckUs_ ? 30'000'000ull : 0ull) && tnow - streamStartUs_ > 3'000'000ull) {
      pathCheckUs_ = tnow;
      const std::string host = connectedHost_;
      pathJob_ = std::async(std::launch::async, [host] { return TailscalePathTo(host); });
    }
  }

  bool ok;
  std::string text;
  while (client_.TakeFileEvent(ok, text))
    Toast(ok ? "Saved on the host: " + text : "File not sent. " + text, 6000);
  FileProgress fp = client_.Progress();
  if (fp.active && fp.total) {
    char b[320];
    snprintf(b, sizeof(b), "Sending %s   %d%%%s", fp.name.c_str(), (int)(fp.sent * 100 / fp.total),
             fp.queued ? ("   +" + std::to_string(fp.queued) + " more").c_str() : "");
    Toast(b, 800);
  }

  // Remember that this device runs LuniRemoteDesk, so it stays in the list while it is off.
  if (!knownSaved_ && !client_.HostMacs().empty()) {
    knownSaved_ = true;
    MarkKnown(connectedHost_.substr(0, connectedHost_.rfind(':')));  // without a ":port"
    clientCfg_.Set(DevKey("last_", connectedHost_.substr(0, connectedHost_.rfind(':'))), std::to_string((long long)time(nullptr)));
    clientCfg_.Save();
  }
  // Remember the host's network card addresses so it can be woken later.
  if (!macSaved_) {
    std::string macs = client_.HostMacs();
    if (!macs.empty()) {
      macSaved_ = true;
      std::string key = "mac_";
      for (char c : connectedHost_) key.push_back(isalnum((unsigned char)c) ? c : '_');
      if (clientCfg_.Get(key) != macs) {
        clientCfg_.Set(key, macs);
        clientCfg_.Save();
      }
    }
  }
}

void App::PickAndSendFile() {
  std::vector<wchar_t> buf(32768, 0);
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  SDL_SysWMinfo wm;
  SDL_VERSION(&wm.version);
  if (SDL_GetWindowWMInfo(win_, &wm)) ofn.hwndOwner = wm.info.win.window;
  ofn.lpstrFile = buf.data();
  ofn.nMaxFile = (DWORD)buf.size();
  ofn.lpstrTitle = L"Send files to the host";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_NOCHANGEDIR;
  if (!GetOpenFileNameW(&ofn)) return;
  // One file: full path. Several: folder, then each name, double-null at the end.
  std::wstring first = buf.data();
  const wchar_t* next = buf.data() + first.size() + 1;
  int sent = 0;
  if (!*next) {
    sent += client_.QueueFile(first);
  } else {
    for (; *next; next += wcslen(next) + 1) sent += client_.QueueFile(first + L"\\" + next);
  }
  Toast(sent ? "Sending to the host's Downloads folder..." : "This host doesn't accept files.", 3000);
}

static std::string KnownKey(const std::string& id) {
  std::string key = "known_";
  for (char c : id) key.push_back(isalnum((unsigned char)c) ? c : '_');
  return key;
}

std::string App::DevKey(const char* prefix, const std::string& id) {
  std::string key = prefix;
  for (char c : id) key.push_back(isalnum((unsigned char)c) ? c : '_');
  return key;
}

// A stream setting for one host: that PC's own value if one was chosen, otherwise the general one.
std::string App::Pref(const std::string& host, const char* key, const std::string& def) {
  const std::string own = clientCfg_.Get(DevKey("p_", host) + "_" + key);
  return own.empty() ? clientCfg_.Get(key, def) : own;
}

// The user's real Pictures or Videos folder. On many PCs these are moved into OneDrive, so the
// plain "C:\\Users\\name\\Pictures" is not the folder that File Explorer shows.
static std::wstring MediaFolder(REFKNOWNFOLDERID id, const wchar_t* fallbackName) {
  std::wstring base;
  PWSTR p = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p) base = p;
  CoTaskMemFree(p);
  if (base.empty()) {
    wchar_t prof[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
    base = std::wstring(prof) + L"\\" + fallbackName;
    CreateDirectoryW(base.c_str(), nullptr);
  }
  const std::wstring dir = base + L"\\LuniRemoteDesk";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

// Starts or stops recording the session into Videos > LuniRemoteDesk.
void App::ToggleRecording() {
  if (client_.Recording()) {
    const double secs = client_.RecordingSeconds();
    client_.StopRecording();
    char b[160];
    snprintf(b, sizeof(b), "Recording saved (%d:%02d) in ", (int)secs / 60, (int)secs % 60);
    Toast(b + Narrow(MediaFolder(FOLDERID_Videos, L"Videos")), 5000);
    return;
  }
  const std::wstring dir = MediaFolder(FOLDERID_Videos, L"Videos");
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t name[96];
  swprintf(name, 96, L"\\Remote %04d-%02d-%02d %02d.%02d.%02d.mkv", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
  client_.StartRecording(Narrow(dir + name));
  Log("recording to %s", Narrow(dir + name).c_str());
  Toast("Recording into " + Narrow(dir) + ". Press Ctrl+Shift+V again to stop.", 4000);
}

void App::SaveRemoteScreenshot() {
  shotPending_ = false;
  if (videoRect_.w <= 0 || videoRect_.h <= 0) return;
  std::vector<uint8_t> px((size_t)videoRect_.w * videoRect_.h * 4), png;
  if (SDL_RenderReadPixels(ren_, &videoRect_, SDL_PIXELFORMAT_BGRA32, px.data(), videoRect_.w * 4) != 0 ||
      !EncodePng(px.data(), videoRect_.w, videoRect_.h, png)) {
    Log("screenshot: reading the picture failed (%s)", SDL_GetError());
    Toast("Could not take the screenshot.", 3000);
    return;
  }
  const std::wstring dir = MediaFolder(FOLDERID_Pictures, L"Pictures");
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t name[96];
  swprintf(name, 96, L"\\Remote %04d-%02d-%02d %02d.%02d.%02d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
  if (FILE* f = _wfopen((dir + name).c_str(), L"wb")) {
    fwrite(png.data(), 1, png.size(), f);
    fclose(f);
    Log("screenshot saved: %s", Narrow(dir + name).c_str());
    Toast("Screenshot saved in " + Narrow(dir), 4000);
  } else {
    Log("screenshot: could not write %s (error %lu)", Narrow(dir + name).c_str(), GetLastError());
    Toast("Could not save the screenshot in " + Narrow(dir), 5000);
  }
}

void App::MarkKnown(const std::string& id) {
  if (id.empty() || clientCfg_.Get(KnownKey(id)) == "1") return;
  clientCfg_.Set(KnownKey(id), "1");
  clientCfg_.Save();
}

bool App::KnownDevice(const TailscalePeer& peer) {
  return clientCfg_.Get(KnownKey(peer.ip)) == "1" || clientCfg_.Get(KnownKey(peer.name)) == "1" || !SavedMacs(peer).empty();
}

std::string App::SavedMacs(const TailscalePeer& peer) {
  for (const std::string& id : {peer.ip, peer.name}) {
    std::string key = "mac_";
    for (char c : id) key.push_back(isalnum((unsigned char)c) ? c : '_');
    std::string v = clientCfg_.Get(key);
    if (!v.empty()) return v;
  }
  return {};
}

void App::WakePeer(const std::string& name, const std::string& macs) {
  if (wakeJob_.valid()) return;
  std::vector<std::string> relays;
  for (auto& p : peers_)
    if (p.online && !p.self) relays.push_back(p.ip);
  wakeName_ = name;
  wakeMsg_ = "Waking " + name + "...";
  wakeMsgOk_ = true;
  const int port = kDefaultHostPort;
  wakeJob_ = std::async(std::launch::async,
                        [relays, macs, port] { return WakeThroughPeers(relays, MacsFromString(macs), port); });
}

void App::RefreshAudioLists() {
  const uint64_t now = NowUs();
  if (audioListUs_ && now - audioListUs_ < 5'000'000ull) return;
  audioListUs_ = now;
  micList_ = ListMicrophones();
  playbackList_ = ListPlaybackDevices();
  cableName_ = FindVirtualCable();
}

void App::Toast(const std::string& text, uint64_t ms) {
  toast_ = text;
  toastUntilUs_ = NowUs() + ms * 1000;
}

void App::OpenPad(int deviceIndex) {
  if (!SDL_IsGameController(deviceIndex)) return;
  SDL_GameController* c = SDL_GameControllerOpen(deviceIndex);
  if (!c) return;
  SDL_JoystickID id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c));
  for (auto& p : pads_)
    if (p.c && p.id == id) {
      SDL_GameControllerClose(c);
      return;
    }
  for (int i = 0; i < 4; ++i) {
    if (pads_[i].c) continue;
    pads_[i] = Pad{};
    pads_[i].c = c;
    pads_[i].id = id;
    pads_[i].dirty = true;
    const char* n = SDL_GameControllerName(c);
    pads_[i].name = n ? n : "Controller";
    Log("client: controller %d connected (%s)", i + 1, pads_[i].name.c_str());
    if (streaming_) Toast("Controller " + std::to_string(i + 1) + " connected: " + pads_[i].name);
    return;
  }
  SDL_GameControllerClose(c);  // more than 4
}

void App::ClosePad(SDL_JoystickID id) {
  for (int i = 0; i < 4; ++i) {
    if (!pads_[i].c || pads_[i].id != id) continue;
    SDL_GameControllerClose(pads_[i].c);
    pads_[i] = Pad{};
    input_.push_back({(uint8_t)InputKind::GamepadRemove, (uint8_t)i, 0, 0, 0});
    Log("client: controller %d disconnected", i + 1);
    if (streaming_) Toast("Controller " + std::to_string(i + 1) + " disconnected");
  }
}

void App::HandlePadEvent(const SDL_Event& e) {
  SDL_JoystickID id = e.type == SDL_CONTROLLERAXISMOTION ? e.caxis.which : e.cbutton.which;
  Pad* p = nullptr;
  for (auto& x : pads_)
    if (x.c && x.id == id) p = &x;
  if (!p) return;
  auto inv = [](int v) { return (int16_t)(v <= -32768 ? 32767 : -v); };  // SDL Y is down, XInput Y is up
  if (e.type == SDL_CONTROLLERAXISMOTION) {
    int v = e.caxis.value;
    switch (e.caxis.axis) {
      case SDL_CONTROLLER_AXIS_LEFTX: p->lx = (int16_t)v; break;
      case SDL_CONTROLLER_AXIS_LEFTY: p->ly = inv(v); break;
      case SDL_CONTROLLER_AXIS_RIGHTX: p->rx = (int16_t)v; break;
      case SDL_CONTROLLER_AXIS_RIGHTY: p->ry = inv(v); break;
      case SDL_CONTROLLER_AXIS_TRIGGERLEFT: p->lt = (uint8_t)(std::max(0, v) * 255 / 32767); break;
      case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: p->rt = (uint8_t)(std::max(0, v) * 255 / 32767); break;
    }
  } else {
    static const uint16_t bits[] = {
        0x1000 /*A*/,         0x2000 /*B*/,         0x4000 /*X*/,         0x8000 /*Y*/,
        0x0020 /*BACK*/,      0x0400 /*GUIDE*/,     0x0010 /*START*/,     0x0040 /*LSTICK*/,
        0x0080 /*RSTICK*/,    0x0100 /*LSHOULDER*/, 0x0200 /*RSHOULDER*/, 0x0001 /*DPAD_UP*/,
        0x0002 /*DPAD_DOWN*/, 0x0004 /*DPAD_LEFT*/, 0x0008 /*DPAD_RIGHT*/};
    int b = e.cbutton.button;
    if (b < 0 || b >= (int)(sizeof(bits) / sizeof(bits[0]))) return;
    if (e.type == SDL_CONTROLLERBUTTONDOWN) p->buttons |= bits[b];
    else p->buttons &= (uint16_t)~bits[b];
  }
  p->dirty = true;
}

void App::QueuePads(bool all) {
  for (int i = 0; i < 4; ++i) {
    Pad& p = pads_[i];
    if (!p.c || !(p.dirty || all)) continue;
    p.dirty = false;
    input_.push_back({(uint8_t)InputKind::Gamepad, (uint8_t)i, p.buttons,
                      (int32_t)((uint16_t)p.lx | ((uint32_t)(uint16_t)p.ly << 16)),
                      (int32_t)((uint16_t)p.rx | ((uint32_t)(uint16_t)p.ry << 16))});
    input_.push_back({(uint8_t)InputKind::GamepadTriggers, (uint8_t)i, (uint16_t)(p.lt | (p.rt << 8)), 0, 0});
  }
}

void App::UpdateGameHelpers() {
  // Rumble from the host's virtual controllers.
  for (int i = 0; i < 4; ++i) {
    uint8_t large, small;
    if (client_.TakeRumble(i, large, small) && pads_[i].c)
      SDL_GameControllerRumble(pads_[i].c, (Uint16)(large * 257), (Uint16)(small * 257),
                               (large || small) ? 10000 : 0);
  }
  // Switch to raw mouse movement while a game hides the cursor.
  // The state must hold for a moment first, so a cursor that only blinks
  // away (menus, loading screens) doesn't flip the mode back and forth.
  // "auto": whenever the game hides the cursor. "pinned": only when it also
  // holds the cursor in place (experimental). "off": never.
  std::string gm = clientCfg_.Get("game_mouse");
  if (gm.empty()) gm = clientCfg_.GetBool("auto_relative_mouse", true) ? "auto" : "off";
  int cv = client_.CursorVisible();
  if (cv != -1 && gm != "pinned") cv = client_.CursorHidden() ? 0 : 1;
  if (cv != -1 && cv != pendingCursorVisible_) {
    pendingCursorVisible_ = cv;
    pendingCursorUs_ = NowUs();
  }
  // Into game mouse quickly (the host already protects the camera meanwhile);
  // back to the normal pointer only once the cursor has stayed visible a moment.
  const uint64_t settle = pendingCursorVisible_ == 0 ? 40'000ull : 150'000ull;
  if (pendingCursorVisible_ != -1 && pendingCursorVisible_ != lastCursorVisible_ &&
      NowUs() - pendingCursorUs_ > settle) {
    lastCursorVisible_ = pendingCursorVisible_;
    bool rel = lastCursorVisible_ == 0;
    if (gm != "off" && rel != relativeMouse_) {
      relativeMouse_ = rel;
      if (!overlay_) SetGrab(true);
      // Coming back: put our pointer where the host's cursor is, so nothing jumps.
      int nx, ny;
      if (!rel && !overlay_ && client_.CursorPos(nx, ny) && videoRect_.w > 1 && videoRect_.h > 1) {
        SDL_WarpMouseInWindow(win_, videoRect_.x + (int)((int64_t)nx * (videoRect_.w - 1) / 65535),
                              videoRect_.y + (int)((int64_t)ny * (videoRect_.h - 1) / 65535));
        absPending_ = false;
      }
      if (clientCfg_.GetBool("game_mouse_notice", false))
        Toast(rel ? "Game mouse on (the game hid the cursor). Ctrl+Shift+R to toggle." : "Game mouse off");
    }
  }
  if (client_.FpsLowered() && !fpsNoteShown_) {
    fpsNoteShown_ = true;
    Toast("Frame rate lowered to 60 for this session: this PC could not decode faster.", 7000);
  }
  if (client_.TenBitDropped() && !tenBitNoteShown_) {
    tenBitNoteShown_ = true;
    Toast("10-bit colour switched off for this session: this PC could not decode it fast enough.", 7000);
  }
  if (const int n = client_.AppLimitNotes(); n != appLimitSeen_) {
    appLimitSeen_ = n;
    Toast("The host only allows control inside certain apps. This window isn't one of them.", 4000);
  }
  if (client_.GamepadUnavailable() && !padWarnShown_) {
    padWarnShown_ = true;
    Toast("Controllers need the ViGEmBus driver on the host (Hosting > Video & Audio > Virtual controllers).", 7000);
  }
}

// ---------------------------------------------------------------- main loop

// ---------------------------------------------------------------- picture mode
void App::SetupDemo() {
  ts_ = TailscaleState{};
  ts_.cliFound = true;
  ts_.backend = "Running";
  ts_.hostName = "my-laptop";
  ts_.ip = "100.64.0.10";
  tsChecked_ = true;
  selfIp_ = ts_.ip;
  auto peer = [](const char* ip, const char* name, bool online, bool hosting) {
    TailscalePeer p;
    p.ip = ip;
    p.name = name;
    p.os = "windows";
    p.online = online;
    p.hosting = hosting;
    return p;
  };
  peers_ = {peer("100.64.0.11", "my-desktop", true, true), peer("100.64.0.12", "living-room-pc", true, true),
            peer("100.64.0.13", "office-pc", false, false)};
  clientCfg_.Set("known_100_64_0_13", "1");
  clientCfg_.Set("mac_100_64_0_13", "00:11:22:33:44:55");
  peersLoaded_ = true;
  peersLoading_ = false;
  peersRefreshedUs_ = NowUs() + 3'600'000'000ull;  // no automatic refresh
  firewallOk_ = true;
  page_ = Page::Computers;
}

bool App::DemoStep() {
  struct Shot { const char* name; Page page; int tab; };
  static const Shot shots[] = {
      {"computers", Page::Computers, 0},        {"connect-by-address", Page::Computers, 1},
      {"client-video", Page::ClientSettings, 0}, {"client-input", Page::ClientSettings, 1},
      {"hosting-security", Page::HostSettings, 1}, {"hosting-video", Page::HostSettings, 2},
      {"hosting-privacy", Page::HostSettings, 3}, {"updates-install", Page::Updates, 0},
      {"updates-where-to-look", Page::Updates, 1}, {"updates-this-pc", Page::Updates, 4},
      {"tutorial", Page::Tutorial, 0},
  };
  static int index = 0, frames = 0;
  const int count = (int)(sizeof(shots) / sizeof(shots[0]));
  if (index >= count) return true;
  const Shot& s = shots[index];
  page_ = s.page;
  compTab_ = clientTab_ = hostTab_ = updTab_ = s.tab;
  if (++frames < 6) return false;  // let the page lay itself out
  frames = 0;
  int w = 0, h = 0;
  SDL_GetRendererOutputSize(ren_, &w, &h);
  std::vector<uint8_t> px((size_t)w * h * 4), png;
  if (w > 0 && h > 0 && SDL_RenderReadPixels(ren_, nullptr, SDL_PIXELFORMAT_BGRA32, px.data(), w * 4) == 0 &&
      EncodePng(px.data(), w, h, png)) {
    const std::wstring file = Widen(shotDir_ + "\\" + s.name + ".png");
    if (FILE* f = _wfopen(file.c_str(), L"wb")) {
      fwrite(png.data(), 1, png.size(), f);
      fclose(f);
    }
  } else {
    Log("pictures: could not capture %s (%s)", s.name, SDL_GetError());
  }
  ++index;
  return index >= count;
}

int App::Run() {
  std::string dir = AppDataDir();
  if (demo_) {
    dir += "\\demo";
    CreateDirectoryW(Widen(AppDataDir()).c_str(), nullptr);
    CreateDirectoryW(Widen(dir).c_str(), nullptr);
    CreateDirectoryW(Widen(shotDir_).c_str(), nullptr);
    DeleteFileW(Widen(dir + "\\client.ini").c_str());
    DeleteFileW(Widen(dir + "\\host.ini").c_str());
    LogInit(dir + "\\demo.log");
    clientCfg_.Load(dir + "\\client.ini", kClientDefaults);
    clientCfg_.Set("app_maximized", "0");
    clientCfg_.Set("tray", "0");
    clientCfg_.Set("last_version", LRD_VERSION_STRING);
    clientCfg_.Set("update_check_startup", "0");
    hostCfg_.Load(dir + "\\host.ini", kHostDefaults);
    HostServer::SetPassword(hostCfg_, "example-password");
    if (!InitWindow()) return 1;
    SetupDemo();
    while (!quit_) {
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) quit_ = true;
      }
      ImGui_ImplSDLRenderer2_NewFrame();
      ImGui_ImplSDL2_NewFrame();
      ImGui::NewFrame();
      DrawUi();
      ImGui::Render();
      SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);
      SDL_RenderClear(ren_);
      ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), ren_);
      if (DemoStep()) quit_ = true;  // reads the finished frame back before it is shown
      SDL_RenderPresent(ren_);
      SDL_Delay(16);
    }
    Shutdown();
    return 0;
  }
  LogInit(dir + "\\luniremotedesk.log");
  clientCfg_.Load(dir + "\\client.ini", kClientDefaults);
  ReloadHostConfig();
  if (!InitWindow()) return 1;
  remember_ = clientCfg_.GetBool("remember_password", true);
  CopyStr(addr_, sizeof(addr_), clientCfg_.Get("last_host"));

  // Only one hosting instance per Windows session (UI or background task).
  // Right after an update the old copy may still be exiting: give it a moment.
  if (!serviceInstalled_) {
    for (int i = 0; i < (justUpdated_ ? 25 : 1) && !AcquireHostRole(); ++i) Sleep(200);
  }
  if (!HostOwnedElsewhere() && hostCfg_.GetBool("hosting_enabled", true)) StartHosting();
  firewallOk_ = FirewallRuleExists();
  if (!firewallOk_ && host_.Running()) {
    page_ = Page::HostSettings;  // surface the firewall warning right away
    displays_ = DxgiCapture::EnumerateDisplays();
  }
  RefreshPeers();
  RefreshTailscale();
  RefreshStartupState();
  // Sign-in tasks made before 0.9 open a window; re-create them once so they start in the notification area.
  if (startupTask_ && !clientCfg_.GetBool("signin_task_tray", false)) {
    std::string err;
    if (CreateSignInTask(&err)) {
      clientCfg_.SetBool("signin_task_tray", true);
      clientCfg_.Save();
    }
  }
  if (justUpdated_) page_ = Page::Updates;
  CheckVersionChange();  // first run -> Tutorial; after an update -> What's new
  if (clientCfg_.GetBool("update_check_startup", true) && !clientCfg_.Get("update_folder").empty())
    CheckUpdateFolder();
  if (clientCfg_.GetBool("update_check_startup", true) && !UpdateRepo().empty()) CheckOnline();

  // We decide what the X button does (hide to the notification area or quit).
  SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
  if (clientCfg_.GetBool("tray", true)) {
    tray_.Create();
    if (startHidden_) HideToTray();
  }

  uint64_t lastRender = 0;
  uint64_t lastTriggerCheck = 0;
  while (!quit_) {
    PollTailscale();
    UpdateTray();
    // A file named run-selftest.txt next to the exe starts the self-test (same as the button on the
    // Activity page). For running it without touching the window, for example from a script.
    if (NowUs() - lastTriggerCheck > 3'000'000ull) {
      lastTriggerCheck = NowUs();
      wchar_t exe[MAX_PATH];
      GetModuleFileNameW(nullptr, exe, MAX_PATH);
      std::wstring exeDir = exe;
      exeDir = exeDir.substr(0, exeDir.find_last_of(L'\\') + 1);
      // A file dropped next to the exe, or in the shared data folder (%ProgramData%\LuniRemoteDesk, which
      // also works when the app is installed in Program Files), starts a built-in job without touching
      // the window:  run-selftest.txt = the self-test,  run-screenshots.txt = pictures of every page.
      auto dropped = [&](const wchar_t* name) {
        bool found = false;
        for (const std::wstring& folder : {exeDir, Widen(ProgramDataDir()) + L"\\"}) {
          const std::wstring f = folder + name;
          if (GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES && DeleteFileW(f.c_str())) found = true;
        }
        return found;
      };
      auto launch = [&](const wchar_t* arg) {
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" " + arg;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
      };
      if (dropped(L"run-screenshots.txt") && launch(L"--screenshots")) Log("pictures started by run-screenshots.txt");
      // "Someone connected" notice: the host (which may be the background service) writes the session history.
      {
        std::string hist = hostCfg_.Path();
        hist = hist.substr(0, hist.find_last_of("\\/") + 1) + "sessions.log";
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        const long long size = GetFileAttributesExW(Widen(hist).c_str(), GetFileExInfoStandard, &fa) ? (long long)fa.nFileSizeLow : 0;
        if (historySize_ >= 0 && size > historySize_ && hostCfg_.GetBool("notify_connect", true)) {
          const std::vector<std::string> tail = ReadLogTail(hist);
          if (!tail.empty() && tail.back().find("| connected |") != std::string::npos) {
            std::string who = tail.back().substr(tail.back().find("| connected |") + 13);
            while (!who.empty() && who[0] == ' ') who.erase(0, 1);
            tray_.Notify(L"Someone connected to this PC", Widen(who));
          }
        }
        historySize_ = size;
      }
      if (dropped(L"run-selftest.txt") && !streaming_ && launch(L"--self-test")) {
        selfTestStartedUs_ = NowUs();
        Log("self-test started by run-selftest.txt");
      }
    }
    SDL_Event e;
    bool newFrame = false;
    int wait = streaming_ ? 4 : hidden_ ? 100 : 16;
    if (SDL_WaitEventTimeout(&e, wait)) {
      if (e.type == frameEvent_) newFrame = true; else HandleEvent(e);
      while (SDL_PollEvent(&e)) {
        if (e.type == frameEvent_) newFrame = true; else HandleEvent(e);
      }
    }
    if (streaming_) {
      FlushInput();
      ClientState st = client_.State();
      if (st == ClientState::Failed || st == ClientState::Ended) {
        const uint64_t tnow = NowUs();
        // Lost contact for 30 seconds: start the connection again by itself,
        // and keep trying for two minutes before giving up.
        if (st == ClientState::Failed && client_.Lost() && !reconnecting_) {
          reconnecting_ = true;
          reconnectTries_ = 0;
          reconnectUntilUs_ = tnow + (restartPending_ ? 480'000'000ull : 120'000'000ull);  // a restart takes longer
          Log("client: no contact with the host for 30 seconds, reconnecting");
          Reconnect();
          continue;
        }
        if (reconnecting_ && st == ClientState::Failed && !client_.Rejected() && tnow < reconnectUntilUs_) {
          if (!reconnectRetryUs_) reconnectRetryUs_ = tnow + 2'000'000ull;  // short pause between attempts
          if (tnow >= reconnectRetryUs_) Reconnect();
          needRedraw_ = true;
          continue;
        }
        std::string msg = client_.Message();
        const bool wasReconnecting = reconnecting_;
        const std::string hostName = connectedHost_;
        Disconnect();
        connectError_ = wasReconnecting && !msg.empty() ? "The connection to " + hostName + " was lost and could not be "
                                                           "restored. " + msg : msg;
        continue;
      }
      if (reconnecting_ && st == ClientState::Streaming) {
        reconnecting_ = false;
        Toast("Reconnected", 2500);
      }
      // Unstable: nothing from the host for a moment, or heavy packet loss for a few seconds.
      if (st == ClientState::Streaming) {
        const bool lossy = client_.Stats().lossPct >= 5.0;
        if (!lossy) unstableSinceUs_ = 0;
        else if (!unstableSinceUs_) unstableSinceUs_ = NowUs();
        linkUnstable_ = client_.SilenceMs() > 1000 || (lossy && NowUs() - unstableSinceUs_ > 1'500'000ull);
      } else {
        linkUnstable_ = false;
      }
      if (st == ClientState::Streaming && !grabApplied_ && !overlay_) {
        SetGrab(true);  // apply immersive/relative once the stream is up
        grabApplied_ = true;
        barUntilUs_ = NowUs() + 4'000'000ull;  // show the toolbar briefly so it can be discovered
      }
      if (st == ClientState::Streaming) {
        UpdateGameHelpers();
        UpdateSideChannel();
      }
      if (AVFrame* f = client_.TakeFrame()) {
        UpdateTexture(f);
        av_frame_free(&f);
        newFrame = true;
      }
    }

    if (hidden_ && !streaming_) continue;  // nothing to draw while in the notification area

    uint64_t now = NowUs();
    bool uiNeedsDraw = !streaming_ || overlay_ || linkUnstable_ || reconnecting_ || barHot_ ||
                       now < barUntilUs_ + 300'000ull ||
                       client_.State() == ClientState::Connecting ||
                       now < toastUntilUs_ + 500'000ull;
    if (!newFrame && !needRedraw_ && !(uiNeedsDraw && now - lastRender > 15'000ull)) continue;
    lastRender = now;
    needRedraw_ = false;

    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    DrawUi();
    ImGui::Render();

    SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);
    SDL_RenderClear(ren_);
    if (streaming_ && tex_) {
      int ow, oh;
      SDL_GetRendererOutputSize(ren_, &ow, &oh);
      double s = std::min((double)ow / texW_, (double)oh / texH_);
      videoRect_.w = (int)(texW_ * s);
      videoRect_.h = (int)(texH_ * s);
      videoRect_.x = (ow - videoRect_.w) / 2;
      videoRect_.y = (oh - videoRect_.h) / 2;
      SDL_RenderCopy(ren_, tex_, nullptr, &videoRect_);
      if (shotPending_) SaveRemoteScreenshot();  // before the menus are drawn over it
    }
    ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), ren_);
    SDL_RenderPresent(ren_);
  }
  Shutdown();
  return 0;
}

void App::Shutdown() {
  tray_.Destroy();
  if (streaming_) Disconnect();
  host_.Stop();
  ReleaseHostRole();
  if (hostStopEvent_) CloseHandle(hostStopEvent_);
  if (peersFuture_.valid()) peersFuture_.wait();
  if (wakeJob_.valid()) wakeJob_.wait();
  if (pathJob_.valid()) pathJob_.wait();
  if (folderCheck_.valid()) folderCheck_.wait();
  if (onlineCheck_.valid()) onlineCheck_.wait();
  if (onlineDownload_.valid()) onlineDownload_.wait();
  if (tsFuture_.valid()) tsFuture_.wait();
  tsLogin_.Cancel();
  ImGui_ImplSDLRenderer2_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ImGui::DestroyContext();
  if (tex_) SDL_DestroyTexture(tex_);
  if (ren_) SDL_DestroyRenderer(ren_);
  if (win_) SDL_DestroyWindow(win_);
  SDL_Quit();
}

}  // namespace td
