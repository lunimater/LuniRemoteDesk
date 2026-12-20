#include "config.h"

#include <windows.h>
#include <sddl.h>

#include <cstdio>
#include <fstream>
#include <sstream>

#include "util.h"

namespace td {

const char* kHostDefaults = R"(# LuniRemoteDesk host settings. Edit here or in the app (Settings > Host).
# Restart hosting after changing values by hand.

# Allow connections to this computer.
hosting_enabled=1
# Name shown to clients. Blank = Windows computer name.
host_name=
# Type a new password here in plain text; on next start it is replaced by a
# salted PBKDF2 key (password_salt / password_key) and this line is cleared.
password=
password_salt=
password_key=

# First UDP port the host tries (next free one up to +9 if busy). 0 = 47800.
host_port=47800
# Only accept clients whose address is on your tailnet (100.64.0.0/10).
tailscale_only=1

# Video stream frames per second: 30, 60, 120, 144, 165 or 240.
# The host display must refresh at least this fast to produce new frames.
fps=120
# Re-send the last frame when the screen is static, keeping a constant rate.
constant_fps=0
# Maximum bitrate in Mbps.
bandwidth_mbps=50
# lowlatency | balanced | quality
quality=balanced
# Allow H.265 when the client asks for it (falls back to H.264).
allow_hevc=1
# A new device needs approval on this PC in addition to the password (the first one is approved automatically).
require_approval=1
# Let a connected guest restart this PC from the session menu.
allow_remote_restart=1
# Allowed apps: with allowed_apps_on=1 a guest's keyboard and mouse only work in the listed
# programs (exe names separated by |).
allowed_apps_on=0
allowed_apps=
# UPnP: ask the router to send Tailscale's port to this PC, for direct (not relayed) connections.
upnp=0
# Let the guest switch between this PC's monitors during a session.
allow_display_switch=1
# Allow AV1 when the client asks for it (needs a recent GPU; falls back to H.265).
allow_av1=1
# Allow 10-bit colour when the client asks for it (NVIDIA, with H.265 or AV1).
allow_10bit=1
# Video encoder: auto | nvidia | amd | intel | software
encoder=auto
# Index of the display to capture (see Settings > Host for the list).
display=0

# Privacy mode: black out the physical monitors (the stream still shows the
# desktop) and ignore the local keyboard/mouse while a guest is connected.
privacy_mode=1
privacy_block_local_input=1
privacy_message=This computer is being used remotely.
# Lock Windows when the guest disconnects (always on with privacy mode).
lock_on_disconnect=1

# Minutes without guest input before kicking. 0 = off, minimum 5.
idle_kick_minutes=0
# Browser / phone access through Tailscale HTTPS (see Hosting > Web access).
web_access=0
web_port=47880
web_bitrate_mbps=20
# Loss recovery: extra parity packets so a lost packet doesn't cost a full
# refresh. auto (5-40% depending on measured loss) | off | 10 | 20 | 30
loss_recovery=auto
# Keep the guest's and this PC's clipboard in sync (text and pictures).
clipboard_sync=1
# Let guests send files (they land in Downloads).
file_transfer=1
# Speed limit for file and clipboard transfers, in Mbps.
transfer_mbps=20
# Let guests switch this PC's display to their own resolution for the session.
allow_match_resolution=1
# Use a virtual display (needs a virtual display driver) as the only screen
# while a guest is connected. The real monitors are off for that time.
virtual_display=0
# Allow full-resolution colour (4:4:4) when the guest asks for it (NVIDIA only).
allow_444=1
# Where the guest's microphone is played: auto (a virtual audio cable such as
# VB-CABLE, if installed) | off | exact playback device name
mic_device=auto
# Make the cable's recording end the default microphone while a guest's microphone is on.
mic_set_default=1
# Send Wake-on-LAN packets on this PC's network when another device on your
# tailnet asks (to wake a sleeping PC next to this one).
wake_relay=1
# off | relaxed | aggressive  (how bitrate reacts to packet loss)
congestion=relaxed
# Stream the host's audio.
audio=1
# Mute this PC's speakers while a guest is connected (so sound isn't heard twice).
mute_host_audio=1
# Refuse to act as a client while a guest is connected to this host.
block_daisy_chaining=0
)";

const char* kClientDefaults = R"(# LuniRemoteDesk client settings. Edit here or in the app (Settings > Client).

# direct3d11 | direct3d12 | opengl | software  (restart required)
renderer=direct3d11
# VSync increases latency but removes tearing.
vsync=0
# auto | hardware | software
decoder=auto
# Ask the host for H.265 (falls back to H.264).
hevc=1
# opus | pcm
audio_codec=opus
# Pass hotkeys like Alt+Tab to the host and lock the mouse to the window.
immersive=0
# display (match this PC's screen, sharpest) | native | 1080 | 1440 | 2160
stream_resolution=display
# Requested FPS. 0 = use the host's setting.
fps=0
# Requested max bitrate in Mbps. 0 = use the host's setting.
bandwidth_mbps=0
# Local UDP port. 0 = pick automatically.
client_port=0
fullscreen=0
# Switch to raw mouse movement while a game on the host hides the cursor.
auto_relative_mouse=1
# Closing or minimizing the window keeps the app running as an icon in the
# notification area (next to the clock) instead of quitting.
tray=1
# Automatic raw mouse movement for games: auto (whenever the game hides the
# cursor) | pinned (only when it also holds the cursor in place) | off
game_mouse=auto
# Toolbar at the top of the stream (touch the middle of the top edge).
session_bar=1
# Show "Game mouse on / off" messages when the mouse mode changes.
game_mouse_notice=0
# Show the host's real cursor shapes and sync the clipboard (text and pictures).
clipboard_sync=1
# keep (the host's own resolution) | match (switch the host to this PC's screen size while connected)
host_resolution=keep
# Full-resolution colour (4:4:4): much sharper small text, needs an NVIDIA host
# and more CPU on this PC. Best for desktop work at 60 fps.
sharp_text=0
# Send this PC's microphone to the host (the host needs a virtual audio cable).
microphone=0
# Microphone to use. Blank = Windows default.
microphone_device=
# dark | light
theme=dark
# Open the app window maximized (fills the screen down to the taskbar). F11 = true fullscreen.
app_maximized=1
# Corner overlay with FPS / latency (Ctrl+Shift+S).
show_stats=0
last_host=
remember_password=1
# Folder (local or network share) checked for newer LuniRemoteDesk builds.
update_folder=
update_check_startup=1
)";

bool Config::Load(const std::string& path, const char* defaults) {
  std::lock_guard<std::mutex> lk(mu_);
  path_ = path;
  lines_.clear();
  std::ifstream in(Widen(path).c_str());
  if (!in) {
    std::istringstream d(defaults);
    std::string l;
    while (std::getline(d, l)) lines_.push_back(l);
    std::ofstream out(Widen(path).c_str());
    for (auto& x : lines_) out << x << "\n";
    return true;
  }
  std::string l;
  while (std::getline(in, l)) {
    if (!l.empty() && l.back() == '\r') l.pop_back();
    lines_.push_back(l);
  }
  // Add any keys that are new in this version.
  std::istringstream d(defaults);
  while (std::getline(d, l)) {
    if (l.empty() || l[0] == '#') continue;
    auto eq = l.find('=');
    if (eq == std::string::npos) continue;
    if (FindLine(l.substr(0, eq)) < 0) lines_.push_back(l);
  }
  return true;
}

bool Config::Save() {
  std::lock_guard<std::mutex> lk(mu_);
  std::ofstream out(Widen(path_).c_str(), std::ios::trunc);
  if (!out) return false;
  for (auto& x : lines_) out << x << "\n";
  out.close();
  // The host settings hold the password key, which is as good as the password
  // for connecting. Other Windows accounts on this PC must not be able to read
  // it: only SYSTEM, administrators and the file's owner.
  if (path_.size() >= 8 && _stricmp(path_.c_str() + path_.size() - 8, "host.ini") == 0) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)", SDDL_REVISION_1, &sd,
                                                             nullptr)) {
      SetFileSecurityW(Widen(path_).c_str(), DACL_SECURITY_INFORMATION, sd);
      LocalFree(sd);
    }
  }
  return true;
}

int Config::FindLine(const std::string& key) const {
  for (size_t i = 0; i < lines_.size(); ++i) {
    const std::string& l = lines_[i];
    size_t p = l.find_first_not_of(" \t");
    if (p == std::string::npos || l[p] == '#' || l[p] == ';') continue;
    if (l.compare(p, key.size(), key) == 0) {
      size_t q = l.find_first_not_of(" \t", p + key.size());
      if (q != std::string::npos && l[q] == '=') return (int)i;
    }
  }
  return -1;
}

std::string Config::Get(const std::string& key, const std::string& def) const {
  std::lock_guard<std::mutex> lk(mu_);
  int i = FindLine(key);
  if (i < 0) return def;
  const std::string& l = lines_[i];
  std::string v = l.substr(l.find('=') + 1);
  size_t a = v.find_first_not_of(" \t");
  size_t b = v.find_last_not_of(" \t");
  return a == std::string::npos ? "" : v.substr(a, b - a + 1);
}

int Config::GetInt(const std::string& key, int def) const {
  std::string v = Get(key);
  if (v.empty()) return def;
  try {
    return std::stoi(v);
  } catch (...) {
    return def;
  }
}

bool Config::GetBool(const std::string& key, bool def) const {
  std::string v = Get(key);
  if (v.empty()) return def;
  return v == "1" || v == "true" || v == "on" || v == "yes";
}

void Config::Set(const std::string& key, const std::string& value) {
  std::lock_guard<std::mutex> lk(mu_);
  int i = FindLine(key);
  if (i < 0)
    lines_.push_back(key + "=" + value);
  else
    lines_[i] = key + "=" + value;
}

}  // namespace td
