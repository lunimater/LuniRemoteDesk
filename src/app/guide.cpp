// The Tutorial page and the "What's new" changelog (shown once after each update).
#include <imgui.h>

#include <cstdio>
#include <cstring>

#include "../common/firewall.h"
#include "../host/virtual_gamepads.h"
#include "../version.h"
#include "app.h"
#include "ui/icons.h"
#include "ui/ui_kit.h"

namespace td {

using ui::P;
using ui::S;

// ---------------------------------------------------------------- changelog

namespace {
struct Release {
  const char* version;  // compared numerically
  const char* title;
  std::vector<const char*> items;
};

// Newest first. Add a block here with every release.
const std::vector<Release>& Releases() {
  static const std::vector<Release> list = {
      {"0.9.30", "No more flicker when the PC can't keep up",
       {"Fixed: with Sharp text (4:4:4), and sometimes without it, the picture flickered whenever a lot changed on screen. The connecting PC was falling behind, throwing frames away and asking for a fresh full picture again and again.",
        "It now catches up quietly by not showing some frames while others are waiting, instead of starting over.",
        "If it still can't keep up at more than 60 fps, the session drops to 60 fps by itself, with a short message.",
        "Coloured smears in dark areas: these were the fresh full pictures themselves, which arrive coarse and take a moment to sharpen. There are now far fewer of them, and above 60 fps each one gets a fairer share of data.",
        "Install on both PCs."}},
      {"0.9.29", "Squeezed picture with wrong colours",
       {"Fixed: when a session changed from 10-bit to 8-bit colour while running (for example after signing in on the lock screen), the picture could show up squeezed into the left half of the window with green and purple colours. The picture is now set up again whenever the colour depth changes.",
        "Install on the PC you connect from. The host does not need the update."}},
      {"0.9.28", "10-bit stays on",
       {"Fixed: 0.9.27 switched 10-bit colour off in the first second of every session, mistaking the normal start-up moment for a slow PC. It is now only switched off when the PC really falls behind during the session.",
        "Install on both PCs (the fix is on the connecting side)."}},
      {"0.9.27", "Picture no longer pulses blurry",
       {"Fixed: with 10-bit colour on a 4K screen the receiving PC could not keep up, so the picture went blurry and sharpened again about twice a second. Converting the 10-bit picture is now several times faster.",
        "If a PC still can't keep up with 10-bit, it is switched off for that session by itself, with a short message.",
        "Fixed: asking for 120 fps from a 60 Hz screen gave every frame only half its share of the bitrate, which made the picture softer than it should be.",
        "The statistics overlay and the self-test now say when the picture is really arriving in 10-bit.",
        "Install on both PCs."}},
      {"0.9.26", "10-bit colour, allowed apps, UPnP",
       {"Allowed apps (Hosting > Privacy): list the programs a guest may control. With it on, their keyboard and mouse only work in those programs; they still see the screen but can't click or type anywhere else. If they try, they get a short message saying why.",
        "Direct connection (UPnP) on the Tailscale page: asks your router to send Tailscale's port to this PC, so connections go direct instead of through a relay (less delay, higher quality). Only Tailscale's own port is opened. Needs UPnP switched on in the router; the page shows whether it worked.",
        "New setting Client > Video > 10-bit colour: smoother skies, shadows and gradients, with less of the banding that shows up in dark or foggy scenes.",
        "Needs an NVIDIA graphics card on the host and H.265 or AV1. Any other combination quietly uses the normal 8-bit picture. It is not combined with Sharp text.",
        "This is 10-bit for the normal (SDR) desktop picture. HDR is still not supported.",
        "Hosting > Video & Audio has a switch for it, and the self-test checks it. Install on both PCs."}},
      {"0.9.25", "Microphone default on newer Windows",
       {"Found the cause of the failing \"make the virtual microphone the default\" step: it uses an undocumented part of Windows, and on some Windows versions that part no longer behaves the way it used to. The app now remembers a Windows version where it failed and skips the step there, instead of failing on every connection.",
        "The guest's microphone still arrives on the host. On such a PC, choose the virtual microphone by hand in the app that should hear it (for example Discord > Voice settings > Input device).",
        "Only the host needs this update."}},
      {"0.9.24", "Microphone default: no more crash, more clues",
       {"The step that makes the virtual microphone the Windows default now checks what it is about to call and skips it when it is not what Windows normally provides, instead of crashing in a helper every session. On the affected PC the microphone still has to be picked by hand in the app that uses it (for example Discord).",
        "The diary for that step (mic-helper.log) now records which program provides Windows' device switcher on this PC, to find the real cause.",
        "Fewer stutters on limited connections: the host used to raise its bitrate ceiling again whenever nothing was lost for a while, even when the screen was calm and little was being sent. The next busy scene then overloaded the connection. Now only time spent actually sending near the limit counts.",
        "Only the host needs this update."}},
      {"0.9.23", "Pink and green patches with Sharp text",
       {"Fixed coloured patches (pink or green) that could flash up in games on the PC you sit at when Sharp text (4:4:4) was on. A speed shortcut in the picture decoder made it drift away from what the host sent, and the difference built up until the next full frame. The shortcut is gone.",
        "If a frame ever fails to decode cleanly, the picture now holds still for a moment and a full frame is requested, instead of showing artifacts.",
        "Only the PC you sit at needs this one. Everything from 0.9.21 and 0.9.22 is included."}},
      {"0.9.22", "One copy, not two",
       {"If LuniRemoteDesk is installed in Program Files and you start a separate copy from another folder, it now offers to update the installed one (when the copy is newer) or simply opens the installed one. Before, updates could land in the separate copy while the background host service kept running the old installed version.",
        "Everything from 0.9.21 is included."}},
      {"0.9.21", "Shortcut messages",
       {"Keyboard shortcuts during a session now say what they did: \"Immersive mode on\", \"Fullscreen off\", \"Game mouse on\", \"Performance overlay on\", \"Ctrl+Alt+Del sent to the host\". Screenshots, recording and monitor switching already did.",
        "Ctrl+Alt+End now sends Ctrl+Alt+Del to the host, as in other remote desktop programs (the real Ctrl+Alt+Del always goes to the PC you sit at). Ctrl+Shift+Del and the menu button still work.",
        "Can be switched off under Client > Input & Gaming > Shortcut messages.",
        "Relayed connections: the host now also lowers the bitrate when the delay to the guest keeps rising, not only when packets are lost. A Tailscale relay does not drop packets when it is overloaded, it queues them, which showed up as growing lag.",
        "Screenshots and recordings now go to your real Pictures and Videos folders (they went to the wrong place on PCs where those folders are kept in OneDrive), and the message shows the full folder.",
        "On the host, the step that makes the virtual microphone the Windows default now checks the device first and keeps a small diary (mic-helper.log), to find out why it fails on some PCs.",
        "Install on both PCs."}},
      {"0.9.20", "Record a session as video",
       {"Record video: Ctrl+Shift+V or the Record button in the session menu starts and stops it. A red REC mark shows in the corner while it runs.",
        "The file is saved in Videos > LuniRemoteDesk as .mkv, with the sound. It is the picture exactly as received, so recording costs almost no extra processor or graphics power.",
        "Plays in VLC and in Windows' Media Player (H.265 and AV1 recordings need Microsoft's free video extensions there). If the connection drops packets, the recording can show the same short glitches you saw live.",
        "If the host switches monitor, resolution or codec during a recording, it continues in a second file.",
        "Only the PC you sit at needs this update."}},
      {"0.9.19", "Minimize stays on the taskbar",
       {"Minimizing the window now just minimizes it to the taskbar. Before, it hid the app in the notification area straight away.",
        "Closing the window with X still keeps the app running in the notification area. If you liked the old behaviour, turn on \"Hide when minimized\" under Client > Appearance."}},
      {"0.9.18", "History, Ctrl+Alt+Del, restart, favourites and more",
       {"Session history (Activity > Sessions on the host): who connected, from which device, when, for how long and how it ended. A Windows notification appears the moment someone connects.",
        "Ctrl+Alt+Del: a button in the session menu, or Ctrl+Shift+Del. Needs Start with Windows (the background service) on the host; installing it lets Windows accept Ctrl+Alt+Del from that service.",
        "Restart host: a button in the session menu (click twice). The window reconnects by itself when the PC is back. Can be switched off under Hosting > Privacy.",
        "Per-PC options (the sliders button on each device): a nickname, favourites listed first, last connected, and that PC's own resolution, frame rate, bandwidth and codec.",
        "Test the connection, in the same place: measures delay and packet loss to that PC and says what it is good for.",
        "Screenshot of the remote screen: Ctrl+Shift+P or the menu button. Saved in Pictures > LuniRemoteDesk.",
        "Install on both PCs."}},
      {"0.9.17", "Device approval and monitor switching",
       {"Device approval (Hosting > Security > Devices): knowing the password is no longer enough. Each device has to be allowed on the host once. The first device that connects is allowed automatically, so existing setups keep working.",
        "When a new device tries to connect, a question appears on the host's screen (you also see it if you are connected remotely from an approved device), and the request is listed under Devices with Allow and Refuse. Approved devices can be removed there. Phones using web access are covered too.",
        "Monitor switching: if the host has more than one monitor, the session menu (Ctrl+Shift+M) shows a button per monitor, and Ctrl+Shift+D steps to the next one. Hosting has a switch to disallow it.",
        "Install on both PCs. An older client can still connect to a 0.9.17 host once its device is approved."}},
      {"0.9.16", "Illustrated guide and a layout fix",
       {"There is now an illustrated guide on GitHub (docs/GUIDE.md) that walks through setup, connecting, settings, phone access and updates.",
        "Fixed the password fields under Hosting > Security, and a few buttons elsewhere, being squeezed so narrow that their text was cut off.",
        "The app can save pictures of its own pages with made-up example devices (that is how the guide's pictures are made), and the files that start the self-test or the pictures also work when the app is installed in Program Files."}},
      {"0.9.13", "AV1",
       {"New video codec choice under Client > Video: AV1, H.265 or H.264. AV1 gives a slightly better picture at the same bitrate.",
        "AV1 needs recent graphics cards: NVIDIA RTX 40 or AMD RX 7000 series (or newer) on the host to encode, and NVIDIA RTX 30, AMD RX 6000 or Intel 11th gen (or newer) on the client to decode.",
        "If the host can't encode AV1, or the client turns out not to decode it, the stream switches to H.265 by itself. H.265 stays the default.",
        "Hosting > Video & Audio has an AV1 switch, and the self-test has an AV1 check.",
        "Phone/web access and Sharp text (4:4:4) keep using H.264. Install on both PCs to use AV1; older versions still connect and get H.264."}},
      {"0.9.12", "First public release",
       {"LuniRemoteDesk is now on GitHub: github.com/lunimater/LuniRemoteDesk. Releases, source code and the place to report problems are there.",
        "The app checks that page for new versions at startup and offers them under Updates. Nothing installs without you pressing Install. To switch the check off, turn off \"Check at startup\" under Updates > Where to look.",
        "No other changes since 0.9.11."}},
      {"0.9.11", "Steady packet loss no longer drags quality down",
       {"Found by the self-test: with steady packet loss the host kept lowering the bitrate (down to a fifth) although lowering it could not reduce that kind of loss. It now checks whether a cut actually helped; if two in a row did not, it returns to the earlier rate and relies on repair packets.",
        "The self-test report now shows the bitrate the host ended on.",
        "Only the host PC needs this update."}},
      {"0.9.10", "Self-test",
       {"New: Activity > Self-test. The PC hosts and connects to itself for about a minute, once per video encoder (automatic, NVIDIA, AMD, Intel, software, sharp text) and twice with packets deliberately dropped, and writes a pass/fail report.",
        "It runs with separate settings on its own port, so your hosting, privacy mode, lock and sound are not touched.",
        "The report is saved as selftest.txt next to the logs; attach it when you report a problem.",
        "It can also be started without the window: put a file named run-selftest.txt next to LuniRemoteDesk.exe while the app is running."}},
      {"0.9.9", "Getting ready for a public release",
       {"Picture quality no longer sinks during long sessions: occasional Wi-Fi loss made the host lower the bitrate step by step (down to 15 Mbps in one session) even though the connection could carry far more. It now tells that kind of loss apart from a connection that is really too slow.",
        "Graphics cards: a Video encoder setting under Hosting > Video & Audio (Automatic, NVIDIA, AMD, Intel, Software). A PC without a usable GPU encoder now falls back to Windows' software encoder instead of showing nothing. AMD and Intel are not yet tested on real hardware.",
        "Install and uninstall: Updates > This PC can install the app to Program Files with a Start menu entry, and uninstall removes the service, the start-with-Windows task, the firewall rule and (if you want) your settings.",
        "Updates from GitHub: enter the project's repository under Updates > Where to look and the app offers the latest release. The update folder check now reports its result too (it never did).",
        "Security: each packet is accepted only once, other websites can no longer reach the phone-access port from a browser on the host, and the host settings file is readable by administrators only.",
        "Microphone: making the virtual microphone the Windows default is now done as the signed-in person, which is what failed before on a host running as a service.",
        "Install on both PCs."}},
      {"0.9.8", "Only your LuniRemoteDesk PCs in the list",
       {"The Devices list now shows only devices that run LuniRemoteDesk. Phones, NAS boxes and other things on your tailnet are hidden.",
        "A PC shows \"Ready\" when it is hosting right now. PCs you connected to before stay in the list while they are off, so you can still wake them.",
        "The list refreshes by itself every 15 seconds; a PC that starts hosting appears without pressing Refresh.",
        "\"Show all\" under the list brings the hidden devices back, and Connect by address still reaches anything.",
        "Fixed the update failing with \"Access denied even as administrator\": a file left over from an earlier update could block the next one. Leftover files are now cleared first, and one that is still in use is moved aside instead.",
        "If an update still fails, the message now says which step Windows refused and what to do about it.",
        "Install on both PCs. A host on an older version is still found."}},
      {"0.9.7", "Less packet loss",
       {"The host now remembers the bitrate at which packets went missing and stays just below it, instead of climbing straight back and losing packets again. It tries higher only after a quiet period, and waits longer each time that fails.",
        "It also remembers this between sessions (for half an hour), so a reconnect starts at a rate the connection can carry.",
        "After any loss, extra repair packets stay switched on for a minute, since loss on Wi-Fi comes in bursts.",
        "Packets within each frame are spread out more evenly, which Wi-Fi handles better than bursts.",
        "The Ctrl+Shift+M menu shows whether the connection is direct or going through a Tailscale relay, with advice if it is relayed.",
        "Update the host PC; the client only needs it for the direct/relay display."}},
      {"0.9.6", "Host could not start after using the microphone",
       {"Fixed: on some PCs the host crashed when it tried to make the virtual microphone the Windows default, and then kept crashing on every start, so nobody could connect.",
        "That step now runs in a separate helper. If Windows rejects it, hosting carries on and you pick the virtual microphone by hand in the app (for example Discord > Voice > Input device).",
        "Only the host PC needs this update."}},
      {"0.9.5", "Camera jumps in games fixed",
       {"Fixed the camera being flung around in games (seen in Wuthering Waves), which 0.9.3 made worse. Sorry about that one.",
        "Cause: in the moment a game hid its cursor, the host still placed the cursor at exact screen positions, which the game read as huge mouse movements. The host now sends only the distance moved while the cursor is hidden.",
        "Switching between camera and cursor (menus, or holding the key that frees the cursor) is faster, and your pointer reappears where the game's cursor is.",
        "The 0.9.3 \"Smart\" detection is no longer the default; it is kept as an experimental choice.",
        "Update both PCs. The host matters most."}},
      {"0.9.4", "Microphone works with Steam's virtual microphone",
       {"The guest's microphone can now use \"Steam Streaming Microphone\", which comes with Steam, so nothing extra has to be installed if Steam Remote Play was ever set up on the host. VB-CABLE still works too.",
        "Automatic picks the right device, and the microphone side becomes the host's default microphone during a session, so Discord and games hear it.",
        "Choosing \"Steam Streaming Speakers\" (a silent dummy device) no longer leads nowhere: the app switches to the real virtual microphone.",
        "Only the host PC needs this update."}},
      {"0.9.3", "In-game cursors",
       {"Fixed jumpy or wrong mouse movement in games that hide the Windows cursor and draw their own (menus, inventories, strategy games). These now keep a normal pointer.",
        "Raw \"game mouse\" movement now starts only when the game also holds the cursor in place, as camera and aiming modes do.",
        "While a game draws its own cursor, this PC's pointer is hidden so you don't see two.",
        "Client > Input & Gaming > Automatic game mouse has three choices: Smart, Whenever the cursor is hidden (the old behaviour), Off.",
        "Update the host PC as well; the detection runs there."}},
      {"0.9.2", "Toolbar while connected, microphone fixes",
       {"New toolbar while connected: touch the middle of the top edge of the stream (it also shows for a few seconds after connecting). Microphone, send file, fullscreen, stats, immersive mode, full menu and disconnect.",
        "Microphone: the virtual cable now becomes the host's default microphone while you are connected, so games and chat apps hear you without extra setup. It is put back afterwards.",
        "The Ctrl+Shift+M menu shows a level bar for your microphone and whether the host hears you.",
        "Hosting > Video & Audio has a test chime for checking the cable.",
        "Update both PCs."}},
      {"0.9.1", "Unstable connections",
       {"A shaky connection no longer ends the session or locks the host. A small warning icon appears in the top right corner instead, and the picture continues as soon as the connection is back.",
        "After a few seconds without contact the icon turns red and counts the seconds.",
        "Only after 30 seconds without contact is the connection restarted, automatically, for up to two minutes.",
        "Reconnecting from the same device takes over the old session, so the host does not lock in between. The host ends the session and locks only after a full minute without contact.",
        "Update both PCs for this to work."}},
      {"0.9.0", "App icon and notification area",
       {"LuniRemoteDesk has its own icon, on the exe, the window and the taskbar.",
        "Closing or minimizing the window now hides the app in the notification area (the hidden icons arrow next to the clock) and it keeps running. Click the icon to open it, right-click to quit.",
        "\"Open the app when I sign in\" now starts hidden in the notification area.",
        "Turn this off under Client > Appearance > Keep running in the notification area."}},
      {"0.8.1", "Login screen and game mouse fixes",
       {"Fixed: keyboard and mouse did not reach the Windows login screen (a 0.7 regression in the host).",
        "The phone keyboard now types with real key presses, which the login screen and more games accept.",
        "Game mouse no longer switches on at the lock or login screen, and waits a moment before switching.",
        "The \"Game mouse on / off\" message is off by default (Client > Input & Gaming > Game mouse messages).",
        "Update the host PC for the login fix; clients older than 0.7 still can't connect."}},
      {"0.8.0", "Tutorial and changelog",
       {"New Tutorial page in the sidebar: setup, connecting, hotkeys, phone access, extras and fixes for common problems.",
        "This \"What's new\" window appears once after each update. The full history is under Updates > What's new."}},
      {"0.7.0", "Cursor shapes, clipboard, files and more",
       {"The host's real mouse cursor shapes (text beam, resize arrows, game cursors).",
        "Loss recovery: lost packets are rebuilt instead of freezing the picture.",
        "Clipboard sync for text and pictures.",
        "File transfer: drag a file onto the stream; it lands in the host's Downloads.",
        "Sharp text (4:4:4 colour) for desktop work, with an NVIDIA host.",
        "Match resolution: the host switches to your screen's resolution while you are connected.",
        "Virtual display for hosts without a monitor (needs the free Virtual Display Driver).",
        "Microphone passthrough (needs the free VB-CABLE driver on the host).",
        "Wake-on-LAN through another PC on your tailnet.",
        "Phone version: on-screen game controller and Bluetooth controller support.",
        "Both PCs must run 0.7 or newer to connect to each other."}},
      {"0.6.0", "New design, Start with Windows, phone access",
       {"Redesigned interface: sidebar, cards, switches and tabs.",
        "Start with Windows: hosting starts at boot, so you can sign in remotely from the login screen.",
        "Web access: use this PC from a phone or tablet browser through Tailscale."}},
      {"0.5.0", "Gaming and comfort",
       {"Game controllers (up to 4, with rumble), automatic game mouse and a performance overlay.",
        "Light and dark theme, tabs on every page, and a Tailscale sign-in tab.",
        "Sharper picture, no more doubled sound, and the app opens maximized.",
        "The app always runs as administrator."}},
      {"0.1.0", "Earlier versions",
       {"Immersive mode: fullscreen with Alt+Tab, Alt+F4 and the Windows key going to the host.",
        "Local updates from a file or folder, with roll back.",
        "Client port and host start port settings, and connection fixes.",
        "First release: up to 240 fps, privacy mode, Tailscale support, encrypted stream."}},
  };
  return list;
}

// 1 if a is newer than b, -1 if older, 0 if equal.
int VersionCmp(const std::string& a, const std::string& b) {
  int x[3] = {0, 0, 0}, y[3] = {0, 0, 0};
  sscanf(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; ++i)
    if (x[i] != y[i]) return x[i] > y[i] ? 1 : -1;
  return 0;
}

void Bullet(const char* text) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + S(7), p.y + ImGui::GetTextLineHeight() / 2), S(2.5f),
                                              ui::Col(P.accent));
  ImGui::SetCursorScreenPos(ImVec2(p.x + S(20), p.y));
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
}

// A numbered step: circle with the number, a title, and wrapped text.
void Step(int n, const char* title, const char* text) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float r = S(13);
  dl->AddCircleFilled(ImVec2(p.x + r, p.y + r), r, ui::Col(P.accentSoft));
  char num[8];
  snprintf(num, sizeof(num), "%d", n);
  const ImVec2 ts = ui::fMedium->CalcTextSizeA(ui::fMedium->FontSize, FLT_MAX, 0, num);
  dl->AddText(ui::fMedium, ui::fMedium->FontSize, ImVec2(p.x + r - ts.x / 2, p.y + r - ui::fMedium->FontSize / 2),
              ui::Col(P.accent), num);
  ImGui::SetCursorScreenPos(ImVec2(p.x + r * 2 + S(12), p.y + S(3)));
  ImGui::BeginGroup();
  ImGui::PushFont(ui::fMedium);
  ImGui::TextUnformatted(title);
  ImGui::PopFont();
  ImGui::PushStyleColor(ImGuiCol_Text, P.muted);
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::EndGroup();
  ImGui::Dummy(ImVec2(0, S(8)));
}

// "Ctrl+Shift+M" style key cap followed by what it does.
void Hotkey(const char* keys, const char* what) {
  ui::Chip(keys, P.accent, ICON_KEYBOARD);
  ImGui::SameLine(S(190));
  ImGui::AlignTextToFramePadding();
  ImGui::PushTextWrapPos(0);
  ImGui::TextUnformatted(what);
  ImGui::PopTextWrapPos();
}
}  // namespace

// Decides at startup whether this is a first run or the first start after an update.
void App::CheckVersionChange() {
  const std::string last = clientCfg_.Get("last_version");
  if (last == LRD_VERSION_STRING) return;
  // Installs from before 0.8 never stored a version: saved settings tell them apart from a first run.
  const bool hadSettings = justUpdated_ || !clientCfg_.Get("last_host").empty() || !hostCfg_.Get("password_key").empty();
  if (!last.empty() || hadSettings) {
    whatsNewSince_ = last;  // empty = unknown older version
    showWhatsNew_ = true;
  } else {
    page_ = Page::Tutorial;  // brand-new install: start with the guide
  }
  clientCfg_.Set("last_version", LRD_VERSION_STRING);
  clientCfg_.Save();
}

// Releases newer than `since`. Unknown `since`: the two newest. Empty string means "all".
void App::DrawChangelog(const std::string& since, bool all) {
  int shown = 0;
  for (auto& r : Releases()) {
    if (!all) {
      if (since.empty() ? shown >= 2 : VersionCmp(r.version, since) <= 0) break;
    }
    ++shown;
    ImGui::PushID(r.version);
    const bool current = strcmp(r.version, LRD_VERSION_STRING) == 0;
    ImGui::PushFont(ui::fH2);
    if (strcmp(r.version, "0.1.0") == 0) ImGui::TextUnformatted(r.title);
    else ImGui::Text("%s  \xc2\xb7  %s", r.version, r.title);
    ImGui::PopFont();
    if (current) {
      ImGui::SameLine();
      ui::Chip("This version", P.good);
    }
    ImGui::Dummy(ImVec2(0, S(2)));
    for (const char* it : r.items) Bullet(it);
    ImGui::Dummy(ImVec2(0, S(14)));
    ImGui::PopID();
  }
}

void App::DrawWhatsNew() {
  if (!showWhatsNew_) return;
  ImGuiIO& io = ImGui::GetIO();
  if (!ImGui::IsPopupOpen("##whatsnew")) ImGui::OpenPopup("##whatsnew");
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(std::min(S(640), io.DisplaySize.x - S(40)), 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(18));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(28), S(24)));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, P.surface);
  if (ImGui::BeginPopupModal("##whatsnew", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::PushFont(ui::fTitle);
    ImGui::TextUnformatted("What's new");
    ImGui::PopFont();
    ui::TextMuted("LuniRemoteDesk was updated to version " LRD_VERSION_STRING ".");
    ImGui::Dummy(ImVec2(0, S(10)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("list", ImVec2(0, std::min(S(420), io.DisplaySize.y - S(260))));
    DrawChangelog(whatsNewSince_, false);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, S(8)));
    bool close = false;
    if (ui::Button(ICON_CHECK "  Got it", ui::Btn::Primary, ImVec2(S(140), 0))) close = true;
    ImGui::SameLine();
    if (ui::Button(ICON_INFO "  Open the tutorial")) {
      page_ = Page::Tutorial;
      close = true;
    }
    ImGui::SameLine();
    if (ui::Button(ICON_HISTORY "  Full history")) {
      page_ = Page::Updates;
      updTab_ = 3;
      close = true;
    }
    if (close || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      showWhatsNew_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
}

// ---------------------------------------------------------------- tutorial

void App::DrawTutorial() {
  ui::PageHeader(ICON_INFO, "Tutorial", "Everything you need to set up and use LuniRemoteDesk, step by step.");
  ui::Segmented("tabs", {"Start here", "Connect", "While connected", "Phone", "Extras", "Fix problems"}, tutTab_);

  auto goHost = [&](int tab) {
    page_ = Page::HostSettings;
    hostTab_ = tab;
    displays_ = DxgiCapture::EnumerateDisplays();
    firewallOk_ = FirewallRuleExists();
    vigemOk_ = VirtualGamepads::DriverInstalled();
    RefreshStartupState();
  };
  auto goClient = [&](int tab) {
    page_ = Page::ClientSettings;
    clientTab_ = tab;
  };
  auto goComputers = [&](int tab) {
    page_ = Page::Computers;
    compTab_ = tab;
  };

  if (tutTab_ == 0) {
    ui::BeginCard("what", ICON_MONITOR_PLAY, "How it works",
                  "One PC is the host (the one you control). The other is the client (the one you sit at). Both run "
                  "this same app, and they find each other through Tailscale, a free private network between your "
                  "own devices.");
    ui::EndCard();
    ui::BeginCard("host", ICON_SERVER, "Set up the PC you want to control (host)");
    Step(1, "Install Tailscale and sign in", "On both PCs, with the same account. The Tailscale tab shows whether "
            "this PC is signed in and can open the sign-in page for you.");
    if (ui::Button(ICON_NETWORK "  Open the Tailscale tab")) goComputers(2);
    ImGui::Dummy(ImVec2(0, S(8)));
    Step(2, "Set a host password", "At least 8 characters. Guests need it to connect. Hosting starts by itself "
            "once a password is set.");
    if (ui::Button(ICON_KEY_ROUND "  Open Hosting > Security")) goHost(1);
    ImGui::Dummy(ImVec2(0, S(8)));
    Step(3, "Allow it through Windows Firewall", "If the Status tab shows a red firewall warning, press Allow. "
            "Without it, other PCs get no answer.");
    Step(4, "Turn on Start with Windows (recommended)", "Hosting then starts when the PC boots, before anyone "
            "signs in, so you can sign in remotely from the Windows login screen and reach the lock screen.");
    if (ui::Button(ICON_POWER "  Open Hosting > Status")) goHost(0);
    ImGui::Dummy(ImVec2(0, S(8)));
    Step(5, "For 120 fps", "Set that PC's monitor to 120 Hz or more in Windows display settings. The stream "
            "can't be faster than the screen it captures.");
    ui::EndCard();
    ui::Callout(ui::Tone::Info, ICON_INFO, "Next: the Connect tab above shows how to reach this PC from another one.");
  } else if (tutTab_ == 1) {
    ui::BeginCard("connect", ICON_PLAY, "Connect from another PC (client)");
    Step(1, "Open Computers", "Your Tailscale devices are listed with Online or Offline. Press Refresh if a PC "
            "is missing.");
    Step(2, "Press Connect on the host's card", "The first time, you are asked for the host password. Tick "
            "Remember and next time one click is enough.");
    Step(3, "Or connect by address", "Type the host's Tailscale IP (100.x.y.z) or its name on the Connect by "
            "address tab. Add :port only if you changed the host's port.");
    if (ui::Button(ICON_MONITOR "  Open Computers", ui::Btn::Primary)) goComputers(0);
    ui::EndCard();
    ui::BeginCard("tune", ICON_SLIDERS_HORIZONTAL, "Make it look and feel right");
    Step(1, "Picture", "Client > Video: stream resolution, frame rate, bandwidth. For small text, try Sharp text "
            "(4:4:4 colour) if the host has an NVIDIA GPU.");
    Step(2, "Host at your screen's resolution", "Client > Video > Host resolution > Match this screen switches the "
            "host's display to your resolution while you are connected.");
    Step(3, "Games", "Client > Input & Gaming: immersive mode, automatic game mouse, controllers.");
    if (ui::Button(ICON_SLIDERS_HORIZONTAL "  Open Client settings")) goClient(0);
    ui::EndCard();
  } else if (tutTab_ == 2) {
    ui::BeginCard("keys", ICON_KEYBOARD, "Hotkeys while connected", "All start with Ctrl+Shift.");
    ui::TextMuted("No hotkey needed: touch the middle of the top edge of the stream to show the toolbar.");
    ImGui::Dummy(ImVec2(0, S(4)));
    Hotkey("Ctrl+Shift+M", "Menu: stats, fullscreen, microphone, send a file, disconnect.");
    Hotkey("Ctrl+Shift+F", "Fullscreen on or off.");
    Hotkey("Ctrl+Shift+I", "Immersive mode: Alt+Tab, Alt+F4 and the Windows key go to the host.");
    Hotkey("Ctrl+Shift+R", "Game mouse (raw movement) on or off. It also switches by itself when a game hides the cursor.");
    Hotkey("Ctrl+Shift+S", "Performance overlay: fps, bitrate, latency, packet loss.");
    Hotkey("Ctrl+Shift+Q", "Disconnect.");
    ui::EndCard();
    ui::BeginCard("share", ICON_UPLOAD, "Share between the two PCs");
    Step(1, "Clipboard", "Copy on one PC and paste on the other. Works for text and pictures, in both directions.");
    Step(2, "Files", "Drag a file from this PC onto the stream. It is saved in the host's Downloads folder. "
            "Or use Send file in the Ctrl+Shift+M menu.");
    Step(3, "Microphone", "Turn it on in the toolbar, the Ctrl+Shift+M menu or Client > Audio. The host needs the "
            "free VB-CABLE driver. The cable becomes the host's default microphone while you are connected; if an "
            "app there uses a fixed device, choose \"CABLE Output\" in it.");
    Step(4, "Controllers", "Plug a controller into this PC. It appears on the host as an Xbox 360 controller. "
            "The host needs the free ViGEmBus driver (Hosting > Video & Audio).");
    ui::EndCard();
    ui::BeginCard("privacy", ICON_EYE, "Privacy mode",
                  "While you are connected, the host's monitors show black and its keyboard and mouse are ignored. "
                  "The PC locks when you disconnect. Change it under Hosting > Privacy on the host.");
    ui::EndCard();
  } else if (tutTab_ == 3) {
    ui::BeginCard("phone", ICON_SMARTPHONE, "Use a PC from your phone or tablet",
                  "Nothing to install on the phone except Tailscale. It runs in Safari or Chrome.");
    Step(1, "On the host: turn on Web access", "Hosting > Web access. The app publishes a private page on your "
            "Tailscale network and shows its link and a QR code.");
    if (ui::Button(ICON_SMARTPHONE "  Open Hosting > Web access", ui::Btn::Primary)) goHost(5);
    ImGui::Dummy(ImVec2(0, S(8)));
    Step(2, "One-time: allow HTTPS in Tailscale", "If Tailscale asks, the app shows an Open button for the page "
            "where you enable HTTPS certificates. Then switch Web access off and on again.");
    Step(3, "On the phone", "Install Tailscale, sign in with the same account, scan the QR code and enter the "
            "host password. Add to Home Screen gives you a fullscreen app.");
    ui::EndCard();
    ui::BeginCard("touch", ICON_MOUSE, "Touch controls");
    Bullet("Tap to click. Long-press to right-click.");
    Bullet("Two fingers to scroll. Pinch to zoom.");
    Bullet("The hand button switches between trackpad mode (drag moves the pointer) and direct touch.");
    Bullet("The keyboard button opens the phone keyboard plus Esc, Tab, Ctrl, Alt, Win and arrow keys.");
    Bullet("The controller button shows an on-screen game controller. A Bluetooth controller paired with the phone works too.");
    ui::EndCard();
  } else if (tutTab_ == 4) {
    ui::BeginCard("wake", ICON_POWER, "Wake a sleeping PC");
    Step(1, "Connect to it once while it is awake", "The app remembers its network card address.");
    Step(2, "Later, press Wake up on its card", "It shows on the Computers page when that PC is Offline. Another "
            "PC on the same home network must be on and hosting with LuniRemoteDesk; it passes the wake-up on.");
    Step(3, "On the sleeping PC", "Wake-on-LAN must be enabled in its BIOS and network adapter settings, and it "
            "usually needs a network cable rather than Wi-Fi.");
    ui::EndCard();
    ui::BeginCard("vd", ICON_MONITOR_COG, "A host without a monitor");
    Step(1, "Install the free Virtual Display Driver on the host", "Hosting > Video & Audio has a download button.");
    Step(2, "Turn on Use a virtual display", "While a guest is connected, a virtual monitor is the only screen, at "
            "the guest's resolution. The real monitors are off and come back when the guest leaves.");
    Step(3, "If the monitors ever stay off", "Press Win+P and choose Extend, or restart the PC.");
    if (ui::Button(ICON_MONITOR_COG "  Open Hosting > Video & Audio")) goHost(2);
    ui::EndCard();
    ui::BeginCard("upd", ICON_DOWNLOAD, "Updating");
    Step(1, "Get the new LuniRemoteDesk .exe or .zip", "Then open Updates and choose the file, or drag it onto this "
            "window. Settings are kept.");
    Step(2, "Update both PCs", "Some updates change how the PCs talk to each other; the changelog says when.");
    Step(3, "Something wrong after an update?", "Updates > Roll back returns to the previous version.");
    if (ui::Button(ICON_DOWNLOAD "  Open Updates")) page_ = Page::Updates;
    ui::EndCard();
  } else {
    ui::BeginCard("noanswer", ICON_TRIANGLE_ALERT, "\"No answer\" when connecting");
    Bullet("On the host, Hosting > Status must say \"Hosting on ...\" and show Firewall allowed.");
    Bullet("Both PCs must be signed in to the same Tailscale account and show as Online on the Computers page.");
    Bullet("Both PCs must run the same LuniRemoteDesk version, or at least versions that can talk to each other.");
    ui::EndCard();
    ui::BeginCard("blurry", ICON_MONITOR_PLAY, "Blurry or stuttering picture");
    Bullet("Use a network cable instead of Wi-Fi if you can; packet loss lowers the bitrate.");
    Bullet("Open the Ctrl+Shift+M menu: \"Relayed\" means Tailscale found no direct path, which costs speed and packets.");
    Bullet("A lower Bandwidth limit (40-60 Mbps for 1440p) leaves headroom and often removes loss entirely.");
    Bullet("Raise Bandwidth limit on the host (Hosting > Video & Audio) and set Quality to Highest quality.");
    Bullet("Keep Stream resolution on Match this display so no bits are wasted on pixels you can't see.");
    Bullet("Ctrl+Shift+S shows fps, bitrate, latency and loss while connected.");
    ui::EndCard();
    ui::BeginCard("sound", ICON_VOLUME_2, "Sound problems");
    Bullet("Sound heard twice: keep Mute this PC while streaming on (Hosting > Video & Audio).");
    Bullet("No sound: check Stream audio on the host and the volume on this PC.");
    Bullet("Microphone not heard: the host needs VB-CABLE, and the app there must use \"CABLE Output\".");
    ui::EndCard();
    ui::BeginCard("game", ICON_GAMEPAD_2, "Games");
    Bullet("Camera spins or won't turn: press Ctrl+Shift+R to switch the game mouse by hand.");
    Bullet("Camera jumps when switching between menus and gameplay: update the host PC to 0.9.5 or newer.");
    Bullet("Controller not detected: install ViGEmBus on the host (Hosting > Video & Audio).");
    Bullet("A game refuses to start or closes while streaming: try with privacy mode off; some anti-cheat systems object to it.");
    ui::EndCard();
    ui::BeginCard("log", ICON_ACTIVITY, "Still stuck?",
                  "The Activity page records what the app did and why something failed. It is the first place to look.");
    if (ui::Button(ICON_ACTIVITY "  Open Activity")) page_ = Page::Log;
    ui::EndCard();
  }
}

}  // namespace td
