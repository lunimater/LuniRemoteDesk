# LuniRemoteDesk

A low-latency remote desktop for Windows, built for **120 fps** streaming over **Tailscale**, with a
**privacy mode** that blacks out the host's monitors. One app does both jobs: it hosts your PC and connects to your other PCs.

> **Status: beta.** It is used daily between two PCs (NVIDIA host), and that is the only setup it has been
> tested on. AMD and Intel hosts use code paths that have not been run on real hardware yet. Expect rough
> edges, read [Limitations](#limitations-to-know-about) and [SECURITY.md](SECURITY.md) before relying on it,
> and please open an issue with the **Activity** log when something fails.

**New here? Read the [illustrated guide](docs/GUIDE.md).**

![The Computers page](docs/images/computers.png)

## Requirements

- Windows 10 (2004 or later) or Windows 11, 64-bit, on both PCs.
- [Tailscale](https://tailscale.com) installed and signed in to the same account on both.
- Host: a GPU with a hardware encoder is strongly recommended (see [Graphics cards](#graphics-cards)).
- Optional on the host: the [ViGEmBus](https://github.com/nefarius/ViGEmBus) driver for controllers, and a
  virtual audio cable (VB-CABLE or Steam's streaming microphone) for microphone passthrough.

## Install

Download `LuniRemoteDesk-win64.zip` from [Releases](https://github.com/lunimater/LuniRemoteDesk/releases), unzip it anywhere and run `LuniRemoteDesk.exe`. It asks for
administrator rights (needed to control the login screen and UAC prompts on the host).

- **Portable:** it runs from whatever folder you put it in.
- **Installed:** **Updates > This PC > Install on this PC** copies it to Program Files, adds a Start menu
  entry and lists it under Windows' Installed apps. Settings, the background service and start-with-Windows
  carry over.
- **Uninstall:** Windows Settings > Installed apps, or **Updates > This PC > Uninstall**. This removes the
  service, the start-with-Windows task, the firewall rule and the Start menu entry, and asks whether to keep
  your settings.

The exe is not code-signed, so Windows SmartScreen will warn on first run ("More info" > "Run anyway").

```
Host PC                                                   Client PC
DXGI Desktop Duplication ─► NVENC / AMF / MF (HEVC/H.264)     D3D11VA decode ─► SDL (D3D11) window
WASAPI loopback ─► Opus        │                                   ▲              Opus ─► speakers
SendInput ◄── input ◄──────────┼──── UDP, AES-256-GCM ─────────────┤◄── keyboard / mouse
                               └──── inside Tailscale (WireGuard) ─┘
```

## Features

- **Up to 240 fps** (120 by default). Capture stays on the GPU: on NVIDIA and AMD the captured D3D11 texture
  goes straight into the hardware encoder, with no CPU copy. Intel GPUs are used through Windows' Media
  Foundation encoders; a software encoder is the last resort.
- **AV1, H.265 or H.264**, CBR with a two-frame VBV, no B-frames, keyframes only on request (so loss recovery is
  fast without periodic I-frame spikes).
- **Tailscale support.**
  - The Computers page lists your tailnet devices with online status, from `tailscale status`.
  - Connect by Tailscale IP or MagicDNS name (`my-desktop`).
  - By default the host **only accepts tailnet addresses** (100.64.0.0/10).
  - Datagrams are capped at 1200 bytes so they fit Tailscale's 1280-byte MTU without fragmenting.
  - No port forwarding or UPnP needed.
- **Privacy mode.** While you are connected, the host's physical monitors show black while your stream shows
  the real desktop. Local keyboard and mouse are ignored, and the PC locks when you disconnect.
- **Its own encryption too.** Login is a password challenge (PBKDF2 + HMAC-SHA256, and both sides prove they
  know the password). Every packet after that is AES-256-GCM, so the stream is private even off Tailscale.
- **Audio** via WASAPI loopback, sent as Opus (10 ms frames) or uncompressed PCM.
- **Immersive mode.** Alt+Tab and the Windows key go to the host, and the mouse is locked to the window.
  There is also a relative-mouse mode for games.
- **Adaptive bitrate.** The client reports packet loss and the host backs the bitrate off or ramps it up
  ("Relaxed" or "Aggressive" congestion setting).
- **Optional Windows service** so you can reach the lock screen, the login screen and UAC prompts.
- **Real cursor shapes.** The text beam, resize arrows, hand and game cursors from the host show on the client.
- **Loss recovery.** Extra repair packets (Reed-Solomon) rebuild lost packets instead of freezing the picture
  until a full refresh. Automatic: 5% extra on a clean link, up to 40% when packets go missing.
- **Clipboard sync** for text and pictures, both ways. **File transfer:** drag a file onto the stream and it
  lands in the host's Downloads folder.
- **Sharp text (4:4:4 colour)**, **match resolution**, **virtual display**, **microphone passthrough** and
  **Wake-on-LAN**: see "New in 0.7" below.
- **Start with Windows** (Hosting > Status). Hosting starts at boot, before anyone signs in, so you can sign
  in to the PC remotely from its login screen. It also sets Tailscale to stay connected while nobody is signed
  in ("unattended mode"), and can open this window when you sign in.
- **Phone and tablet access in the browser** (Hosting > Web access). No app needed on the phone besides
  Tailscale: open `https://<this-pc>.<tailnet>.ts.net` in Safari or Chrome (scan the QR code shown in the app).
  Touch works like a trackpad, there's an on-screen keyboard with special keys, pinch zoom, and sound.

## Graphics cards

| Host GPU | Encoder used | Notes |
|---|---|---|
| NVIDIA | NVENC, zero-copy | The tested path. Also the only one with 4:4:4 "sharp text". AV1 on RTX 40 series and newer. |
| AMD | AMF | Runs in the self-test on one PC through the CPU-conversion path; zero-copy is **not yet tested**. AV1 on RX 7000 series and newer (untested). |
| Intel | Media Foundation (the GPU's encoder through Windows) | Implemented, **not yet tested**. The picture is converted on the CPU first, so expect more CPU load and lower frame rates at high resolutions than on NVIDIA/AMD. |
| None | Media Foundation software encoder (H.264) | Works anywhere, uses the processor. Fine for desktop work, not for 120 fps. |

**Hosting > Video & Audio > Video encoder** is Automatic by default and can force one of these. The client
decodes with D3D11VA on any GPU vendor.

## Build

The releases are built on Linux with MinGW-w64, and that is the build that is known to work:

```bash
sudo apt-get install -y g++-mingw-w64-x86-64-posix mingw-w64-tools cmake nasm pkg-config git zip
scripts/build-mingw.sh        # -> out/LuniRemoteDesk.exe (one static exe, no DLLs)
```

The script downloads pinned versions of SDL2, Opus, FFmpeg (built in an LGPL configuration with only the
codecs the app uses), Dear ImGui and ViGEmClient. `.github/workflows/build.yml` runs the same script on every
push and publishes a release automatically the first time a new version number in `src/version.h` reaches `main`.

There is also a CMake project for Visual Studio 2022 (`scripts\build.ps1`, which downloads a prebuilt LGPL
FFmpeg). **It has not been tested**; fixes are welcome.

To make a new version: bump `src/version.h`, the manifest and `CMakeLists.txt`, add a block to `Releases()` in
`src/app/guide.cpp`, and run `python tools/changelog.py` to refresh `CHANGELOG.md`.

## First run

1. Install **Tailscale** on both PCs and sign in to the same tailnet.
2. **Host PC:** open LuniRemoteDesk, go to **Hosting > Security** and set a password. Hosting starts on UDP 47800.
3. For 120 fps, set the host's display to **120 Hz or higher** (Windows display settings). Desktop Duplication
   only produces frames as fast as the display refreshes. On a 60 Hz panel, turn on *Constant FPS* to keep
   sending 120 fps, but you'll still only see 60 distinct images.
4. **Recommended:** click **Install as Windows service**. Without it, the host runs as your user. It then
   can't capture the lock screen or UAC prompts, and privacy mode's lock-on-disconnect would lock you out
   until someone logs in at the PC.
5. **Client PC:** the **Computers** page lists your tailnet. Click **Connect** and enter the password.

### Hotkeys while connected

| Keys | Action |
|---|---|
| Ctrl+Shift+M | Menu / stats overlay |
| Ctrl+Shift+F | Fullscreen |
| Ctrl+Shift+I | Immersive mode |
| Ctrl+Shift+R | Game mouse (relative) on/off |
| Ctrl+Shift+D | Next host monitor |
| Ctrl+Shift+S | Performance overlay |
| Ctrl+Shift+Q | Disconnect |

## Interface

- **Pages with tabs:**
  - **Computers:** Devices (only those running LuniRemoteDesk; "Show all" brings back the rest), Connect by address, Tailscale.
  - **Client settings:** Video, Input & Gaming, Audio, Appearance, Network.
  - **Hosting:** Status, Security, Video & Audio, Privacy, Network, Web access.
  - **Updates:** Install update, Update folder, Roll back.
  - **Activity:** This app, Host service.
- **Design (0.6):** sidebar navigation, cards with settings rows, switches, segmented tabs, the Inter font and
  Lucide icons. Pages stay readable on very wide screens.
  - **Tutorial:** Start here, Connect, While connected, Phone, Extras, Fix problems. Opens by itself on a
    brand-new install.
- **What's new:** after each update a window lists what changed since the version you had. The full history
  is under Updates > What's new. To add an entry for a release, edit `Releases()` in `src/app/guide.cpp`.
- **App icon and notification area (0.9):** the exe, window and taskbar use the LuniRemoteDesk icon
  (`resources/luniremotedesk.ico`, drawn by `tools/make_icon.py`). Closing or minimizing the window hides the
  app in the notification area next to the clock (under the hidden icons arrow) and it keeps running, so
  hosting continues with no window or taskbar button. Click the icon to open the app, right-click to quit.
  Turn it off under Client > Appearance. `LuniRemoteDesk.exe --tray` starts hidden; the sign-in task uses it.
- **Unstable connections (0.9.1):** a dropout no longer ends the session. The client shows a small warning
  icon (top right; it turns red and counts seconds after 3 s without contact) and the picture resumes when
  the link is back. After 30 s without contact the client restarts the connection by itself and keeps trying
  for 2 minutes. The host pauses video after 2 s of silence, keeps the session for 60 s, and lets the same
  device take its session over without locking the PC.
- **Toolbar while connected (0.9.2):** touch the middle of the top edge of the stream (it also shows for a
  few seconds after connecting): microphone, send file, fullscreen, stats, immersive mode, full menu,
  disconnect. Hidden while game mouse is active; switch it off under Client > Input & Gaming.
- **Microphone (0.9.2):** while a guest's microphone is on, the virtual cable's recording end ("CABLE Output")
  becomes the host's default microphone and is put back afterwards (Hosting > Video & Audio; uses the same
  IPolicyConfig interface as Windows' Sound panel). The in-session menu shows the microphone level and whether
  the host hears it, and Hosting has a test chime for the cable.
- **Game mouse (0.9.5):** when a game hides the cursor, the client sends raw movement; when the cursor comes
  back, the client's pointer is placed where the host's cursor is. While the cursor is hidden the host never
  places it at absolute positions (it converts them to movement deltas), so a late mode switch can't fling
  the camera. An experimental mode that also requires the cursor to be held in place lives in
  `src/host/game_mouse.h`.
- **Microphone devices (0.9.4):** the guest microphone works with "Steam Streaming Microphone" (ships with
  Steam) as well as VB-CABLE.
- **Light / dark theme:** the button at the bottom of the sidebar, or Client settings > Appearance.
- **Tailscale tab:** shows whether this PC is signed in to Tailscale and which account and tailnet it uses.
  - Not signed in: **Log in to Tailscale** opens the sign-in page in your browser.
  - Not installed: links to the download.
  - Turned off: turns it on.
  - The app opens on this tab at startup if Tailscale isn't connected.

## Picture quality

- **Stream Resolution:** Client settings > Video. The default is *Match This Display*: the host downscales
  its screen to the client's resolution on its GPU (D3D11 video processor) before encoding. A 4K host streamed
  to a 1440p laptop puts the whole bitrate into pixels the laptop can show, which is much sharper than sending
  4K and shrinking it on the client.
- **Encoder:** "Balanced" and "Highest Quality" use better NVENC presets (p4/p6), multipass, adaptive
  quantization and a larger rate-control buffer. "Lowest Latency" keeps the fastest path.
- **Live bitrate:** the overlays show the current target bitrate. If packet loss pushes it down you can see
  it, and the host log records each change. The bitrate never drops below 1/6 of your limit and recovers
  within a few seconds.

## Gaming

- **Controllers:** up to 4 controllers on the client (Xbox, PlayStation, Switch Pro and others SDL knows)
  appear on the host as **Xbox 360 controllers**, and games' rumble is sent back. The host needs the free
  **ViGEmBus** driver (Hosting > Video & Audio > Get ViGEmBus).
- **Automatic game mouse:** when a game hides the cursor, the client switches to relative/raw mouse input,
  so camera and aiming work. It switches back when the cursor reappears. Ctrl+Shift+R toggles it by hand.
- **Immersive mode** (Ctrl+Shift+I): fullscreen, and Alt+Tab, Alt+F4 and the Windows key go to the game.
- **Performance overlay** (Ctrl+Shift+S): FPS, bitrate, round-trip time, decode time and packet loss.
- **Recommended for games:**
  - Host: Quality = Lowest Latency, FPS = your host monitor's refresh rate, Bandwidth 50–100 Mbps.
  - Client: VSync Off and Decoder = Hardware.
  - Use wired Ethernet on at least one side if you can.

## Updating

Open **Updates** in the sidebar, then either click **Load update from file...** or drag a newer
`LuniRemoteDesk.exe` (or its release `.zip`) onto the window.

- **Before installing:** the app checks that the file is a LuniRemoteDesk build and shows its version
  compared with yours. Older or same versions need an extra "Install anyway" tick.
- **Installing:** **Install and restart** swaps the exe and reopens the app. If the Windows service is
  installed and the app runs as administrator, the service is restarted too.
- **Settings** in `%APPDATA%` / `%ProgramData%` are not touched.
- **Rollback:** the previous version is kept as `LuniRemoteDesk.exe.old`, and **Roll back** switches to it.
- **Admin rights:** if the install folder needs them (e.g. `Program Files`), you get one UAC prompt.
- **Update folder:** optionally point the app at a local folder or a network share (`\\NAS\apps\LuniRemoteDesk`).
  It picks the newest build in there, and checks at startup if you leave that option on. Handy for keeping
  several PCs current.

- **GitHub releases:** the app checks this repository's latest release at startup and offers it under
  **Updates** (the repository can be changed, and the check switched off, under **Updates > Where to look**). It downloads the `win64.zip` over HTTPS from github.com and then goes through
  the same install step. Releases are not signed; see [SECURITY.md](SECURITY.md).

## How privacy mode works

Some remote desktop tools turn the physical monitors off and stream from a virtual display driver. LuniRemoteDesk
gets the same result without installing a driver:

- Each physical monitor gets a black, topmost, click-through window flagged `WDA_EXCLUDEFROMCAPTURE`. People
  at the PC see black, but capture APIs skip the window, so the stream shows the real desktop. This needs
  Windows 10 2004+. If the flag can't be set, privacy mode refuses to turn on, so it never streams a black
  screen.
- Low-level keyboard and mouse hooks drop physical input but let injected (guest) input through.
- **Ctrl+Alt+Del can't be blocked** (Windows reserves it). Someone at the PC can always use it to take back
  control.
- The PC locks when the last guest disconnects.

## Features added in 0.7

All of these travel over protocol version 3, so **update both PCs** (a 0.6 client can't connect to a 0.7 host).

**Cursor shapes.** Nothing to set up. Cursors that invert the screen (the classic text beam) are drawn white
with a dark outline, because inverting can't be done remotely.

**Loss recovery** (Hosting > Network). Each video frame is followed by repair packets. In a simulated run of
this code with 1% packet loss, a stream without repair packets needed a full refresh 455 times in 3000 frames;
with 5% repair packets it needed 18, and with 20% none. The repair packets come out of the same bandwidth
limit, so on a clean link the picture gets about 5% fewer bits.

**Clipboard sync.** Copy on one PC, paste on the other: text (up to 4 MB) and pictures (sent as PNG). Turn
it off on either side (Client > Input & Gaming, Hosting > Privacy). What is on the clipboard when you connect
is not sent; only what you copy afterwards.

**File transfer.** Drag files onto the stream window, or open the Ctrl+Shift+M menu and choose **Send file**.
Files are saved in the Downloads folder of the user signed in on the host. Speed is capped (20 Mbps by
default, Hosting > Privacy) so the picture stays smooth. Folders can't be sent; zip them first.

**Sharp text, 4:4:4 colour** (Client > Video). Normal video stores colour at half resolution, which blurs
small coloured text. With this on, the host sends full-resolution colour. It needs an NVIDIA GPU on the host
(other GPUs fall back to normal colour) and is sent as H.264 that this PC decodes on its CPU, because GPUs
can't decode 4:4:4 through Windows' video API. Good for desktop work at 60 fps; for fast games leave it off.

**Match resolution** (Client > Video > Host resolution). The host's display switches to this PC's screen
resolution and refresh rate while you are connected and goes back afterwards. It only uses modes the host's
monitor really has; if there is no exact match nothing changes. The host can forbid it (Hosting > Video &
Audio).

**Virtual display** (Hosting > Video & Audio). Install the free
[Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases) on the host and
turn on **Use a virtual display**. While a guest is connected the virtual monitor is the only screen, at the
guest's resolution, and the real monitors are off; everything is put back when the guest leaves. If the
monitors ever stay off (for example after a crash), LuniRemoteDesk restores them on its next start; pressing
Win+P and choosing Extend, or restarting the PC, also works.

**Microphone** (Client > Audio, or the Ctrl+Shift+M menu). Your microphone is sent to the host as Opus.
Windows needs a driver to present it as a microphone there: install [VB-CABLE](https://vb-audio.com/Cable/)
on the host. LuniRemoteDesk plays your voice into "CABLE Input"; in the game or chat app on the host, choose
"CABLE Output" as the microphone.

**Wake-on-LAN.** A wake-up packet only works inside one home network, so a sleeping PC is woken through
another PC next to it:
1. Connect to the PC once while it is awake. The client then remembers its network card address.
2. Later, when it shows as Offline on the Computers page, press **Wake up**. Every online LuniRemoteDesk host
   on your tailnet (with Wake relay on, Hosting > Network) sends the wake-up packet on its own network.
3. The sleeping PC needs Wake-on-LAN enabled in its BIOS and network adapter settings, and usually a wired
   connection. A PC that is fully shut down or alone on its network can't be woken this way.

**Phone controller.** In the browser version, the controller button shows an on-screen Xbox-style controller
(two sticks, d-pad, ABXY, shoulders, triggers, Start/Back/Home). A Bluetooth controller paired with the phone
works too. Both need the ViGEmBus driver on the host, like controllers on the desktop app.

## Start with Windows

Turn on **Hosting > Status > Start with Windows** (needs a host password first). This:

1. Installs the background service, which starts at boot and hosts on whatever is on screen, including the
   Windows login screen. So after a reboot you can connect from another PC or a phone and sign in remotely.
2. Sets Tailscale to unattended mode so it stays connected when nobody is signed in. If that step fails,
   turn on "Run unattended" in the Tailscale tray menu.
3. Optionally (**Open the app when I sign in**) opens this window after you sign in.

The window itself can't appear before anyone signs in, because Windows doesn't show apps on the login screen.
The service covers that: the PC can be reached and controlled from the moment Windows boots.

## Web access (phones and tablets)

1. On the host PC: **Hosting > Web access**, turn on **Web access**.
2. The app runs `tailscale serve`, which publishes the page on your tailnet with a real HTTPS certificate.
   The first time, Tailscale may ask you to enable HTTPS certificates for your tailnet. The app shows an
   **Open** button for that page. Afterwards, switch web access off and on again.
3. On the phone: install Tailscale and sign in to the same account, then scan the QR code (or open the link)
   and enter the host password. **Add to Home Screen** makes it a fullscreen app.

The page is served only on 127.0.0.1; nothing is exposed to your LAN or the internet. The password never
leaves the phone (the same PBKDF2 + HMAC challenge as the desktop app), and the connection is HTTPS through
Tailscale. Browser sessions use H.264 at up to 60 fps (bitrate under "Picture quality", 20 Mbps by default)
with Opus audio, decoded with WebCodecs (iOS 17+, Chrome 94+ on Android, recent desktop browsers).

Touch controls: tap = click, drag = move (trackpad mode) or drag (touch mode), long-press = right click,
two fingers = scroll, two-finger tap = right click, pinch = zoom. Use the hand button to switch between
trackpad and direct touch.

## Limitations to know about

- **HDR** is not passed through yet: HDR desktops are tone-mapped to SDR by Windows. Real HDR needs a new
  renderer on the client and is planned separately.
- **Web access** is one guest at a time (like the desktop app), H.264 only, no controller rumble, and slightly
  more latency than the desktop app because it runs over TCP.
- **File transfer** is one way (to the host) for now, and clipboard sync is not available in the browser
  version.
- **One guest at a time**, and the host and client must run the same protocol version (the app tells you
  when they don't). Update both PCs together.
- **Tailscale is required** in the default configuration. Turning off "Tailscale only" exposes the host to
  your local network; do not forward its port to the internet.
- **Games with anti-cheat** may ignore or object to remote input. Controllers need ViGEmBus on the host.
- **Tested on one setup only** (see the status note at the top).

## Layout

```
src/common   protocol, AES-GCM/PBKDF2 (Windows CNG), UDP, Tailscale discovery, INI config, paths
src/host     DXGI capture, FFmpeg hardware encode, WASAPI audio, SendInput, privacy mode, service, server
src/client   reassembly + keyframe recovery, D3D11VA decode, Opus playback, SDL→scancode keymap
src/common/reliable.*    reliable message channel (clipboard, files, cursor shapes)
src/common/fec.*         Reed-Solomon repair packets for video
src/host/web_server.cpp  HTTP + WebSocket server for the browser client
src/app      Dear ImGui UI (Computers, Client, Hosting, Updates, Activity, in-stream overlay)
src/app/ui   design system (theme, cards, switches, tabs), embedded Inter + Lucide fonts
web/         browser client (index.src.html). Run `python tools/embed_web.py` after editing it.
```

Settings files: `%APPDATA%\LuniRemoteDesk\client.ini`, `host.ini` and `luniremotedesk.log`. In service mode the host uses
`%ProgramData%\LuniRemoteDesk\host.ini` and `host.log`.

Command line: `--host` runs a headless host, `--install-service` / `--uninstall-service` manage the service
(admin), and `--stop` stops a headless host.

## License

LuniRemoteDesk's own code is under the [MIT License](LICENSE). The release exe also contains third-party
libraries under their own licences, including FFmpeg under the LGPL; see
[third_party_notices/NOTICES.txt](third_party_notices/NOTICES.txt).

LuniRemoteDesk is an independent project. It is not affiliated with or endorsed by Tailscale Inc., NVIDIA,
AMD, Intel, Microsoft, Valve or any other company whose products it works with; their names are used only to
say what it is compatible with.
