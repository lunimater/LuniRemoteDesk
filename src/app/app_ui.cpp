// All drawing for the LuniRemoteDesk window, built on the ui:: design system.
#include <windows.h>
#include <shellapi.h>

#include <imgui.h>

extern "C" {
#include <libavutil/frame.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../common/crypto.h"
#include "../common/firewall.h"
#include "../common/paths.h"
#include "../common/util.h"
#include "../host/service.h"
#include "../host/virtual_gamepads.h"
#include "../version.h"
#include "installer.h"
#include "../common/wol.h"
#include "selftest.h"
#include "../host/service.h"
#include "app.h"
#include "../common/upnp.h"
#include "../host/app_filter.h"
#include <commdlg.h>
#include "startup.h"
#include "../host/display_mode.h"
#include "../host/mic_player.h"
#include "ui/ui_kit.h"
#include "../third_party/qrcodegen/qrcodegen.hpp"
#include <chrono>
#include <cmath>

namespace td {

using ui::P;
using ui::S;

// ---------------------------------------------------------------- config-bound controls

namespace cfgui {
struct Opt {
  const char* value;
  const char* label;
};

void Combo(Config& cfg, const char* key, const std::vector<Opt>& opts, const char* def) {
  std::string cur = cfg.Get(key, def);
  const char* preview = cur.c_str();
  for (auto& o : opts)
    if (cur == o.value) preview = o.label;
  if (ImGui::BeginCombo("##c", preview)) {
    for (auto& o : opts)
      if (ImGui::Selectable(o.label, cur == o.value)) {
        cfg.Set(key, o.value);
        cfg.Save();
      }
    ImGui::EndCombo();
  }
}

void Toggle(Config& cfg, const char* key, bool def) {
  bool v = cfg.GetBool(key, def);
  if (ui::Toggle(key, &v)) {
    cfg.SetBool(key, v);
    cfg.Save();
  }
}

void IntField(Config& cfg, const char* key, int def, int lo, int hi) {
  int v = cfg.GetInt(key, def);
  if (ImGui::InputInt("##i", &v, 0, 0)) {
    cfg.SetInt(key, std::clamp(v, lo, hi));
    cfg.Save();
  }
}

void TextField(Config& cfg, const char* key, const char* hint) {
  char buf[256];
  CopyStr(buf, sizeof(buf), cfg.Get(key));
  if (ImGui::InputTextWithHint("##t", hint, buf, sizeof(buf))) {
    cfg.Set(key, buf);
    cfg.Save();
  }
}
}  // namespace cfgui

static void OpenUrl(const wchar_t* url) { ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL); }

static std::string PasswordKeyFor(const std::string& host) {
  std::string k = "pw_";
  for (char c : host) k.push_back(isalnum((unsigned char)c) ? c : '_');
  return k;
}

// ---------------------------------------------------------------- theme

void App::ApplyStyle(float scale) {
  scale_ = scale;
  light_ = clientCfg_.Get("theme", "dark") == "light";
  ui::ApplyTheme(light_, scale);
}

void App::SetTheme(bool light) {
  clientCfg_.Set("theme", light ? "light" : "dark");
  clientCfg_.Save();
  ApplyStyle(scale_);
}

// ---------------------------------------------------------------- sidebar

static const float kSidebarW = 248.f;

void App::DrawSidebar() {
  ImGuiIO& io = ImGui::GetIO();
  ImGui::PushStyleColor(ImGuiCol_ChildBg, P.sidebar);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(16), S(20)));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0);
  ImGui::BeginChild("sidebar", ImVec2(S(kSidebarW), io.DisplaySize.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(8), S(4)));
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 wp = ImGui::GetWindowPos();
  dl->AddRectFilled(ImVec2(wp.x + S(kSidebarW) - 1, wp.y), ImVec2(wp.x + S(kSidebarW), wp.y + io.DisplaySize.y),
                    ui::Col(P.border));

  // Brand
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float t = S(38);
  dl->AddRectFilled(p, ImVec2(p.x + t, p.y + t), ui::Col(P.accent), S(11));
  ImVec2 is = ui::fH2->CalcTextSizeA(ui::fH2->FontSize, FLT_MAX, 0, ICON_MONITOR_PLAY);
  dl->AddText(ui::fH2, ui::fH2->FontSize, ImVec2(p.x + (t - is.x) / 2, p.y + (t - ui::fH2->FontSize) / 2 - S(1)),
              IM_COL32_WHITE, ICON_MONITOR_PLAY);
  dl->AddText(ui::fMedium, ui::fMedium->FontSize, ImVec2(p.x + t + S(12), p.y + S(2)), ui::Col(P.text), "LuniRemoteDesk");
  dl->AddText(ui::fSmall, ui::fSmall->FontSize, ImVec2(p.x + t + S(12), p.y + S(21)), ui::Col(P.muted),
              "Version " LRD_VERSION_STRING);
  ImGui::Dummy(ImVec2(0, t + S(22)));

  auto nav = [&](const char* icon, const char* label, Page pg, bool dot = false) {
    if (ui::NavItem(icon, label, page_ == pg, dot)) {
      page_ = pg;
      if (pg == Page::HostSettings) {
        displays_ = DxgiCapture::EnumerateDisplays();
        firewallOk_ = FirewallRuleExists();
        vigemOk_ = VirtualGamepads::DriverInstalled();
        RefreshStartupState();
      }
    }
  };
  const bool tsProblem = tsChecked_ && ts_.backend != "Running";
  nav(ICON_MONITOR, "Computers", Page::Computers, tsProblem);
  nav(ICON_SERVER, "Hosting", Page::HostSettings);
  nav(ICON_SLIDERS_HORIZONTAL, "Client", Page::ClientSettings);
  nav(ICON_DOWNLOAD, "Updates", Page::Updates, (update_.valid && update_.compare > 0) || !online_.url.empty());
  nav(ICON_ACTIVITY, "Activity", Page::Log);
  nav(ICON_INFO, "Tutorial", Page::Tutorial);

  // Status block at the bottom
  const float blockH = S(92), buttonsH = S(44);
  ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, wp.y + io.DisplaySize.y - S(20) - buttonsH - blockH - S(8)));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, P.surface);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14), S(12)));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, S(12));
  ImGui::BeginChild("status", ImVec2(0, blockH), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollbar);
  ImGui::PushFont(ui::fSmall);
  auto line = [](const ImVec4& c, const std::string& text, bool muted = false) {
    ui::Dot(c);
    ImGui::SameLine(0, S(4));
    if (muted) ui::TextMuted("%s", text.c_str()); else ImGui::TextUnformatted(text.c_str());
  };
  if (!tsChecked_) line(P.muted, "Checking Tailscale...", true);
  else if (!ts_.cliFound) line(P.bad, "Tailscale not installed");
  else if (ts_.backend == "Running") line(P.good, "Tailscale connected");
  else line(P.bad, ts_.backend == "Stopped" ? "Tailscale turned off" : "Tailscale signed out");
  HostStatus hs = host_.Status();
  if (serviceInstalled_ && !demo_) line(ServiceRunning() ? P.good : P.bad, ServiceRunning() ? "Hosting (Windows service)" : "Host service stopped");
  else if (demo_) line(P.good, "Hosting on");
  else if (HostOwnedElsewhere()) line(P.warn, "Hosting in another copy");
  else if (hs.running) line(P.good, "Hosting on :" + std::to_string(hs.port));
  else line(P.muted, "Not hosting", true);
  if (hs.guestConnected) line(P.accent, "Guest: " + hs.guestName);
  else line(P.muted, "No guest connected", true);
  ImGui::PopFont();
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();

  ImGui::Dummy(ImVec2(0, S(4)));
  if (ui::IconButton(light_ ? ICON_MOON : ICON_SUN, light_ ? "Dark mode" : "Light mode", ui::Btn::Secondary))
    SetTheme(!light_);
  ImGui::SameLine();
  if (ui::IconButton(fullscreen_ ? ICON_MINIMIZE_2 : ICON_MAXIMIZE_2, fullscreen_ ? "Leave fullscreen (F11)" : "Fullscreen (F11)",
                     ui::Btn::Secondary))
    SetFullscreen(!fullscreen_);
  if (fullscreen_) {
    ImGui::SameLine();
    if (ui::IconButton(ICON_MINUS, "Minimize", ui::Btn::Secondary)) SDL_MinimizeWindow(win_);
    ImGui::SameLine();
    if (ui::IconButton(ICON_X, "Quit LuniRemoteDesk", ui::Btn::Secondary)) quit_ = true;
  }
  ImGui::PopStyleVar();
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();
}

// ---------------------------------------------------------------- Computers

void App::RefreshTailscale() {
  if (demo_) return;
  if (tsLoading_) return;
  tsLoading_ = true;
  tsFuture_ = std::async(std::launch::async, [] { return TailscaleQuery(); });
}

void App::PollTailscale() {
  if (demo_) return;
  if (tsLoading_ && tsFuture_.valid() && tsFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    std::string before = ts_.backend;
    ts_ = tsFuture_.get();
    tsLoading_ = false;
    if (!tsChecked_) {
      tsChecked_ = true;
      if (ts_.backend != "Running") {
        page_ = Page::Computers;
        selectTsTab_ = true;
      }
    }
    if (ts_.backend == "Running" && before != "Running") RefreshPeers();
  }
  if (tsLoginWasActive_ && !tsLogin_.Active() && ts_.backend == "Running") tsLoginWasActive_ = false;
  if ((tsLogin_.Active() || tsLoginWasActive_) && NowUs() - tsLastPollUs_ > 2'000'000ull) {
    tsLastPollUs_ = NowUs();
    RefreshTailscale();
  }
}

void App::DrawTailscaleTab() {
  if (!tsChecked_) {
    ui::BeginCard("ts", ICON_GLOBE, "Tailscale");
    ui::TextMuted("Checking Tailscale...");
    ui::EndCard();
    return;
  }
  if (!ts_.cliFound) {
    ui::BeginCard("ts", ICON_GLOBE, "Tailscale isn't installed",
                  "LuniRemoteDesk connects your PCs through Tailscale, a free private network. Install it, then "
                  "come back here to sign in.");
    if (ui::Button(ICON_DOWNLOAD "  Download Tailscale", ui::Btn::Primary)) OpenUrl(L"https://tailscale.com/download/windows");
    ImGui::SameLine();
    if (ui::Button(ICON_REFRESH_CW "  Check again")) RefreshTailscale();
    ui::EndCard();
    return;
  }
  if (ts_.backend == "Running") {
    ui::BeginCard("ts", ICON_SHIELD_CHECK, "Signed in to Tailscale");
    ui::BeginRows("tsrows");
    ui::Row("Account", nullptr, [&] { ImGui::TextUnformatted(ts_.loginName.empty() ? "-" : ts_.loginName.c_str()); });
    ui::Row("Tailnet", nullptr, [&] { ImGui::TextUnformatted(ts_.tailnet.empty() ? "-" : ts_.tailnet.c_str()); });
    ui::Row("This PC", nullptr, [&] { ImGui::Text("%s  \xc2\xb7  %s", ts_.hostName.c_str(), ts_.ip.c_str()); });
    ui::EndRows();
    ImGui::Dummy(ImVec2(0, S(6)));
    if (ui::Button(ICON_EXTERNAL_LINK "  Admin console")) OpenUrl(L"https://login.tailscale.com/admin/machines");
    ImGui::SameLine();
    if (ui::Button(ICON_REFRESH_CW "  Refresh")) RefreshTailscale();
    ImGui::SameLine();
    if (ui::Button(ICON_LOG_OUT "  Log out", ui::Btn::Danger)) ImGui::OpenPopup("Log out of Tailscale?");
    if (ImGui::BeginPopupModal("Log out of Tailscale?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::PushTextWrapPos(S(420));
      ImGui::TextUnformatted("This PC leaves your tailnet. Nobody can connect to it with LuniRemoteDesk, and it can't "
                             "connect to your other PCs, until you sign in again.");
      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0, S(6)));
      if (ui::Button("Log out", ui::Btn::Danger, ImVec2(S(140), 0))) {
        TailscaleCommand(L"logout", nullptr);
        RefreshTailscale();
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ui::Button("Cancel", ui::Btn::Secondary, ImVec2(S(140), 0))) ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
    ui::EndCard();
    ui::BeginCard("upnp", ICON_NETWORK, "Direct connection (UPnP)",
                  "When two PCs can't reach each other directly, Tailscale sends everything through a relay, which adds "
                  "delay and limits the picture quality. With this on, LuniRemoteDesk asks this PC's router to send "
                  "Tailscale's port straight here, which usually makes the connection direct.");
    ui::BeginRows("upnprows");
    ui::Row("Open Tailscale's port on the router", "Only Tailscale's own port is opened, and it only answers devices in "
            "your tailnet. Needs UPnP switched on in the router. Turn it on at home, on the PC you connect to.", [&] {
      bool v = hostCfg_.GetBool("upnp", false);
      if (ui::Toggle("upnp", &v)) {
        hostCfg_.SetBool("upnp", v);
        hostCfg_.Save();
        UpnpSetWanted(v);
      }
    });
    ui::EndRows();
    if (hostCfg_.GetBool("upnp", false)) {
      ImGui::Dummy(ImVec2(0, S(4)));
      const std::string st = UpnpStatus();
      ui::Chip(UpnpIsOpen() ? "Open" : "Not open", UpnpIsOpen() ? ui::P.good : ui::P.warn);
      ImGui::SameLine();
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(st.c_str());
      ImGui::PopTextWrapPos();
      ui::TextMuted("To see whether a connection is direct or relayed: right-click a PC in Connect and choose Test connection.");
    }
    ui::EndCard();
    return;
  }
  if (ts_.backend == "Stopped") {
    ui::BeginCard("ts", ICON_POWER, "Tailscale is turned off", "Turn it on so your PCs can reach each other.");
    if (ui::Button(ICON_POWER "  Turn Tailscale on", ui::Btn::Primary)) {
      TailscaleCommand(L"up", nullptr, 30000);
      RefreshTailscale();
    }
    ImGui::SameLine();
    if (ui::Button(ICON_REFRESH_CW "  Check again")) RefreshTailscale();
    ui::EndCard();
    return;
  }
  if (ts_.backend == "NeedsMachineAuth") {
    ui::BeginCard("ts", ICON_SHIELD, "Waiting for approval",
                  "Your tailnet requires new devices to be approved. Approve this PC in the admin console.");
    if (ui::Button(ICON_EXTERNAL_LINK "  Admin console", ui::Btn::Primary)) OpenUrl(L"https://login.tailscale.com/admin/machines");
    ImGui::SameLine();
    if (ui::Button(ICON_REFRESH_CW "  Check again")) RefreshTailscale();
    ui::EndCard();
    return;
  }
  ui::BeginCard("ts", ICON_LOG_IN, "Sign in to Tailscale",
                "Use the same account on every PC you want to connect. Your browser opens to finish signing in.");
  if (!tsLogin_.Active()) {
    if (ui::Button(ICON_LOG_IN "  Log in to Tailscale", ui::Btn::Primary)) {
      tsLogin_.Start();
      tsLoginWasActive_ = true;
    }
    ImGui::SameLine();
    if (ui::Button(ICON_REFRESH_CW "  Check again")) RefreshTailscale();
  } else {
    if (ui::Button(ICON_X "  Cancel sign-in")) tsLogin_.Cancel();
  }
  std::string st = tsLogin_.Status();
  if (!st.empty()) ui::TextColored(tsLogin_.Succeeded() ? P.good : P.muted, "%s", st.c_str());
  std::string url = tsLogin_.Url();
  if (tsLogin_.Active() && !url.empty()) {
    ui::TextMuted("Browser didn't open? Use this link:");
    char buf[512];
    CopyStr(buf, sizeof(buf), url);
    ImGui::SetNextItemWidth(S(480));
    ImGui::InputText("##url", buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly);
    ImGui::SameLine();
    if (ui::Button(ICON_EXTERNAL_LINK "  Open")) OpenUrl(Widen(url).c_str());
  }
  ui::EndCard();
}

static const char* OsIcon(const std::string& os) {
  if (os == "windows") return ICON_MONITOR;
  if (os == "linux") return ICON_TERMINAL;
  if (os == "android" || os == "iOS") return ICON_SMARTPHONE;
  return ICON_LAPTOP;
}

void App::DrawComputers() {
  if (peersLoading_ && peersFuture_.valid() &&
      peersFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    auto r = peersFuture_.get();
    peers_ = std::move(r.first);
    peersError_ = r.second;
    peersLoading_ = false;
    peersLoaded_ = true;
    peersRefreshedUs_ = NowUs();
    selfIp_ = TailscaleSelfIPv4();
    for (auto& pr : peers_)
      if (pr.hosting) MarkKnown(pr.ip);  // so it stays listed (as offline) when it is switched off
  }
  if (selectTsTab_) compTab_ = 2;
  if (selectAddrTab_) compTab_ = 1;
  selectTsTab_ = selectAddrTab_ = false;

  ui::PageHeader(ICON_MONITOR, "Computers", "Your PCs on Tailscale. Pick one to connect.");
  const bool tsProblem = tsChecked_ && ts_.backend != "Running";
  ui::Segmented("tabs", {"Devices", "Connect by address", "Tailscale"}, compTab_, {false, false, tsProblem});

  if (compTab_ == 0) {
    if (tsProblem && ui::Callout(ui::Tone::Bad, ICON_TRIANGLE_ALERT, "Tailscale isn't connected on this PC.", "Fix"))
      compTab_ = 2;
    ImGui::PushFont(ui::fSmall);
    if (!selfIp_.empty()) ui::TextMuted(ICON_WIFI "  This PC: %s  \xc2\xb7  %s", ts_.hostName.c_str(), selfIp_.c_str());
    else ui::TextMuted(" ");
    ImGui::PopFont();
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - S(90));
    if (ui::Button(peersLoading_ ? ICON_REFRESH_CW "  Refreshing" : ICON_REFRESH_CW "  Refresh")) RefreshPeers();
    if (!peersError_.empty()) ui::Callout(ui::Tone::Warn, ICON_INFO, peersError_.c_str());
    if (!connectError_.empty()) ui::Callout(ui::Tone::Bad, ICON_TRIANGLE_ALERT, connectError_.c_str());
    if (wakeJob_.valid() && wakeJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      const int n = wakeJob_.get();
      wakeMsgOk_ = n > 0;
      wakeMsg_ = n > 0 ? "Wake-up sent to " + wakeName_ + " through " + std::to_string(n) + " device" + (n == 1 ? "" : "s") +
                             " on your tailnet. It should come online within a minute."
                       : "No online device answered the wake request for " + wakeName_ + ". A PC on the same home "
                         "network as the sleeping one must be on and hosting with LuniRemoteDesk (wake relay on).";
      RefreshPeers();
    }
    if (!wakeMsg_.empty()) ui::Callout(wakeMsgOk_ ? ui::Tone::Good : ui::Tone::Warn, ICON_POWER, wakeMsg_.c_str());
    ImGui::Dummy(ImVec2(0, S(2)));

    // Keep the list current by itself: a PC that starts hosting shows up within seconds.
    if (!peersLoading_ && !streaming_ && NowUs() - peersRefreshedUs_ > 15'000'000ull) RefreshPeers();

    // Only devices that run LuniRemoteDesk: hosting right now, or seen hosting
    // before (those stay, so a sleeping PC can still be woken). Phones, NAS
    // boxes and the like on the tailnet are left out.
    const bool showAll = clientCfg_.GetBool("show_all_devices", false);
    std::vector<const TailscalePeer*> list;
    int hiddenCount = 0;
    for (auto& pr : peers_) {
      if (pr.self) continue;
      if (showAll || pr.hosting || KnownDevice(pr)) list.push_back(&pr);
      else ++hiddenCount;
    }
    std::stable_sort(list.begin(), list.end(), [&](auto a, auto b) {
      const int fa = clientCfg_.Get(DevKey("fav_", a->ip)) == "1", fb = clientCfg_.Get(DevKey("fav_", b->ip)) == "1";
      return (fa * 4 + a->hosting * 2 + a->online) > (fb * 4 + b->hosting * 2 + b->online);
    });
    if (testJob_.valid() && testJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) testResult_[testIp_] = testJob_.get();
    if (list.empty() && peersLoaded_) {
      ui::BeginCard("empty", ICON_SEARCH, hiddenCount ? "No device is running LuniRemoteDesk" : "No other devices yet",
                    hiddenCount ? "Open LuniRemoteDesk on the PC you want to reach and make sure Hosting is switched on. "
                                  "It appears here within a few seconds."
                                : "Install Tailscale and LuniRemoteDesk on your other PCs and sign in with the same "
                                  "account. They'll show up here.");
      ui::EndCard();
    } else if (list.empty()) {
      ui::TextMuted("Looking for devices...");
    }
    const float avail = ImGui::GetContentRegionAvail().x, gap = S(16);
    const int cols = std::max(1, (int)((avail + gap) / (S(290) + gap)));
    const float w = (avail - gap * (cols - 1)) / cols;
    for (size_t i = 0; i < list.size(); ++i) {
      const TailscalePeer& pr = *list[i];
      if (i % cols) ImGui::SameLine(0, gap);
      ImGui::PushID(pr.ip.c_str());
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(18), S(16)));
      ImGui::BeginChild("dev", ImVec2(w, S(156)), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_NoScrollbar);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      ImVec2 c = ImGui::GetCursorScreenPos();
      const float t = S(44);
      dl->AddRectFilled(c, ImVec2(c.x + t, c.y + t), ui::Col(pr.online ? P.accentSoft : P.surface2), S(12));
      const char* icon = OsIcon(pr.os);
      ImVec2 is = ui::fH2->CalcTextSizeA(ui::fH2->FontSize, FLT_MAX, 0, icon);
      dl->AddText(ui::fH2, ui::fH2->FontSize, ImVec2(c.x + (t - is.x) / 2, c.y + (t - ui::fH2->FontSize) / 2 - S(1)),
                  ui::Col(pr.online ? P.accent : P.muted), icon);
      ImGui::SetCursorScreenPos(ImVec2(c.x + t + S(14), c.y + S(2)));
      ImGui::PushFont(ui::fMedium);
      {
        const std::string nick = clientCfg_.Get(DevKey("nick_", pr.ip));
        const bool fav = clientCfg_.Get(DevKey("fav_", pr.ip)) == "1";
        ImGui::TextUnformatted(((fav ? std::string(ICON_CIRCLE_CHECK "  ") : std::string()) + (nick.empty() ? pr.name : nick)).c_str());
        // Options for this PC: nickname, favourite, connection test and its own stream settings.
        const ImVec2 back = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(c.x + w - S(36) - S(40), c.y));
        if (ui::IconButton(ICON_SLIDERS_HORIZONTAL, "Options for this PC")) ImGui::OpenPopup("devopts");
        ImGui::SetCursorScreenPos(back);
        ImGui::SetNextWindowSize(ImVec2(S(440), 0));
        if (ImGui::BeginPopup("devopts")) {
          ImGui::PushFont(ui::fMedium);
          ImGui::TextUnformatted(pr.name.c_str());
          ImGui::PopFont();
          const std::string last = clientCfg_.Get(DevKey("last_", pr.ip));
          if (!last.empty()) {
            time_t t = (time_t)atoll(last.c_str());
            char when[64] = "";
            if (struct tm* lt = localtime(&t)) strftime(when, sizeof(when), "%d %b %Y, %H:%M", lt);
            ui::TextMuted("Last connected: %s", when);
          }
          ui::BeginRows("devopts");
          ui::Row("Nickname", nullptr, [&] { cfgui::TextField(clientCfg_, DevKey("nick_", pr.ip).c_str(), pr.name.c_str()); });
          ui::Row("Favourite", "Listed first.", [&] { cfgui::Toggle(clientCfg_, DevKey("fav_", pr.ip).c_str(), false); });
          const std::string pk = DevKey("p_", pr.ip) + "_";
          ui::Row("Resolution", "For this PC only.", [&] {
            cfgui::Combo(clientCfg_, (pk + "stream_resolution").c_str(), {{"", "Same as my settings"}, {"display", "Match this display"},
                         {"native", "Host native"}, {"1080", "Up to 1080p"}, {"1440", "Up to 1440p"}, {"2160", "Up to 4K"}}, "");
          });
          ui::Row("Frame rate", nullptr, [&] {
            cfgui::Combo(clientCfg_, (pk + "fps").c_str(), {{"", "Same as my settings"}, {"30", "30"}, {"60", "60"}, {"120", "120"},
                         {"144", "144"}, {"240", "240"}}, "");
          });
          ui::Row("Bandwidth limit", nullptr, [&] {
            cfgui::Combo(clientCfg_, (pk + "bandwidth_mbps").c_str(), {{"", "Same as my settings"}, {"10", "10 Mbps"}, {"20", "20 Mbps"},
                         {"30", "30 Mbps"}, {"50", "50 Mbps"}, {"80", "80 Mbps"}, {"100", "100 Mbps"}, {"150", "150 Mbps"}}, "");
          });
          ui::Row("Video codec", nullptr, [&] {
            cfgui::Combo(clientCfg_, (pk + "codec").c_str(), {{"", "Same as my settings"}, {"av1", "AV1"}, {"hevc", "H.265 (HEVC)"},
                         {"h264", "H.264"}}, "");
          });
          ui::EndRows();
          ImGui::BeginDisabled(testJob_.valid() || !pr.online);
          if (ui::Button(testJob_.valid() && testIp_ == pr.ip ? ICON_REFRESH_CW "  Testing..." : ICON_ACTIVITY "  Test the connection")) {
            testIp_ = pr.ip;
            testResult_.erase(pr.ip);
            const std::string ip = pr.ip;
            testJob_ = std::async(std::launch::async, [ip] { return TestConnection(ip, kDefaultHostPort); });
          }
          ImGui::EndDisabled();
          if (testResult_.count(pr.ip)) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + S(410));
            ui::TextMuted("%s", testResult_[pr.ip].c_str());
            ImGui::PopTextWrapPos();
          }
          ImGui::EndPopup();
        }
      }
      ImGui::PopFont();
      ImGui::SetCursorScreenPos(ImVec2(c.x + t + S(14), c.y + S(24)));
      ImGui::PushFont(ui::fSmall);
      ui::TextMuted("%s  \xc2\xb7  %s", pr.ip.c_str(), pr.os.c_str());
      ImGui::PopFont();
      ImGui::SetCursorScreenPos(ImVec2(c.x, c.y + t + S(14)));
      if (pr.hosting) ui::Chip("Ready", P.good);
      else if (pr.online && pr.os != "android" && pr.os != "iOS") ui::Chip(KnownDevice(pr) ? "App not running" : "No LuniRemoteDesk", P.warn);
      else ui::Chip(pr.online ? "Online" : "Offline", P.muted);
      ImGui::SetCursorScreenPos(ImVec2(c.x, c.y + t + S(52)));
      const std::string macs = pr.online ? std::string() : SavedMacs(pr);
      if (!macs.empty()) {
        // Asleep, and we know its network card from an earlier session: offer to wake it.
        ImGui::BeginDisabled(wakeJob_.valid());
        if (ui::Button(ICON_POWER "  Wake up", ui::Btn::Secondary, ImVec2(-FLT_MIN, 0))) WakePeer(pr.name, macs);
        ImGui::EndDisabled();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopID();
        continue;
      }
      ImGui::BeginDisabled(!pr.online);
      if (ui::Button(ICON_PLAY "  Connect", pr.online ? ui::Btn::Primary : ui::Btn::Secondary, ImVec2(-FLT_MIN, 0))) {
        std::string saved = UnprotectString(clientCfg_.Get(PasswordKeyFor(pr.ip)));
        if (saved.empty()) {
          CopyStr(addr_, sizeof(addr_), pr.ip);
          connectError_ = "Enter the password for " + pr.name + ".";
          compTab_ = 1;
        } else {
          Connect(pr.ip);
        }
      }
      ImGui::EndDisabled();
      ImGui::EndChild();
      ImGui::PopStyleVar();
      ImGui::PopID();
    }
    if (hiddenCount || showAll) {
      ImGui::Dummy(ImVec2(0, S(6)));
      ImGui::PushFont(ui::fSmall);
      if (showAll) ui::TextMuted("Showing every device on your tailnet.");
      else ui::TextMuted("%d device%s without LuniRemoteDesk %s hidden.", hiddenCount, hiddenCount == 1 ? "" : "s",
                         hiddenCount == 1 ? "is" : "are");
      ImGui::PopFont();
      ImGui::SameLine(0, S(10));
      if (ui::Button(showAll ? "Hide them" : "Show all")) {
        clientCfg_.Set("show_all_devices", showAll ? "0" : "1");
        clientCfg_.Save();
      }
    }
  } else if (compTab_ == 1) {
    ui::BeginCard("addr", ICON_LINK, "Connect by address",
                  "Tailscale IP, MagicDNS name (like my-desktop) or IP:port.");
    const float full = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::min(full, S(520)));
    ImGui::InputTextWithHint("##addr", ICON_MONITOR "  100.x.y.z or pc-name", addr_, sizeof(addr_));
    ImGui::SetNextItemWidth(std::min(full, S(520)));
    ImGui::InputTextWithHint("##pw", ICON_KEY_ROUND "  Host password", password_, sizeof(password_),
                             ImGuiInputTextFlags_Password);
    ImGui::Checkbox("Remember password on this PC (encrypted with your Windows account)", &remember_);
    ImGui::Dummy(ImVec2(0, S(4)));
    ImGui::BeginDisabled(addr_[0] == 0);
    if (ui::Button(ICON_PLAY "  Connect", ui::Btn::Primary, ImVec2(S(160), 0))) Connect(addr_);
    ImGui::EndDisabled();
    ui::EndCard();
    if (!connectError_.empty()) ui::Callout(ui::Tone::Bad, ICON_TRIANGLE_ALERT, connectError_.c_str());
  } else {
    DrawTailscaleTab();
  }
}

// ---------------------------------------------------------------- Client settings

void App::DrawClientSettings() {
  ui::PageHeader(ICON_SLIDERS_HORIZONTAL, "Client", "How remote PCs look, sound and feel on this PC.");
  ui::Segmented("tabs", {"Video", "Input & Gaming", "Audio", "Appearance", "Network"}, clientTab_);
  using cfgui::Opt;
  if (clientTab_ == 0) {
    ui::BeginCard("pic", ICON_MONITOR_PLAY, "Picture");
    ui::BeginRows("pic");
    ui::Row("Stream resolution", "The host scales its screen to this PC's resolution on its GPU before encoding, so "
            "every bit goes into pixels you can see. Applies on next connect.", [&] {
      cfgui::Combo(clientCfg_, "stream_resolution", {{"display", "Match this display (sharpest)"}, {"native", "Host native"},
                   {"1080", "Up to 1080p"}, {"1440", "Up to 1440p"}, {"2160", "Up to 4K"}}, "display");
    });
    ui::Row("Frame rate", "Frames per second to ask for. Host default uses the host's setting.", [&] {
      cfgui::Combo(clientCfg_, "fps", {{"0", "Host default"}, {"60", "60"}, {"120", "120"}, {"144", "144"},
                   {"165", "165"}, {"240", "240"}}, "0");
    });
    ui::Row("Bandwidth limit", "Upper limit you ask for. The host's own limit still applies.", [&] {
      cfgui::Combo(clientCfg_, "bandwidth_mbps", {{"0", "Host default"}, {"10", "10 Mbps"}, {"20", "20 Mbps"},
                   {"30", "30 Mbps"}, {"50", "50 Mbps"}, {"80", "80 Mbps"}, {"100", "100 Mbps"}, {"150", "150 Mbps"}}, "0");
    });
    ui::Row("Video codec", "H.265 works on almost every PC. AV1 gives a slightly better picture at the same bitrate but "
            "needs recent graphics cards: NVIDIA RTX 40 or AMD RX 7000 on the host, and RTX 30, RX 6000 or Intel 11th "
            "gen on this PC. If either PC can't do the one you pick, the next one down is used automatically.", [&] {
      if (clientCfg_.Get("codec").empty()) clientCfg_.Set("codec", clientCfg_.GetBool("hevc", true) ? "hevc" : "h264");
      cfgui::Combo(clientCfg_, "codec", {{"av1", "AV1"}, {"hevc", "H.265 (HEVC)"}, {"h264", "H.264"}}, "hevc");
    });
    ui::Row("Sharp text (4:4:4 colour)", "Sends colour at full resolution, so small text and thin lines stay crisp. "
            "Needs an NVIDIA GPU on the host, and this PC decodes on its CPU, so it suits desktop work at 60 fps "
            "more than fast games. Applies on next connect.", [&] { cfgui::Toggle(clientCfg_, "sharp_text", false); });
    ui::Row("10-bit colour", "Smoother skies, shadows and gradients (less banding). Needs an NVIDIA card on the host and H.265 or "
            "AV1; otherwise the normal 8-bit picture is used. Not combined with Sharp text. Applies on next connect.",
            [&] { cfgui::Toggle(clientCfg_, "ten_bit", false); });
    ui::Row("Host resolution", "Match switches the host's display to this screen's resolution and refresh rate "
            "while you're connected, then puts it back. If the host's monitor has no such mode, nothing changes.", [&] {
      cfgui::Combo(clientCfg_, "host_resolution", {{"keep", "Keep the host's"}, {"match", "Match this screen"}}, "keep");
    });
    ui::Row("Start streams in fullscreen", "Ctrl+Shift+F toggles fullscreen while connected.",
            [&] { cfgui::Toggle(clientCfg_, "fullscreen", false); });
    ui::EndRows();
    ui::EndCard();
    ui::BeginCard("render", ICON_CPU, "Decoding & display");
    ui::BeginRows("render");
    ui::Row("Decoder", "Hardware decoding works on NVIDIA, AMD and Intel and lowers latency. Software is for "
            "compatibility only.", [&] {
      cfgui::Combo(clientCfg_, "decoder", {{"auto", "Hardware (D3D11VA)"}, {"software", "Software"}}, "auto");
    });
    ui::Row("Renderer", "Graphics API used to draw the stream. Restart required.", [&] {
      cfgui::Combo(clientCfg_, "renderer", {{"direct3d11", "Direct3D 11"}, {"opengl", "OpenGL"}, {"software", "Software"}},
                   "direct3d11");
    });
    ui::Row("VSync", "Removes tearing but adds latency. Restart required.", [&] { cfgui::Toggle(clientCfg_, "vsync", false); });
    ui::EndRows();
    ui::EndCard();
  } else if (clientTab_ == 1) {
    ui::BeginCard("input", ICON_GAMEPAD_2, "Input & gaming");
    ui::BeginRows("input");
    ui::Row("Immersive mode", "Fullscreen, and Alt+Tab, Alt+F4 and the Windows key go to the host with the mouse "
            "locked to the stream. Ctrl+Shift+I toggles it.", [&] { cfgui::Toggle(clientCfg_, "immersive", false); });
    ui::Row("Automatic game mouse", "When a game hides the cursor (camera, aiming), mouse movement is sent raw, and "
            "the normal pointer comes back, in the right place, when the game shows its cursor again (menus, or "
            "holding the key that frees the cursor). Ctrl+Shift+R switches by hand.", [&] {
      if (clientCfg_.Get("game_mouse").empty())
        clientCfg_.Set("game_mouse", clientCfg_.GetBool("auto_relative_mouse", true) ? "auto" : "off");
      cfgui::Combo(clientCfg_, "game_mouse", {{"auto", "On (recommended)"},
                   {"pinned", "Only when the cursor is held in place (experimental)"}, {"off", "Off"}}, "auto");
    });
    ui::Row("Toolbar while connected", "Touch the middle of the top edge of the stream to show a small toolbar: "
            "microphone, send file, fullscreen, stats, immersive mode, menu and disconnect. It is hidden while "
            "game mouse is active.", [&] { cfgui::Toggle(clientCfg_, "session_bar", true); });
    ui::Row("Shortcut messages", "Show a short line such as \"Immersive mode on\" when you use a keyboard shortcut during a session.",
            [&] { cfgui::Toggle(clientCfg_, "shortcut_notices", true); });
    ui::Row("Game mouse messages", "Also show \"Game mouse on / off\" when the app switches the mode by itself.",
            [&] { cfgui::Toggle(clientCfg_, "game_mouse_notice", false); });
    ui::Row("Performance overlay", "FPS, bitrate, latency and packet loss in a corner. Ctrl+Shift+S toggles it.",
            [&] { cfgui::Toggle(clientCfg_, "show_stats", false); });
    ui::Row("Clipboard sync", "Copy on one PC, paste on the other. Works for text and pictures.",
            [&] { cfgui::Toggle(clientCfg_, "clipboard_sync", true); });
    ui::Row("Send files", "Drag a file onto the stream (or use Send file in the Ctrl+Shift+M menu). It is saved in "
            "the host's Downloads folder.", [&] { ui::Chip("Drag & drop", P.accent, ICON_UPLOAD); });
    std::string names;
    for (auto& pd : pads_)
      if (pd.c) names += (names.empty() ? "" : ", ") + pd.name;
    ui::Row("Game controllers", "Up to 4 controllers on this PC appear on the host as Xbox 360 controllers, with "
            "rumble. The host needs the free ViGEmBus driver.", [&] {
      if (names.empty()) ui::TextMuted("None connected");
      else ui::Chip(names.c_str(), P.good, ICON_GAMEPAD_2);
    });
    ui::EndRows();
    ui::EndCard();
  } else if (clientTab_ == 2) {
    ui::BeginCard("audio", ICON_VOLUME_2, "Audio");
    ui::BeginRows("audio");
    ui::Row("Audio codec", "Opus is compressed and high quality. Uncompressed uses more bandwidth. Both are 48 kHz "
            "stereo.", [&] {
      cfgui::Combo(clientCfg_, "audio_codec", {{"opus", "Compressed (Opus)"}, {"pcm", "Uncompressed"}}, "opus");
    });
    ui::EndRows();
    ui::EndCard();
    RefreshAudioLists();
    ui::BeginCard("mic", ICON_MIC, "Microphone", "Use this PC's microphone in voice chat and games on the host.");
    ui::BeginRows("mic");
    ui::Row("Send my microphone", "Starts with each connection. You can also switch it in the Ctrl+Shift+M menu. The "
            "host needs a virtual audio cable (see Hosting > Video & Audio).",
            [&] { cfgui::Toggle(clientCfg_, "microphone", false); });
    ui::Row("Microphone", "Which microphone to send.", [&] {
      const std::string cur = clientCfg_.Get("microphone_device");
      if (ImGui::BeginCombo("##mic", cur.empty() ? "Windows default" : cur.c_str())) {
        if (ImGui::Selectable("Windows default", cur.empty())) {
          clientCfg_.Set("microphone_device", "");
          clientCfg_.Save();
        }
        for (auto& d : micList_)
          if (ImGui::Selectable(d.c_str(), d == cur)) {
            clientCfg_.Set("microphone_device", d);
            clientCfg_.Save();
          }
        ImGui::EndCombo();
      }
    });
    ui::EndRows();
    ui::EndCard();
  } else if (clientTab_ == 3) {
    ui::BeginCard("look", ICON_PALETTE, "Appearance");
    ui::BeginRows("look");
    ui::Row("Theme", "The remote desktop itself is never changed.", [&] {
      const float half = (ui::ControlWidth() - ImGui::GetStyle().ItemSpacing.x) / 2;
      if (ui::Button(ICON_MOON "  Dark", !light_ ? ui::Btn::Primary : ui::Btn::Secondary, ImVec2(half, 0))) SetTheme(false);
      ImGui::SameLine();
      if (ui::Button(ICON_SUN "  Light", light_ ? ui::Btn::Primary : ui::Btn::Secondary, ImVec2(half, 0))) SetTheme(true);
    });
    ui::Row("Open maximized", "Start as a window that fills the screen down to the taskbar. F11 switches to true "
            "fullscreen.", [&] { cfgui::Toggle(clientCfg_, "app_maximized", true); });
    ui::Row("Keep running in the notification area", "Closing the window with X hides it instead of quitting: "
            "no window and no taskbar button, only a small icon next to the clock (under the hidden icons arrow). "
            "Click the icon to open the app; right-click it to quit.", [&] {
      const bool was = clientCfg_.GetBool("tray", true);
      cfgui::Toggle(clientCfg_, "tray", true);
      const bool now = clientCfg_.GetBool("tray", true);
      if (now != was) {
        if (now) tray_.Create(); else tray_.Destroy();
      }
    });
    ui::Row("Hide when minimized", "Also hide the window in the notification area when you minimize it. Off: minimizing "
            "leaves it on the taskbar as usual.", [&] { cfgui::Toggle(clientCfg_, "tray_on_minimize", false); });
    ui::EndRows();
    ui::EndCard();
  } else {
    ui::BeginCard("net", ICON_NETWORK, "Network");
    ui::BeginRows("net");
    uint16_t used = client_.LocalPort();
    std::string note = used ? "Currently using " + std::to_string(used) + "." : "Not connected.";
    ui::Row("Client port", "Local UDP port. 0 picks a random free port.",
            [&] { cfgui::IntField(clientCfg_, "client_port", 0, 0, 65534); }, note.c_str());
    ui::EndRows();
    ui::EndCard();
  }
}

// ---------------------------------------------------------------- Hosting

static std::string LastLogLine(const std::string& path) {
  FILE* f = _wfopen(Widen(path).c_str(), L"rb");
  if (!f) return {};
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  long from = size > 400 ? size - 400 : 0;
  fseek(f, from, SEEK_SET);
  char buf[401] = {};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  std::string tail(buf, n);
  while (!tail.empty() && (tail.back() == '\n' || tail.back() == '\r')) tail.pop_back();
  size_t nl = tail.find_last_of('\n');
  return nl == std::string::npos ? tail : tail.substr(nl + 1);
}

void App::DrawHostStatusTab(const HostStatus& hs) {
  if (!firewallOk_ && ui::Callout(ui::Tone::Bad, ICON_SHIELD, "Windows Firewall is blocking guests. They'll get no answer.",
                                  "Allow")) {
    std::string err;
    AddFirewallRule(&err);  // we always run as administrator
    firewallOk_ = FirewallRuleExists();
  }
  if (hostCfg_.Get("password_key").empty())
    if (ui::Callout(ui::Tone::Bad, ICON_KEY_ROUND, "No host password yet, so nobody can connect.", "Set password"))
      hostTab_ = 1;

  ui::BeginCard("status", ICON_ACTIVITY, "Host status");
  if (serviceInstalled_) {
    const bool running = ServiceRunning();
    std::string last = LastLogLine(ProgramDataDir() + "\\host.log");
    const bool listening = running && last.find("password first") == std::string::npos;
    ImGui::PushFont(ui::fH2);
    ui::Dot(listening ? P.good : P.bad);
    ImGui::SameLine(0, S(6));
    ImGui::TextUnformatted(running ? "Hosting with the Windows service" : "Host service is stopped");
    ImGui::PopFont();
    if (!last.empty()) {
      ImGui::PushFont(ui::fSmall);
      ui::TextMuted("Latest: %s", last.c_str());
      ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, S(4)));
    if (ui::Button(ICON_ROTATE_CCW "  Restart service")) {
      hostMsgOk_ = RestartService();
      hostMsg_ = hostMsgOk_ ? "Service restarted." : "Could not restart the service.";
    }
  } else if (HostOwnedElsewhere()) {
    ImGui::PushFont(ui::fH2);
    ui::Dot(P.warn);
    ImGui::SameLine(0, S(6));
    ImGui::TextUnformatted("Another LuniRemoteDesk copy is hosting");
    ImGui::PopFont();
    ui::TextMuted("A background task or a stuck earlier copy has the host role, so this window isn't hosting.");
    ImGui::Dummy(ImVec2(0, S(4)));
    if (ui::Button(ICON_ARROW_RIGHT "  Take over here", ui::Btn::Primary)) TakeOverHosting();
    ImGui::SameLine();
    if (ui::Button(ICON_X "  Close other copies")) {
      int n = CloseOtherCopies();
      Sleep(500);
      if (AcquireHostRole()) StartHosting();
      hostMsg_ = std::to_string(n) + " other cop" + (n == 1 ? "y" : "ies") + " closed." +
                 (host_.Running() ? " Hosting here now." : "");
      hostMsgOk_ = host_.Running();
    }
  } else {
    ImGui::PushFont(ui::fH2);
    ui::Dot(hs.running ? P.good : P.muted);
    ImGui::SameLine(0, S(6));
    if (hs.running) ImGui::Text("Hosting on %s", hs.listenAddress.c_str());
    else ImGui::TextUnformatted("Not hosting");
    ImGui::PopFont();
    if (hs.guestConnected) {
      ui::TextMuted("%s is connected  \xc2\xb7  %s  \xc2\xb7  %d\xc3\x97%d @ %.0f fps  \xc2\xb7  %.1f / %d Mbps",
                    hs.guestName.c_str(), hs.encoder.c_str(), hs.width, hs.height, hs.fps, hs.mbps, hs.targetKbps / 1000);
      std::string extra = "Loss recovery " + std::to_string(hs.fecPct) + "%";
      if (hs.virtualDisplay) extra += "  \xc2\xb7  virtual display";
      if (!hs.micDevice.empty())
        extra += std::string("  \xc2\xb7  guest microphone ") + (hs.micReceiving ? "is heard" : "not heard yet") + " -> " + hs.micDevice;
      else if (hs.micReceiving) extra += "  \xc2\xb7  guest microphone arrives, but there is no virtual cable to play it into";
      ImGui::PushFont(ui::fSmall);
      ui::TextMuted("%s", extra.c_str());
      ImGui::PopFont();
    } else if (hs.running) {
      ui::TextMuted("Waiting for a guest.");
    } else if (!hs.error.empty()) {
      ui::TextColored(P.bad, "%s", hs.error.c_str());
    }
    ImGui::Dummy(ImVec2(0, S(4)));
    if (hs.guestConnected) {
      if (ui::Button(ICON_X "  Kick guest", ui::Btn::Danger)) host_.Kick();
      ImGui::SameLine();
    }
    if (hs.running) {
      if (ui::Button(ICON_ROTATE_CCW "  Restart hosting")) {
        StopHosting();
        StartHosting();
      }
      ImGui::SameLine();
      if (ui::Button(ICON_SQUARE "  Stop")) StopHosting();
    } else if (ui::Button(ICON_PLAY "  Start hosting", ui::Btn::Primary)) {
      hostCfg_.SetBool("hosting_enabled", true);
      hostCfg_.Save();
      StartHosting();
    }
  }
  ImGui::Dummy(ImVec2(0, S(2)));
  ui::Chip(hostCfg_.GetBool("privacy_mode", true) ? "Privacy mode on" : "Privacy mode off",
           hostCfg_.GetBool("privacy_mode", true) ? P.accent : P.muted, ICON_EYE);
  ImGui::SameLine();
  ui::Chip(firewallOk_ ? "Firewall allowed" : "Firewall blocked", firewallOk_ ? P.good : P.bad, ICON_SHIELD_CHECK);
  ImGui::SameLine();
  ui::Chip(vigemOk_ ? "Controllers ready" : "No controller driver", vigemOk_ ? P.good : P.muted, ICON_GAMEPAD_2);
  if (!hostMsg_.empty()) ui::TextColored(hostMsgOk_ ? P.good : P.bad, "%s", hostMsg_.c_str());
  ui::EndCard();

  ui::BeginCard("startup", ICON_POWER, "Startup", "Reach this PC from the moment it boots, even before anyone signs in.");
  ui::BeginRows("startup");
  ui::Row("Start with Windows", "Hosting starts at boot as a background service, so you can connect and sign in "
          "remotely from the login screen. Tailscale is set to stay connected while nobody is signed in.", [&] {
    bool on = startupService_;
    if (ui::Toggle("svc", &on)) SetStartWithWindows(on);
  });
  ui::Row("Open the app when I sign in", "Starts LuniRemoteDesk when you sign in to Windows, hidden in the "
          "notification area next to the clock (or as a window, if that option is off under Client > Appearance).", [&] {
    bool on = startupTask_;
    if (ui::Toggle("task", &on)) {
      std::string err;
      if (!SetOpenAtSignIn(on, &err)) {
        hostMsg_ = err;
        hostMsgOk_ = false;
      }
      RefreshStartupState();
    }
  });
  ui::EndRows();
  if (!startupMsg_.empty()) ui::TextColored(startupMsgOk_ ? P.good : P.bad, "%s", startupMsg_.c_str());
  ui::EndCard();
}

void App::DrawHostSettings() {
  HostStatus hs = host_.Status();
  ui::PageHeader(ICON_SERVER, "Hosting", "Let your other PCs and phone see and control this one.");
  ui::Segmented("tabs", {"Status", "Security", "Video & Audio", "Privacy", "Network", "Web access"}, hostTab_);
  using cfgui::Opt;
  if (hostTab_ == 0) {
    DrawHostStatusTab(hs);
    return;
  }
  ImGui::BeginDisabled(!hostWritable_);
  if (hostTab_ == 1) {
    ui::BeginCard("sec", ICON_LOCK, "Security");
    ui::BeginRows("sec");
    const bool hasPw = !hostCfg_.Get("password_key").empty();
    ui::Row("Password", "Guests need this to connect. Only a salted PBKDF2 hash is stored.", [&] {
      const float w = ui::ControlWidth();
      ImGui::SetNextItemWidth(w);
      ImGui::InputTextWithHint("##p1", "New password", newPw_, sizeof(newPw_), ImGuiInputTextFlags_Password);
      ImGui::SetNextItemWidth(w);
      ImGui::InputTextWithHint("##p2", "Confirm password", newPw2_, sizeof(newPw2_), ImGuiInputTextFlags_Password);
      if (ui::Button(ICON_KEY_ROUND "  Set password", ui::Btn::Primary, ImVec2(w, 0))) {
        hostMsgOk_ = false;
        if (strlen(newPw_) < 8) {
          hostMsg_ = "Use at least 8 characters.";
        } else if (strcmp(newPw_, newPw2_) != 0) {
          hostMsg_ = "Passwords don't match.";
        } else {
          HostServer::SetPassword(hostCfg_, newPw_);
          hostMsgOk_ = true;
          if (serviceInstalled_) {
            hostMsg_ = "Password set. The service picks it up within a few seconds.";
          } else if (host_.Running()) {
            StopHosting();
            StartHosting();
            hostMsg_ = "Password set and applied.";
          } else if (!HostOwnedElsewhere() && hostCfg_.GetBool("hosting_enabled", true)) {
            StartHosting();
            hostMsg_ = host_.Running() ? "Password set. Hosting started." : "Password set.";
          } else {
            hostMsg_ = "Password set.";
          }
        }
        SecureZeroMemory(newPw_, sizeof(newPw_));
        SecureZeroMemory(newPw2_, sizeof(newPw2_));
      }
    }, hasPw ? ICON_CIRCLE_CHECK " A password is set." : "No password yet: nobody can connect.");
    ui::Row("Tailscale only", "Only accept guests on your tailnet (100.64.0.0/10). Turn off only if you forward the "
            "port yourself.", [&] { cfgui::Toggle(hostCfg_, "tailscale_only", true); });
    ui::Row("Hosting enabled", "Allow connections to this computer.", [&] { cfgui::Toggle(hostCfg_, "hosting_enabled", true); });
    ui::EndRows();
    if (!hostMsg_.empty()) ui::TextColored(hostMsgOk_ ? P.good : P.bad, "%s", hostMsg_.c_str());
    ui::EndCard();

    // ---- Devices: who may connect besides knowing the password ----
    static uint64_t devicesLoadedUs = 0;
    if (NowUs() - devicesLoadedUs > 2'000'000ull) {  // the host adds requests to the same file
      devicesLoadedUs = NowUs();
      hostCfg_.Load(hostCfg_.Path(), kHostDefaults);
    }
    using DevList = std::vector<std::pair<std::string, std::string>>;
    auto parse = [](const std::string& s) {
      DevList out;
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
    };
    auto join = [](const DevList& v) {
      std::string out;
      for (auto& d : v) out += (out.empty() ? "" : ";") + d.first + "|" + d.second;
      return out;
    };
    DevList approved = parse(hostCfg_.Get("approved_devices")), pending = parse(hostCfg_.Get("pending_devices"));
    auto save = [&] {
      hostCfg_.Set("approved_devices", join(approved));
      hostCfg_.Set("pending_devices", join(pending));
      hostCfg_.Save();
    };
    ui::BeginCard("devices", ICON_MONITOR, "Devices",
                  "With approval on, knowing the password is not enough: each device also has to be allowed here once. "
                  "The first device to connect is allowed automatically. A new one makes a question appear on this "
                  "PC's screen, and shows up below.");
    ui::BeginRows("devices");
    ui::Row("Approve new devices", "Turn off to let any device on your tailnet connect with just the password.",
            [&] { cfgui::Toggle(hostCfg_, "require_approval", true); });
    ui::EndRows();
    int act = -1;
    bool actPending = false, allow = false;
    for (size_t i = 0; i < pending.size(); ++i) {
      ImGui::PushID((int)i);
      ui::TextColored(P.warn, ICON_TRIANGLE_ALERT "  %s  (%s) wants to connect", pending[i].second.empty() ? "A device" : pending[i].second.c_str(),
                      pending[i].first.c_str());
      ImGui::SameLine();
      if (ui::Button("Allow", ui::Btn::Primary)) { act = (int)i; actPending = true; allow = true; }
      ImGui::SameLine();
      if (ui::Button("Refuse")) { act = (int)i; actPending = true; }
      ImGui::PopID();
    }
    if (approved.empty()) ui::TextMuted("No device has connected yet. The first one will be allowed automatically.");
    for (size_t i = 0; i < approved.size(); ++i) {
      ImGui::PushID(1000 + (int)i);
      ImGui::Text(ICON_CIRCLE_CHECK "  %s  (%s)", approved[i].second.empty() ? "Device" : approved[i].second.c_str(), approved[i].first.c_str());
      ImGui::SameLine();
      if (ui::Button("Remove")) act = (int)i;
      ImGui::PopID();
    }
    if (act >= 0) {
      if (actPending) {
        if (allow) approved.push_back(pending[act]);
        pending.erase(pending.begin() + act);
      } else {
        approved.erase(approved.begin() + act);
      }
      save();
    }
    ui::EndCard();
  } else if (hostTab_ == 2) {
    ui::BeginCard("video", ICON_MONITOR_PLAY, "Video");
    ui::BeginRows("video");
    ui::Row("Display", "Which monitor to capture.", [&] {
      int cur = hostCfg_.GetInt("display", 0);
      std::string preview = cur < (int)displays_.size() ? displays_[cur].name : "Display " + std::to_string(cur);
      if (ImGui::BeginCombo("##d", preview.c_str())) {
        for (int i = 0; i < (int)displays_.size(); ++i)
          if (ImGui::Selectable(displays_[i].name.c_str(), i == cur)) {
            hostCfg_.SetInt("display", i);
            hostCfg_.Save();
          }
        ImGui::EndCombo();
      }
    });
    ui::Row("Frame rate", "The display must refresh at least this fast (e.g. a 120 Hz or 144 Hz mode).", [&] {
      cfgui::Combo(hostCfg_, "fps", {{"30", "30"}, {"60", "60"}, {"120", "120"}, {"144", "144"}, {"165", "165"},
                   {"240", "240"}}, "120");
    });
    ui::Row("Quality", "Lowest latency favours input delay; highest quality favours sharpness (best on modern GPUs).", [&] {
      cfgui::Combo(hostCfg_, "quality", {{"lowlatency", "Lowest latency"}, {"balanced", "Balanced"},
                   {"quality", "Highest quality"}}, "balanced");
    });
    ui::Row("Bandwidth limit", "Maximum bitrate. 120 fps at 1440p looks good from about 50 Mbps.", [&] {
      cfgui::Combo(hostCfg_, "bandwidth_mbps", {{"10", "10 Mbps"}, {"20", "20 Mbps"}, {"30", "30 Mbps"}, {"50", "50 Mbps"},
                   {"80", "80 Mbps"}, {"100", "100 Mbps"}, {"150", "150 Mbps"}, {"200", "200 Mbps"}}, "50");
    });
    ui::Row("Video encoder", "Automatic picks the encoder of the graphics card that shows your desktop: NVIDIA, AMD, "
            "or Intel. Software works on any PC but uses the processor and is slower. Applies on the next connection.", [&] {
      cfgui::Combo(hostCfg_, "encoder", {{"auto", "Automatic"}, {"nvidia", "NVIDIA (NVENC)"}, {"amd", "AMD (AMF)"},
                   {"intel", "Intel (Media Foundation)"}, {"software", "Software (no GPU)"}}, "auto");
    });
    ui::Row("H.265 (HEVC)", "Allow H.265 when the guest asks for it.", [&] { cfgui::Toggle(hostCfg_, "allow_hevc", true); });
    ui::Row("10-bit colour", "Allow 10-bit colour when the guest asks for it (NVIDIA only).",
            [&] { cfgui::Toggle(hostCfg_, "allow_10bit", true); });
    ui::Row("AV1", "Allow AV1 when the guest asks for it. Needs an NVIDIA RTX 40 or AMD RX 7000 series card or newer; "
            "otherwise H.265 is used.", [&] { cfgui::Toggle(hostCfg_, "allow_av1", true); });
    ui::Row("Constant frame rate", "Keep sending frames when the screen is still. Smoother, but more GPU and network load.",
            [&] { cfgui::Toggle(hostCfg_, "constant_fps", false); });
    ui::Row("Sharp text (4:4:4 colour)", "Allow full-resolution colour when the guest asks for it. NVIDIA GPUs only.",
            [&] { cfgui::Toggle(hostCfg_, "allow_444", true); });
    ui::Row("Host name", "The name guests see. Blank uses the computer name.",
            [&] { cfgui::TextField(hostCfg_, "host_name", demo_ ? "MY-DESKTOP" : ComputerName().c_str()); });
    ui::EndRows();
    ui::EndCard();

    if (NowUs() - virtualCheckUs_ > 3'000'000ull) {
      virtualCheckUs_ = NowUs();
      virtualDisplayName_ = VirtualDisplayAdapterName();
    }
    ui::BeginCard("displays", ICON_MONITOR_COG, "Resolution & virtual display",
                  "Changes last only while a guest is connected and are undone when they leave.");
    ui::BeginRows("displays");
    ui::Row("Let guests match resolution", "A guest can switch this display to their own screen's resolution and "
            "refresh rate for the session.", [&] { cfgui::Toggle(hostCfg_, "allow_match_resolution", true); });
    ui::Row("Use a virtual display", "While a guest is connected, a virtual monitor becomes the only screen, at the "
            "guest's resolution. Good for a PC with no monitor or with the monitor off, and the real monitors show "
            "nothing at all. Needs the free Virtual Display Driver.", [&] {
      if (virtualDisplayName_.empty()) {
        if (ui::Button(ICON_DOWNLOAD "  Get the driver", ui::Btn::Secondary, ImVec2(ui::ControlWidth(), 0)))
          OpenUrl(L"https://github.com/VirtualDrivers/Virtual-Display-Driver/releases");
      } else {
        cfgui::Toggle(hostCfg_, "virtual_display", false);
      }
    }, virtualDisplayName_.empty() ? "No virtual display driver found on this PC."
                                   : (ICON_CIRCLE_CHECK " Found: " + virtualDisplayName_).c_str());
    ui::EndRows();
    if (hostCfg_.GetBool("virtual_display", false) && !virtualDisplayName_.empty())
      ui::Callout(ui::Tone::Warn, ICON_INFO,
                  "If the monitors ever stay off after a session, press Win+P and pick Extend, or restart the PC.");
    ui::EndCard();
    ui::BeginCard("audio", ICON_VOLUME_2, "Audio & controllers");
    ui::BeginRows("audio");
    ui::Row("Stream audio", "Send what this PC is playing.", [&] { cfgui::Toggle(hostCfg_, "audio", true); });
    ui::Row("Mute this PC while streaming", "Silence these speakers during a session so sound isn't heard twice. The "
            "guest still hears everything.", [&] { cfgui::Toggle(hostCfg_, "mute_host_audio", true); });
    ui::Row("Virtual controllers", "Guests' gamepads appear here as Xbox 360 controllers. Needs the free ViGEmBus driver.",
            [&] {
              if (vigemOk_) {
                ui::Chip("Driver installed", P.good, ICON_CIRCLE_CHECK);
              } else if (ui::Button(ICON_DOWNLOAD "  Get ViGEmBus", ui::Btn::Secondary, ImVec2(ui::ControlWidth(), 0))) {
                OpenUrl(L"https://github.com/nefarius/ViGEmBus/releases");
              }
            });
    RefreshAudioLists();
    const std::string& cable = cableName_;
    const std::string micCur = hostCfg_.Get("mic_device", "auto");
    const bool micDummy = micCur.find("Steam Streaming Speakers") != std::string::npos;
    ui::Row("Guest microphone", "Plays the guest's microphone into a virtual microphone device, so apps on this PC "
            "(Discord, games) can use it. Works with \"Steam Streaming Microphone\" (comes with Steam Remote Play) "
            "or VB-CABLE's \"CABLE Input\". Automatic picks one of these.", [&] {
      const std::string autoLabel = cable.empty() ? "Automatic (none found)" : "Automatic (" + cable + ")";
      const float w = ui::ControlWidth();
      ImGui::SetNextItemWidth(w);
      if (ImGui::BeginCombo("##micdev", micCur == "auto" ? autoLabel.c_str() : micCur == "off" ? "Off" : micCur.c_str())) {
        if (ImGui::Selectable(autoLabel.c_str(), micCur == "auto")) { hostCfg_.Set("mic_device", "auto"); hostCfg_.Save(); }
        if (ImGui::Selectable("Off", micCur == "off")) { hostCfg_.Set("mic_device", "off"); hostCfg_.Save(); }
        for (auto& d : playbackList_)
          if (ImGui::Selectable(d.c_str(), d == micCur)) { hostCfg_.Set("mic_device", d); hostCfg_.Save(); }
        ImGui::EndCombo();
      }
      if (cable.empty() && ui::Button(ICON_DOWNLOAD "  Get VB-CABLE", ui::Btn::Secondary, ImVec2(w, 0)))
        OpenUrl(L"https://vb-audio.com/Cable/");
    }, micDummy ? (cable.empty() ? ICON_TRIANGLE_ALERT " \"Steam Streaming Speakers\" is a silent dummy output; apps won't hear the guest through it."
                                 : ICON_INFO " \"Steam Streaming Speakers\" is a silent dummy output, so the microphone device found above is used instead.")
                : cable.empty() ? "No virtual microphone device found on this PC yet." : nullptr);
    if (micDummy && !cable.empty()) {
      // Put the setting right so the list shows what is really used.
      hostCfg_.Set("mic_device", "auto");
      hostCfg_.Save();
    }
    ui::Row("Use it as the default microphone", "While a guest's microphone is on, the cable's recording end becomes "
            "this PC's default microphone, so games and chat apps pick it up by themselves. Your own default "
            "microphone is put back when the guest leaves.", [&] { cfgui::Toggle(hostCfg_, "mic_set_default", true); });
    ui::Row("Test the cable", "Plays a short two-note chime into the cable. Record from the cable's output in "
            "Windows' Sound settings (or your chat app's microphone test) and you should see or hear it.", [&] {
      if (ui::Button(ICON_VOLUME_2 "  Play test chime", ui::Btn::Secondary, ImVec2(ui::ControlWidth(), 0))) {
        std::string dev;
        micTestMsg_ = MicPlayer::TestTone(hostCfg_.Get("mic_device", "auto"), &dev)
                          ? "Playing into \"" + dev + "\"."
                          : dev.empty() ? "No virtual microphone device found (Steam Streaming Microphone or VB-CABLE)."
                                        : "Could not open \"" + dev + "\".";
      }
    }, micTestMsg_.empty() ? nullptr : micTestMsg_.c_str());
    ui::EndRows();
    ui::EndCard();
  } else if (hostTab_ == 3) {
    ui::BeginCard("privacy", ICON_EYE, "Privacy");
    ui::BeginRows("privacy");
    ui::Row("Privacy mode", "While a guest is connected, these monitors show black but the stream shows the desktop. "
            "The PC locks when the guest leaves.", [&] { cfgui::Toggle(hostCfg_, "privacy_mode", true); });
    ui::Row("Block local input", "In privacy mode, ignore this PC's keyboard and mouse. Ctrl+Alt+Del always works.",
            [&] { cfgui::Toggle(hostCfg_, "privacy_block_local_input", true); });
    ui::Row("Remote restart", "Let a connected guest restart this PC from the session menu. With Start with Windows on, "
            "hosting comes back by itself after the restart.", [&] { cfgui::Toggle(hostCfg_, "allow_remote_restart", true); });
    ui::Row("Lock when the guest leaves", "Always on with privacy mode.", [&] {
      if (hostCfg_.GetBool("privacy_mode", true)) {
        bool on = true;
        ImGui::BeginDisabled();
        ui::Toggle("lockfixed", &on);
        ImGui::EndDisabled();
      } else {
        cfgui::Toggle(hostCfg_, "lock_on_disconnect", true);
      }
    });
    ui::Row("Privacy message", "Text on the blacked-out monitors.",
            [&] { cfgui::TextField(hostCfg_, "privacy_message", "This computer is being used remotely."); });
    ui::Row("Idle kick (minutes)", "Disconnect a guest after this long without input. 0 is off, minimum 5.",
            [&] { cfgui::IntField(hostCfg_, "idle_kick_minutes", 0, 0, 1440); });
    ui::Row("Block daisy-chaining", "Don't let this PC connect to others while a guest is connected.",
            [&] { cfgui::Toggle(hostCfg_, "block_daisy_chaining", false); });
    ui::EndRows();
    ui::EndCard();
    ui::BeginCard("apps", ICON_APP_WINDOW, "Allowed apps",
                  "Limit what a guest can control. With this on, their keyboard and mouse only work in the programs "
                  "listed here; they still see the whole screen, but can't click or type anywhere else.");
    ui::BeginRows("appsrows");
    ui::Row("Only allow these apps", "Applies from the next connection. Ctrl+Alt+Del from the guest is switched off "
            "while this is on.", [&] { cfgui::Toggle(hostCfg_, "allowed_apps_on", false); });
    ui::EndRows();
    {
      std::vector<std::string> apps;
      const std::string list = hostCfg_.Get("allowed_apps");
      for (size_t a = 0; a < list.size();) {
        size_t b = list.find('|', a);
        if (b == std::string::npos) b = list.size();
        if (b > a) apps.push_back(list.substr(a, b - a));
        a = b + 1;
      }
      auto save = [&] {
        std::string out;
        for (const std::string& n : apps) out += (out.empty() ? "" : "|") + n;
        hostCfg_.Set("allowed_apps", out);
        hostCfg_.Save();
      };
      auto add = [&](std::string name) {
        for (char& c : name) c = (char)tolower((unsigned char)c);
        if (name.empty() || name.find('|') != std::string::npos) return;
        if (std::find(apps.begin(), apps.end(), name) == apps.end()) {
          apps.push_back(name);
          save();
        }
      };
      ImGui::Dummy(ImVec2(0, S(4)));
      if (apps.empty()) {
        ui::TextMuted(hostCfg_.GetBool("allowed_apps_on", false)
                          ? "The list is empty, so a guest can't control anything yet. Add a program below."
                          : "No programs added yet.");
      }
      int removeAt = -1;
      for (size_t i = 0; i < apps.size(); ++i) {
        ImGui::PushID((int)i);
        if (ui::IconButton(ICON_X, "Remove")) removeAt = (int)i;
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(apps[i].c_str());
        ImGui::PopID();
      }
      if (removeAt >= 0) {
        apps.erase(apps.begin() + removeAt);
        save();
      }
      ImGui::Dummy(ImVec2(0, S(4)));
      if (ui::Button(ICON_PLUS "  Add an open app")) {
        runningApps_ = AppsWithWindows();
        ImGui::OpenPopup("openapps");
      }
      if (ImGui::BeginPopup("openapps")) {
        if (runningApps_.empty()) ui::TextMuted("No other program has a window open.");
        for (const std::string& n : runningApps_)
          if (ImGui::Selectable(n.c_str())) add(n);
        ImGui::EndPopup();
      }
      ImGui::SameLine();
      if (ui::Button(ICON_FOLDER "  Browse...")) {
        wchar_t file[MAX_PATH] = L"";
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = GetActiveWindow();
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrFilter = L"Programs (*.exe)\0*.exe\0";
        ofn.lpstrTitle = L"Choose a program guests may control";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
          const wchar_t* base = wcsrchr(file, L'\\');
          add(Narrow(base ? base + 1 : file));
        }
      }
    }
    ui::EndCard();
    ui::BeginCard("sharing", ICON_UPLOAD, "Clipboard & files", "What a connected guest may exchange with this PC.");
    ui::BeginRows("sharing");
    ui::Row("Clipboard sync", "Text and pictures copied on either PC can be pasted on the other.",
            [&] { cfgui::Toggle(hostCfg_, "clipboard_sync", true); });
    ui::Row("File transfer", "Guests can send files to this PC. They are saved in Downloads.",
            [&] { cfgui::Toggle(hostCfg_, "file_transfer", true); });
    ui::Row("Transfer speed limit", "Keeps large files from slowing down the picture.", [&] {
      cfgui::Combo(hostCfg_, "transfer_mbps", {{"5", "5 Mbps"}, {"10", "10 Mbps"}, {"20", "20 Mbps"}, {"50", "50 Mbps"},
                   {"100", "100 Mbps"}}, "20");
    });
    ui::EndRows();
    ui::EndCard();
  } else if (hostTab_ == 4) {
    ui::BeginCard("net", ICON_NETWORK, "Network");
    ui::BeginRows("net");
    int used = hs.running ? hs.port : 0;
    std::string note = used ? "Currently using " + std::to_string(used) + "." : "Not hosting in this window.";
    ui::Row("Host start port", "First UDP port tried; the next free one (up to +9) is used if it's busy. Over Tailscale "
            "no port forwarding is needed.", [&] { cfgui::IntField(hostCfg_, "host_port", kDefaultHostPort, 0, 65525); },
            note.c_str());
    ui::Row("Congestion control", "How bitrate reacts to packet loss. Only change this if you have network problems.", [&] {
      cfgui::Combo(hostCfg_, "congestion", {{"relaxed", "Relaxed"}, {"aggressive", "Aggressive"},
                   {"off", "Off (fixed bitrate)"}}, "relaxed");
    });
    ui::Row("Loss recovery", "Sends extra repair packets so a lost packet is rebuilt instead of freezing the picture "
            "for a moment. Automatic adds 5% on a clean link and more when packets go missing.", [&] {
      cfgui::Combo(hostCfg_, "loss_recovery", {{"auto", "Automatic"}, {"off", "Off"}, {"10", "10% extra"},
                   {"20", "20% extra"}, {"30", "30% extra"}}, "auto");
    });
    ui::Row("Wake relay", "Lets your other devices ask this PC to wake a sleeping PC on the same home network "
            "(Wake-on-LAN). Only devices on your tailnet can ask.", [&] { cfgui::Toggle(hostCfg_, "wake_relay", true); });
    ui::EndRows();
    ui::EndCard();
    ui::Callout(ui::Tone::Info, ICON_INFO, "Settings on these tabs apply from the next connection.");
  } else {
    DrawWebAccessTab();
  }
  ImGui::EndDisabled();
}

// ---------------------------------------------------------------- Web access

// Restart whichever host is running so it picks up changed settings.
void App::ApplyHostChange() {
  if (ServiceInstalled()) {
    RestartService();
  } else if (host_.Running()) {
    StopHosting();
    StartHosting();
  }
}

static void DrawQr(const std::string& text, float size) {
  using qrcodegen::QrCode;
  QrCode qr = QrCode::encodeText(text.c_str(), QrCode::Ecc::MEDIUM);
  const int n = qr.getSize(), quiet = 2;
  const float cell = std::floor(size / (n + 2 * quiet));
  const float total = cell * (n + 2 * quiet);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, ImVec2(p.x + total, p.y + total), IM_COL32(255, 255, 255, 255), cell * 1.5f);
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x)
      if (qr.getModule(x, y)) {
        ImVec2 a(p.x + (x + quiet) * cell, p.y + (y + quiet) * cell);
        dl->AddRectFilled(a, ImVec2(a.x + cell, a.y + cell), IM_COL32(14, 16, 21, 255));
      }
  ImGui::Dummy(ImVec2(total, total));
}

static std::string FindTsUrl(const std::string& s) {
  size_t p = s.find("https://login.tailscale.com/");
  if (p == std::string::npos) return {};
  size_t e = s.find_first_of(" \r\n\t\"'", p);
  return s.substr(p, e == std::string::npos ? std::string::npos : e - p);
}

void App::DrawWebAccessTab() {
  const int port = hostCfg_.GetInt("web_port", 47880);
  const bool on = hostCfg_.GetBool("web_access", false);

  // Finish a background `tailscale serve` job.
  if (webJob_.valid() && webJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    std::string out = webJob_.get();
    webServeChecked_ = false;
    if (webJobEnabling_) {
      webEnableUrl_ = FindTsUrl(out);
      if (!webEnableUrl_.empty()) {
        webMsg_ = "Tailscale needs HTTPS certificates turned on for your tailnet first.";
        webMsgOk_ = false;
      } else if (out.find("rror") != std::string::npos || out.find("failed") != std::string::npos ||
                 out.find("not found") != std::string::npos) {
        webMsg_ = "tailscale serve said: " + out.substr(0, 300);
        webMsgOk_ = false;
      } else {
        webMsg_ = "Web access is on.";
        webMsgOk_ = true;
      }
    } else {
      webMsg_ = "Web access is off.";
      webMsgOk_ = true;
      webEnableUrl_.clear();
    }
  }
  const bool busy = webJob_.valid();
  if (!webServeChecked_ && !busy && ts_.cliFound) {
    std::string st;
    webServed_ = TailscaleCommand(L"serve status", &st, 4000) &&
                 st.find("127.0.0.1:" + std::to_string(port)) != std::string::npos;
    webServeChecked_ = true;
  }

  auto start = [this, port](bool enable) {
    webJobEnabling_ = enable;
    webMsg_ = enable ? "Publishing to your tailnet..." : "Turning web access off...";
    webMsgOk_ = true;
    const std::wstring args = enable ? L"serve --bg --https=443 http://127.0.0.1:" + std::to_wstring(port)
                                     : std::wstring(L"serve --https=443 off");
    webJob_ = std::async(std::launch::async, [args] {
      std::string out;
      if (!TailscaleCommand(args, &out, 25000)) out += "\n(Tailscale CLI not found)";
      return out;
    });
  };

  ui::BeginCard("web", ICON_SMARTPHONE, "Use this PC from a phone browser",
                "Open a link in Safari or Chrome on your phone or tablet to see and control this PC. Nothing to "
                "install besides Tailscale. Works only inside your tailnet, over HTTPS.");
  ui::BeginRows("web");
  ui::Row("Web access", "Serves the browser version on this PC and publishes it with Tailscale's HTTPS sharing.", [&] {
    bool v = on;
    ImGui::BeginDisabled(busy || !ts_.cliFound);
    if (ui::Toggle("web", &v)) {
      hostCfg_.SetBool("web_access", v);
      hostCfg_.Save();
      ApplyHostChange();
      start(v);
    }
    ImGui::EndDisabled();
  });
  ui::Row("Picture quality", "Bitrate for browser sessions. Phones on mobile data do best around 8-15 Mbps.", [&] {
    cfgui::Combo(hostCfg_, "web_bitrate_mbps", {{"5", "5 Mbps"}, {"10", "10 Mbps"}, {"20", "20 Mbps"},
                 {"30", "30 Mbps"}, {"50", "50 Mbps"}}, "20");
  });
  ui::Row("Local port", "Only this PC can reach it directly; Tailscale forwards HTTPS to it.", [&] {
    cfgui::IntField(hostCfg_, "web_port", 47880, 1025, 65535);
  });
  ui::EndRows();
  if (!ts_.cliFound) ui::Callout(ui::Tone::Warn, ICON_INFO, "Install and sign in to Tailscale to use web access.");
  if (!webEnableUrl_.empty() &&
      ui::Callout(ui::Tone::Warn, ICON_TRIANGLE_ALERT,
                  "Turn on HTTPS certificates for your tailnet, then switch web access off and on again.", "Open"))
    OpenUrl(Widen(webEnableUrl_).c_str());
  if (!webMsg_.empty())
    ui::TextColored(webMsgOk_ ? P.muted : P.bad, "%s%s", busy ? ICON_REFRESH_CW "  " : "", webMsg_.c_str());
  ui::EndCard();

  if (on && !ts_.dnsName.empty()) {
    const std::string url = "https://" + ts_.dnsName + "/";
    ui::BeginCard("link", ICON_LINK, "Your link",
                  webServed_ ? "Scan it with your phone's camera, or type the address."
                             : "Waiting for Tailscale to publish the page.");
    DrawQr(url, S(190));
    ImGui::SameLine(0, S(24));
    ImGui::BeginGroup();
    ImGui::PushFont(ui::fH2);
    ImGui::TextUnformatted(url.c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, S(6)));
    if (ui::Button(ICON_LINK "  Copy link")) ImGui::SetClipboardText(url.c_str());
    ImGui::SameLine();
    if (ui::Button(ICON_EXTERNAL_LINK "  Open here")) OpenUrl(Widen(url).c_str());
    ImGui::Dummy(ImVec2(0, S(10)));
    ImGui::PushFont(ui::fSmall);
    ui::TextMuted("1. Install Tailscale on the phone and sign in to the same account.");
    ui::TextMuted("2. Open the link and enter this PC's host password.");
    ui::TextMuted("3. Tip: Share > Add to Home Screen gives you a fullscreen app.");
    ImGui::PopFont();
    ImGui::EndGroup();
    ui::EndCard();
  }

  ui::BeginCard("webinfo", ICON_INFO, "Good to know");
  ImGui::PushFont(ui::fSmall);
  ImGui::PushTextWrapPos(0);
  ui::TextMuted("The browser version streams H.264 at up to 60 fps with sound. Touch works like a trackpad (tap to "
                "click, two fingers to scroll, long-press to right-click, pinch to zoom) and there's a keyboard "
                "button. Privacy mode works the same as with the desktop app. Only one guest can be connected at a "
                "time. Needs iOS 17+, Chrome 94+ on Android, or a recent desktop browser.");
  ImGui::PopTextWrapPos();
  ImGui::PopFont();
  ui::EndCard();
}

// ---------------------------------------------------------------- Updates / Activity

// Results of the background update checks (folder, GitHub), picked up once per frame.
void App::PollUpdateJobs() {
  using namespace std::chrono;
  if (folderChecking_ && folderCheck_.valid() && folderCheck_.wait_for(seconds(0)) == std::future_status::ready) {
    folderChecking_ = false;
    UpdateCandidate c = folderCheck_.get();
    if (c.valid && c.compare > 0) {
      update_ = c;
      updateMsg_.clear();
    } else {
      updateMsg_ = c.valid ? "The folder has nothing newer than version " LRD_VERSION_STRING "." : c.error;
    }
  }
  if (onlineChecking_ && onlineCheck_.valid() && onlineCheck_.wait_for(seconds(0)) == std::future_status::ready) {
    onlineChecking_ = false;
    online_ = onlineCheck_.get();
    if (!online_.error.empty()) onlineMsg_ = online_.error;
    else if (CompareVersions(online_.version, CurrentVersion()) > 0)
      onlineMsg_ = "Version " + online_.version + " is available.";
    else {
      onlineMsg_ = "You have the latest version (" LRD_VERSION_STRING ").";
      online_.url.clear();
    }
  }
  if (onlineDownloading_ && onlineDownload_.valid() && onlineDownload_.wait_for(seconds(0)) == std::future_status::ready) {
    onlineDownloading_ = false;
    UpdateCandidate c = onlineDownload_.get();
    if (c.valid) {
      update_ = c;
      onlineMsg_.clear();
      online_.url.clear();
      updTab_ = 0;  // show it with the Install button
    } else {
      onlineMsg_ = "Download failed: " + c.error;
    }
  }
}

void App::DrawUpdates() {
  ui::PageHeader(ICON_DOWNLOAD, "Updates", "Install a new version from a file, a folder, or the project's GitHub releases.");
  const bool avail = update_.valid && update_.compare > 0;
  ui::Segmented("tabs", {"Install", "Where to look", "Roll back", "What's new", "This PC"}, updTab_, {avail, false, false, false, false});
  if (updTab_ == 3) {
    ui::BeginCard("log", ICON_HISTORY, "What's new", "Changes in each version, newest first.");
    DrawChangelog("", true);
    ui::EndCard();
    return;
  }
  if (updTab_ == 4) {
    const bool installed = IsInstalled();
    ui::BeginCard("setup", ICON_PACKAGE, installed ? "Installed on this PC" : "Running from its own folder",
                  installed ? "LuniRemoteDesk is installed in Program Files, with a Start menu entry. It is listed under "
                              "Installed apps in Windows Settings."
                            : "The app works fine like this. Installing copies it to Program Files, adds a Start menu "
                              "entry and lists it under Installed apps in Windows Settings. Your settings, the "
                              "background service and start-with-Windows carry over.");
    if (!installed) {
      ImGui::BeginDisabled(streaming_ || host_.GuestConnected());
      if (ui::Button(ICON_DOWNLOAD "  Install on this PC", ui::Btn::Primary)) {
        StopHosting();
        ReleaseHostRole();
        if (RunElevated(L"--install")) quit_ = true;
      }
      ImGui::EndDisabled();
    }
    ui::EndCard();
    ui::BeginCard("remove", ICON_TRIANGLE_ALERT, "Uninstall",
                  "Stops hosting and removes everything LuniRemoteDesk set up in Windows: the background service, "
                  "start-with-Windows, the firewall rule and the Start menu entry. You are asked whether to keep your "
                  "settings.");
    if (ui::Button("Uninstall LuniRemoteDesk...")) RunElevated(L"--uninstall");
    ui::EndCard();
    return;
  }
  if (updTab_ == 0) {
    if (justUpdated_) ui::Callout(ui::Tone::Good, ICON_CIRCLE_CHECK, "Update installed. You're on the new version.");
    ui::BeginCard("inst", ICON_PACKAGE, "Version " LRD_VERSION_STRING " installed",
                  "Pick a LuniRemoteDesk .exe or release .zip, or drag it onto this window. Settings are kept, and the "
                  "previous version is saved so you can roll back.");
    if (ui::Button(ICON_FOLDER "  Choose update file...", ui::Btn::Primary)) {
      std::wstring f = PickUpdateFile();
      if (!f.empty()) InspectUpdateFile(f);
    }
    ui::EndCard();
    if (update_.valid) {
      ui::BeginCard("cand", ICON_DOWNLOAD, ("Version " + update_.version).c_str(), Narrow(update_.sourcePath).c_str());
      if (update_.compare > 0) ui::Chip("Newer", P.good);
      else if (update_.compare == 0) ui::Chip("Same version", P.muted);
      else ui::Chip("Older (downgrade)", P.warn);
      if (streaming_ || host_.GuestConnected()) ui::TextColored(P.warn, "Installing ends the current remote session.");
      bool allowed = update_.compare > 0 || allowDowngrade_;
      if (update_.compare <= 0) ImGui::Checkbox("Install anyway", &allowDowngrade_);
      ImGui::BeginDisabled(!allowed);
      if (ui::Button(ICON_DOWNLOAD "  Install and restart", ui::Btn::Primary)) InstallUpdate(false);
      ImGui::EndDisabled();
      ImGui::SameLine();
      if (ui::Button("Cancel")) update_ = UpdateCandidate{};
      ui::EndCard();
    }
    if (!updateMsg_.empty()) ui::Callout(ui::Tone::Warn, ICON_INFO, updateMsg_.c_str());
  } else if (updTab_ == 1) {
    ui::BeginCard("folder", ICON_FOLDER, "Update folder",
                  "A folder on this PC or a network share (like \\\\NAS\\apps\\LuniRemoteDesk) where you drop new builds. "
                  "The newest one found is offered here.");
    ui::BeginRows("folder");
    ui::Row("Folder", nullptr, [&] { cfgui::TextField(clientCfg_, "update_folder", "C:\\Updates\\LuniRemoteDesk"); });
    ui::Row("Check at startup", "Look for a newer build every time LuniRemoteDesk starts.",
            [&] { cfgui::Toggle(clientCfg_, "update_check_startup", true); });
    ui::EndRows();
    ImGui::BeginDisabled(folderChecking_);
    if (ui::Button(folderChecking_ ? ICON_REFRESH_CW "  Checking..." : ICON_SEARCH "  Check now")) CheckUpdateFolder();
    ImGui::EndDisabled();
    if (!updateMsg_.empty()) ui::TextMuted("%s", updateMsg_.c_str());
    ui::EndCard();
    ui::BeginCard("online", ICON_DOWNLOAD, "GitHub releases",
                  "Looks at the latest release of the project on GitHub and downloads its Windows .zip. Nothing is "
                  "installed until you press Install.");
    ui::BeginRows("online");
    ui::Row("Repository", "As owner/name. Leave blank to use the one built into this version, if any.",
            [&] { cfgui::TextField(clientCfg_, "update_repo", LRD_GITHUB_REPO[0] ? LRD_GITHUB_REPO : "owner/LuniRemoteDesk"); });
    ui::EndRows();
    ImGui::BeginDisabled(onlineChecking_ || onlineDownloading_);
    if (ui::Button(onlineChecking_ ? ICON_REFRESH_CW "  Checking..." : ICON_SEARCH "  Check GitHub now")) CheckOnline();
    if (!online_.url.empty() && online_.error.empty()) {
      ImGui::SameLine();
      if (ui::Button((ICON_DOWNLOAD "  Download " + online_.version).c_str(), ui::Btn::Primary)) DownloadOnline();
    }
    ImGui::EndDisabled();
    if (!onlineMsg_.empty()) ui::TextMuted("%s", onlineMsg_.c_str());
    ui::EndCard();
  } else {
    std::string oldVersion;
    if (CanRollback(&oldVersion)) {
      ui::BeginCard("rb", ICON_ROTATE_CCW, ("Version " + oldVersion + " is kept").c_str(),
                    "Switch back to the version you had before the last update.");
      if (ui::Button((ICON_ROTATE_CCW "  Roll back to " + oldVersion).c_str())) InstallUpdate(true);
    } else {
      ui::BeginCard("rb", ICON_ROTATE_CCW, "Nothing to roll back to yet",
                    "The previous version is kept automatically after your next update.");
    }
    ui::EndCard();
  }
}

std::vector<std::string> ReadLogTail(const std::string& path, size_t maxBytes) {
  std::vector<std::string> lines;
  FILE* f = _wfopen(Widen(path).c_str(), L"rb");
  if (!f) return lines;
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  long from = size > (long)maxBytes ? size - (long)maxBytes : 0;
  fseek(f, from, SEEK_SET);
  std::string data(size - from, '\0');
  data.resize(fread(data.data(), 1, data.size(), f));
  fclose(f);
  size_t start = from ? data.find('\n') + 1 : 0;
  while (start < data.size()) {
    size_t nl = data.find('\n', start);
    std::string l = data.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    lines.push_back(l);
    if (nl == std::string::npos) break;
    start = nl + 1;
  }
  return lines;
}

void App::DrawLog() {
  ui::PageHeader(ICON_ACTIVITY, "Activity", "What LuniRemoteDesk has been doing, for troubleshooting.");
  std::vector<std::string> tabs = {"This app"};
  if (serviceInstalled_) tabs.push_back("Host service");
  tabs.push_back("Sessions");
  tabs.push_back("Self-test");
  if (logTab_ >= (int)tabs.size()) logTab_ = 0;
  ui::Segmented("tabs", tabs, logTab_);
  if (logTab_ == (int)tabs.size() - 2) {
    std::string hist = hostCfg_.Path();
    hist = hist.substr(0, hist.find_last_of("\\/") + 1) + "sessions.log";
    ui::BeginCard("sessions", ICON_HISTORY, "Who connected to this PC",
                  "Every remote session: when it started, which device it was, how long it lasted and how it ended. Newest first.");
    ui::BeginRows("sessions");
    ui::Row("Tell me when someone connects", "A Windows notification the moment a remote session starts.",
            [&] { cfgui::Toggle(hostCfg_, "notify_connect", true); });
    ui::EndRows();
    ui::EndCard();
    const std::vector<std::string> lines = ReadLogTail(hist);
    ImGui::PushFont(ui::fSmall);
    if (lines.empty()) ui::TextMuted("Nobody has connected yet.");
    for (size_t i = lines.size(); i-- > 0;)
      ui::TextColored(lines[i].find("| connected |") != std::string::npos ? P.good : P.text, "%s", lines[i].c_str());
    ImGui::PopFont();
    return;
  }
  if (logTab_ == (int)tabs.size() - 1) {
    ui::BeginCard("selftest", ICON_ACTIVITY, "Self-test",
                  "This PC hosts and connects to itself for about a minute: once per video encoder, and twice with "
                  "packets deliberately dropped. It uses separate settings, so your hosting, privacy mode and sound "
                  "are not touched. Attach the result when you report a problem.");
    const std::vector<std::string> rep = ReadLogTail(SelfTestReportPath());
    bool running = false;
    for (auto& l : rep) running |= l.find("RUNNING...") != std::string::npos;
    for (auto& l : rep) running &= l.find("FINISHED.") == std::string::npos;
    if (selfTestStartedUs_ && NowUs() - selfTestStartedUs_ > 180'000'000ull) running = false;  // it died: allow another run
    ImGui::BeginDisabled(running || streaming_);
    if (ui::Button(running ? ICON_REFRESH_CW "  Running..." : ICON_PLAY "  Run self-test", ui::Btn::Primary)) {
      wchar_t exe[MAX_PATH];
      GetModuleFileNameW(nullptr, exe, MAX_PATH);
      std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --self-test";
      STARTUPINFOW si{sizeof(si)};
      PROCESS_INFORMATION pi{};
      if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        selfTestStartedUs_ = NowUs();
      }
    }
    ImGui::EndDisabled();
    ui::EndCard();
    ImGui::PushFont(ui::fSmall);
    for (auto& l : rep) {
      const bool bad = l.find("FAIL") != std::string::npos, good = l.find("PASS") != std::string::npos;
      ui::TextColored(bad ? P.bad : good ? P.good : P.text, "%s", l.c_str());
    }
    ImGui::PopFont();
    return;
  }
  std::vector<std::string> lines = logTab_ == 0 ? LogTail(400) : ReadLogTail(ProgramDataDir() + "\\host.log");
  ImGui::PushFont(ui::fSmall);
  ui::TextMuted(ICON_FILE_TEXT "  %s", logTab_ == 0 ? (AppDataDir() + "\\luniremotedesk.log").c_str()
                                                    : (ProgramDataDir() + "\\host.log").c_str());
  ImGui::PopFont();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(18), S(14)));
  ImGui::BeginChild("log", ImVec2(0, ImGui::GetContentRegionAvail().y - S(4)),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PushFont(ui::fSmall);
  for (auto& l : lines) {
    bool bad = l.find("fail") != std::string::npos || l.find("refused") != std::string::npos ||
               l.find("wrong") != std::string::npos || l.find("Could not") != std::string::npos;
    if (l.size() > 13 && l[2] == ':' && l[5] == ':') {
      ui::TextMuted("%.12s", l.c_str());
      ImGui::SameLine();
      ui::TextColored(bad ? P.bad : P.text, "%s", l.c_str() + 13);
    } else {
      ui::TextColored(bad ? P.bad : P.text, "%s", l.c_str());
    }
  }
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20) ImGui::SetScrollHereY(1.0f);
  ImGui::PopFont();
  ImGui::EndChild();
  ImGui::PopStyleVar();
}

// ---------------------------------------------------------------- in-stream UI

static void BeginFloating(const char* id, ImVec2 pos, ImVec2 pivot, float alpha, bool inputs = true, float rounding = 16) {
  ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(rounding));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(20), S(16)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(P.surface.x, P.surface.y, P.surface.z, alpha));
  ImGui::Begin(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
                                (inputs ? 0 : ImGuiWindowFlags_NoInputs) | ImGuiWindowFlags_NoFocusOnAppearing);
}

static void EndFloating() {
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
}

void App::DrawConnecting() {
  ImGuiIO& io = ImGui::GetIO();
  BeginFloating("##connecting", ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), ImVec2(0.5f, 0.5f), 0.98f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float r = S(14), tt = (float)ImGui::GetTime();
  for (int i = 0; i < 12; ++i) {  // spinner
    float a = tt * 6.f + i * (6.2832f / 12);
    float alpha = 0.15f + 0.85f * (float)((i + (int)(tt * 12)) % 12) / 11.f;
    dl->AddCircleFilled(ImVec2(p.x + r + cosf(a) * r, p.y + r + sinf(a) * r), S(2.4f), ui::Col(P.accent, alpha));
  }
  ImGui::Dummy(ImVec2(r * 2, r * 2));
  ImGui::SameLine(0, S(16));
  ImGui::BeginGroup();
  ImGui::PushFont(ui::fMedium);
  if (reconnecting_) {
    ImGui::Text("Reconnecting to %s...", connectedHost_.c_str());
    ImGui::PopFont();
    const int left = (int)((reconnectUntilUs_ > NowUs() ? reconnectUntilUs_ - NowUs() : 0) / 1'000'000ull);
    ui::TextMuted("The connection was lost for 30 seconds. Attempt %d, trying for %d more seconds.", reconnectTries_, left);
  } else {
    ImGui::TextUnformatted(client_.Message().c_str());
    ImGui::PopFont();
    ui::TextMuted("Ctrl+Shift+M opens the menu once you're connected.");
  }
  ImGui::EndGroup();
  ImGui::Dummy(ImVec2(0, S(4)));
  if (ui::Button("Cancel", ui::Btn::Secondary, ImVec2(-FLT_MIN, 0))) Disconnect();
  EndFloating();
}

void App::DrawOverlay() {
  ImGuiIO& io = ImGui::GetIO();
  ClientStats s = client_.Stats();
  BeginFloating("##overlay", ImVec2(io.DisplaySize.x / 2, S(28)), ImVec2(0.5f, 0), 0.95f);
  ImGui::AlignTextToFramePadding();
  ImGui::PushFont(ui::fMedium);
  ImGui::Text(ICON_MONITOR "  %s", s.hostName.c_str());
  ImGui::PopFont();
  const bool goodRtt = s.rttMs < 25, goodLoss = s.lossPct < 1;
  ImGui::SameLine();
  ui::Chip((std::to_string((int)(s.fps + 0.5)) + " fps").c_str(), P.good);
  ImGui::SameLine();
  char buf[64];
  snprintf(buf, sizeof(buf), "%.1f ms", s.rttMs);
  ui::Chip(buf, goodRtt ? P.good : P.warn);
  ImGui::SameLine();
  snprintf(buf, sizeof(buf), "%.0f / %d Mbps", s.mbps, s.bitrateKbps / 1000);
  ui::Chip(buf, P.accent);
  ImGui::PushFont(ui::fSmall);
  ui::TextMuted("%d\xc3\x97%d  \xc2\xb7  %s  \xc2\xb7  decode %.1f ms  \xc2\xb7  loss %.1f%%", s.width, s.height,
                s.decoder.c_str(), s.decodeMs, s.lossPct);
  ImGui::PopFont();
  if (s.chroma444) {
    ImGui::SameLine();
    ui::Chip("4:4:4", P.good);
  }
  if (linkPath_ == "direct") {
    ImGui::SameLine();
    ui::Chip("Direct", P.good, ICON_ZAP);
  } else if (linkPath_ == "relay") {
    ImGui::SameLine();
    ui::Chip("Relayed", P.warn, ICON_TRIANGLE_ALERT);
    ImGui::PushFont(ui::fSmall);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + S(620));
    ui::TextColored(P.warn, "Tailscale could not connect the two PCs directly, so everything goes through a relay server. "
                    "That limits speed and loses packets. It usually clears up when one side's router allows UDP "
                    "(UPnP on, or UDP port 41641 open), or when both PCs are on the same network. Lowering the "
                    "bandwidth limit to 10-20 Mbps helps meanwhile.");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
  }
  if (!goodLoss && s.bitrateKbps > 0)
    ui::TextColored(P.warn, ICON_TRIANGLE_ALERT "  Packet loss is lowering the bitrate. Wired Ethernet gives a sharper picture.");
  if (s.framesRecovered) {
    ImGui::PushFont(ui::fSmall);
    ui::TextMuted("%llu frames repaired by loss recovery (%d%% extra packets)", (unsigned long long)s.framesRecovered,
                  s.fecPct);
    ImGui::PopFont();
  }
  ImGui::Dummy(ImVec2(0, S(2)));
  if (ui::Button(fullscreen_ ? ICON_MINIMIZE_2 "  Window" : ICON_MAXIMIZE_2 "  Fullscreen")) SetFullscreen(!fullscreen_);
  ImGui::SameLine();
  if (ui::Button(ICON_KEYBOARD "  Immersive", immersive_ ? ui::Btn::Primary : ui::Btn::Secondary)) SetImmersive(!immersive_);
  ImGui::SameLine();
  if (ui::Button(ICON_MOUSE "  Game mouse", relativeMouse_ ? ui::Btn::Primary : ui::Btn::Secondary))
    relativeMouse_ = !relativeMouse_;
  ImGui::SameLine();
  if (ui::Button(ICON_GAUGE "  Stats", hud_ ? ui::Btn::Primary : ui::Btn::Secondary)) {
    hud_ = !hud_;
    clientCfg_.SetBool("show_stats", hud_);
    clientCfg_.Save();
  }
  // Second row: things you send to the host.
  const bool micOn = mic_.Active() && !mic_.Muted();
  if (ui::Button(micOn ? ICON_MIC "  Microphone on" : ICON_MIC "  Microphone off",
                 micOn ? ui::Btn::Primary : ui::Btn::Secondary)) {
    ToggleMic();
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!client_.HostAllowsFiles());
  if (ui::Button(ICON_UPLOAD "  Send file")) PickAndSendFile();
  ImGui::EndDisabled();
  if (client_.HostDisplays() > 1) {
    // The host has several monitors: pick which one to see (Ctrl+Shift+D steps through them).
    ImGui::SameLine();
    for (int i = 0; i < client_.HostDisplays() && i < 6; ++i) {
      if (i) ImGui::SameLine(0, S(4));
      char label[48];
      snprintf(label, sizeof(label), ICON_MONITOR "  %d", i + 1);
      if (ui::Button(label, client_.HostDisplay() == i ? ui::Btn::Primary : ui::Btn::Secondary)) client_.SelectDisplay(i);
    }
  }
  ImGui::SameLine();
  if (ui::Button(ICON_LOG_OUT "  Disconnect", ui::Btn::Danger)) Disconnect();
  // Things that can't be done with the keyboard from afar.
  if (ui::Button(ICON_KEY_ROUND "  Ctrl+Alt+Del")) {
    client_.SendCtrlAltDel();
    Log("Ctrl+Alt+Del sent to the host (menu button)");
    Toast("Ctrl+Alt+Del sent to the host", 2500);
    SetOverlay(false);
  }
  ImGui::SameLine();
  if (ui::Button(ICON_MONITOR "  Screenshot")) {
    shotPending_ = true;
    SetOverlay(false);
  }
  ImGui::SameLine();
  if (ui::Button(client_.Recording() ? ICON_CIRCLE_CHECK "  Stop recording" : ICON_MONITOR_PLAY "  Record video",
                 client_.Recording() ? ui::Btn::Danger : ui::Btn::Secondary)) {
    ToggleRecording();
    SetOverlay(false);
  }
  ImGui::SameLine();
  {
    const bool armed = restartArmedUs_ && NowUs() - restartArmedUs_ < 5'000'000ull;
    if (ui::Button(armed ? ICON_POWER "  Click again to restart the host" : ICON_POWER "  Restart host", armed ? ui::Btn::Danger : ui::Btn::Secondary)) {
      if (armed) {
        client_.RestartHost();
        restartPending_ = true;
        restartArmedUs_ = 0;
        SetOverlay(false);
        Toast("The host is restarting. This window reconnects by itself when it is back (a few minutes).", 15000);
      } else {
        restartArmedUs_ = NowUs();
      }
    }
  }
  if (micOn) {
    // Step by step, so it's clear where the sound stops if something is wrong.
    ImGui::PushFont(ui::fSmall);
    ImGui::AlignTextToFramePadding();
    ui::TextMuted("This PC's microphone");
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, P.good);
    ImGui::ProgressBar(std::min(1.f, mic_.Level() * 1.6f), ImVec2(S(160), S(6)), "");
    ImGui::PopStyleColor();
    const std::string hostDev = client_.HostMicDevice(), hostAs = client_.HostMicAs();
    if (hostDev.empty())
      ui::TextColored(P.warn, ICON_TRIANGLE_ALERT "  The host has no virtual microphone device (Steam Streaming Microphone or VB-CABLE) to play your voice into.");
    else if (!client_.HostHearsMic())
      ui::TextMuted("Waiting for the host to confirm that it hears you... (speak to move the bar)");
    else if (!hostAs.empty())
      ui::TextColored(P.good, ICON_CIRCLE_CHECK "  The host hears you. Apps there get your voice from \"%s\", now its default microphone.",
                      hostAs.c_str());
    else
      ui::TextColored(P.good, ICON_CIRCLE_CHECK "  The host hears you and plays it into \"%s\". In the app on the host, pick the "
                      "cable's output as the microphone.", hostDev.c_str());
    ImGui::PopFont();
  } else if (mic_.Muted() || !mic_.Active()) {
    if (clientCfg_.GetBool("microphone", false) && !mic_.Active()) {
      ImGui::PushFont(ui::fSmall);
      ui::TextColored(P.warn, ICON_TRIANGLE_ALERT "  No microphone could be opened on this PC. Check Windows Settings > Privacy > "
                      "Microphone (allow desktop apps).");
      ImGui::PopFont();
    }
  }
  FileProgress fp = client_.Progress();
  if (fp.active && fp.total) {
    ImGui::ProgressBar((float)((double)fp.sent / (double)fp.total), ImVec2(S(260), S(6)), "");
    ImGui::SameLine();
    ImGui::PushFont(ui::fSmall);
    ui::TextMuted("Sending %s", fp.name.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    if (ui::Button(ICON_X "  Cancel")) client_.CancelFiles();
  }
  ImGui::PushFont(ui::fSmall);
  ui::TextMuted("Ctrl+Shift+  M menu  \xc2\xb7  F fullscreen  \xc2\xb7  I immersive  \xc2\xb7  R game mouse  \xc2\xb7  "
                "S stats  \xc2\xb7  Q disconnect");
  ImGui::PopFont();
  EndFloating();
}

void App::DrawHud() {
  ClientStats s = client_.Stats();
  ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - S(16), S(16)), 0, ImVec2(1, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(20));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14), S(7)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.08f, 0.72f));
  ImGui::Begin("##hud", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
                                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
  ImGui::PushFont(ui::fSmall);
  const bool bad = s.lossPct > 2 || s.rttMs > 40;
  ImGui::PushStyleColor(ImGuiCol_Text, bad ? ImVec4(1, 0.75f, 0.4f, 1) : ImVec4(1, 1, 1, 0.92f));
  ImGui::Text(ICON_GAUGE " %.0f fps   " ICON_ACTIVITY " %.0f / %d Mbps   " ICON_ZAP " %.1f ms   " ICON_CPU
              " %.1f ms   loss %.1f%%", s.fps, s.mbps, s.bitrateKbps / 1000, s.rttMs, s.decodeMs, s.lossPct);
  ImGui::PopStyleColor();
  ImGui::PopFont();
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
}

// The toolbar at the top of the stream. It appears when the pointer touches
// the middle of the top edge, and for a few seconds after connecting.
void App::DrawSessionBar() {
  ImGuiIO& io = ImGui::GetIO();
  const uint64_t now = NowUs();
  if (!barHot_ && now >= barUntilUs_) return;
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, S(6)), 0, ImVec2(0.5f, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(16));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(12), S(6)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(4), S(4)));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(P.surface.x, P.surface.y, P.surface.z, 0.96f));
  ImGui::Begin("##sessionbar", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
                                            ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
  ClientStats s = client_.Stats();
  ImGui::AlignTextToFramePadding();
  ImGui::PushFont(ui::fMedium);
  ImGui::Text(ICON_MONITOR "  %s", s.hostName.empty() ? connectedHost_.c_str() : s.hostName.c_str());
  ImGui::PopFont();
  ImGui::SameLine(0, S(14));
  const bool micOn = mic_.Active() && !mic_.Muted();
  if (ui::IconButton(ICON_MIC, micOn ? "Microphone is on. Click to mute." : "Send my microphone to the host",
                     micOn ? ui::Btn::Primary : ui::Btn::Ghost))
    ToggleMic();
  ImGui::SameLine();
  ImGui::BeginDisabled(!client_.HostAllowsFiles());
  if (ui::IconButton(ICON_UPLOAD, "Send a file to the host's Downloads folder")) PickAndSendFile();
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ui::IconButton(fullscreen_ ? ICON_MINIMIZE_2 : ICON_MAXIMIZE_2, fullscreen_ ? "Leave fullscreen" : "Fullscreen"))
    SetFullscreen(!fullscreen_);
  ImGui::SameLine();
  if (ui::IconButton(ICON_GAUGE, hud_ ? "Hide the performance numbers" : "Show fps, bitrate and latency",
                     hud_ ? ui::Btn::Primary : ui::Btn::Ghost)) {
    hud_ = !hud_;
    clientCfg_.SetBool("show_stats", hud_);
    clientCfg_.Save();
  }
  ImGui::SameLine();
  if (ui::IconButton(ICON_GAMEPAD_2, immersive_ ? "Immersive mode is on (Alt+Tab and the Windows key go to the host)"
                                                : "Immersive mode: fullscreen, and Alt+Tab goes to the host",
                     immersive_ ? ui::Btn::Primary : ui::Btn::Ghost))
    SetImmersive(!immersive_);
  ImGui::SameLine();
  if (ui::IconButton(ICON_SLIDERS_HORIZONTAL, "More: full menu and details (Ctrl+Shift+M)")) SetOverlay(true);
  ImGui::SameLine(0, S(12));
  bool disconnect = ui::IconButton(ICON_LOG_OUT, "Disconnect", ui::Btn::Danger);
  // Hot while the pointer is on the bar (with a small margin so it doesn't flicker at the edge).
  const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize(), m = io.MousePos;
  barHot_ = m.x >= wp.x - S(8) && m.x <= wp.x + ws.x + S(8) && m.y >= 0 && m.y <= wp.y + ws.y + S(10);
  if (barHot_) barUntilUs_ = now + 900'000ull;
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(4);
  if (disconnect) Disconnect();
}

// A small warning icon while the connection is unstable. The session is kept;
// after a few seconds without contact it also counts up to the 30 second limit.
void App::DrawLinkBadge() {
  ImGuiIO& io = ImGui::GetIO();
  const int silentS = client_.SilenceMs() / 1000;
  const float pulse = 0.65f + 0.35f * sinf((float)ImGui::GetTime() * 5.f);
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - S(16), hud_ ? S(56) : S(16)), 0, ImVec2(1, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(18));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10), S(7)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.08f, 0.78f));
  ImGui::Begin("##link", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
                                      ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
  const ImVec4 col = silentS >= 3 ? ImVec4(1.f, 0.42f, 0.42f, pulse) : ImVec4(1.f, 0.76f, 0.35f, pulse);
  ImGui::PushStyleColor(ImGuiCol_Text, col);
  if (silentS >= 3) {
    ImGui::PushFont(ui::fSmall);
    ImGui::Text(ICON_WIFI "  %d s", silentS);
    ImGui::PopFont();
  } else {
    ImGui::TextUnformatted(ICON_WIFI);
  }
  ImGui::PopStyleColor();
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
}

void App::DrawUi() {
  PollUpdateJobs();
  if (streaming_ && client_.Recording()) {
    // A small red "recording" mark in the corner for as long as the video is being saved.
    const double secs = client_.RecordingSeconds();
    char b[48];
    snprintf(b, sizeof(b), "REC  %d:%02d", (int)secs / 60, (int)secs % 60);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 p(S(18), S(14));
    const ImVec2 ts = ui::fSmall->CalcTextSizeA(ui::fSmall->FontSize, FLT_MAX, 0, b);
    dl->AddRectFilled(ImVec2(p.x - S(8), p.y - S(5)), ImVec2(p.x + S(20) + ts.x + S(8), p.y + ts.y + S(5)), IM_COL32(0, 0, 0, 150), S(8));
    dl->AddCircleFilled(ImVec2(p.x + S(5), p.y + ts.y / 2), S(5), IM_COL32(235, 64, 64, 255));
    dl->AddText(ui::fSmall, ui::fSmall->FontSize, ImVec2(p.x + S(18), p.y), IM_COL32(255, 255, 255, 235), b);
  } else if (streaming_ && !client_.RecordingError().empty() && !recErrorShown_) {
    recErrorShown_ = true;
    Toast(client_.RecordingError(), 6000);
  }
  ImGuiIO& io = ImGui::GetIO();
  if (streaming_) {
    if (client_.State() == ClientState::Connecting) DrawConnecting();
    else if (overlay_) DrawOverlay();
    else if (NowUs() < toastUntilUs_) {
      ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, S(20)), 0, ImVec2(0.5f, 0));
      ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(20));
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(16), S(8)));
      ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.08f, 0.8f));
      ImGui::Begin("##toast", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration |
                                           ImGuiWindowFlags_NoInputs);
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 0.95f));
      ImGui::TextUnformatted(toast_.c_str());
      ImGui::PopStyleColor();
      ImGui::End();
      ImGui::PopStyleColor();
      ImGui::PopStyleVar(2);
    }
    if (hud_ && !overlay_ && client_.State() == ClientState::Streaming) DrawHud();
    if (linkUnstable_ && !overlay_ && client_.State() == ClientState::Streaming) DrawLinkBadge();
    if (!overlay_ && !relativeMouse_ && client_.State() == ClientState::Streaming &&
        clientCfg_.GetBool("session_bar", true))
      DrawSessionBar();
    else
      barHot_ = false;
    return;
  }

  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  DrawSidebar();
  ImGui::SetCursorPos(ImVec2(S(kSidebarW), 0));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, P.bg);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(36), S(30)));
  ImGui::BeginChild("content", ImVec2(io.DisplaySize.x - S(kSidebarW), io.DisplaySize.y),
                    ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, P.surface);
  // Keep lines readable on very wide windows.
  const float maxW = S(1180);
  const float avail = ImGui::GetContentRegionAvail().x;
  ImGui::PushItemWidth(-FLT_MIN);
  const bool narrow = avail > maxW && page_ != Page::Log;  // the log fills the height
  if (narrow) {
    ImGui::BeginChild("narrow", ImVec2(maxW, 0), ImGuiChildFlags_AutoResizeY,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
  }
  switch (page_) {
    case Page::Computers: DrawComputers(); break;
    case Page::ClientSettings: DrawClientSettings(); break;
    case Page::HostSettings: DrawHostSettings(); break;
    case Page::Updates: DrawUpdates(); break;
    case Page::Log: DrawLog(); break;
    case Page::Tutorial: DrawTutorial(); break;
  }
  if (narrow) ImGui::EndChild();
  ImGui::PopItemWidth();
  ImGui::PopStyleColor();
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  ImGui::End();
  DrawWhatsNew();  // once after each update
}

}  // namespace td
