# LuniRemoteDesk guide

A step-by-step walk through setting up and using LuniRemoteDesk. The pictures are taken by the app itself
with example devices (`my-desktop`, `living-room-pc`); your own PCs will appear in their place.

The same guide is built into the app: open **Tutorial** in the sidebar.

**Contents:** [What you need](#1-what-you-need) · [Install](#2-install-the-app-on-both-pcs) ·
[Set up the host](#3-set-up-the-pc-you-want-to-control) · [Connect](#4-connect-from-the-other-pc) ·
[While connected](#5-while-you-are-connected) · [Client settings](#6-make-it-look-and-feel-right) ·
[Phone](#7-from-a-phone-or-tablet) · [Updates](#8-keeping-it-up-to-date) · [Problems](#9-when-something-goes-wrong)

---

## 1. What you need

- Two Windows PCs (Windows 10 version 2004 or later, or Windows 11). One is the **host** (the PC you want to
  control), the other is the **client** (the PC you sit at). Both run the same app.
- [Tailscale](https://tailscale.com), a free private network between your own devices. Install it on both PCs
  and sign in with the same account. LuniRemoteDesk finds your PCs through it, so there is no port forwarding
  and nothing is exposed to the internet.
- On the host, a graphics card with a video encoder (NVIDIA, AMD or Intel). Without one the app still works,
  using the processor, but not at high frame rates.

## 2. Install the app on both PCs

1. Download `LuniRemoteDesk-win64.zip` from the [Releases page](https://github.com/lunimater/LuniRemoteDesk/releases)
   and unzip it anywhere.
2. Run `LuniRemoteDesk.exe`. Windows asks for administrator rights; the host needs them to show the login
   screen and Windows' permission prompts to you remotely.
3. The app is not code-signed, so Windows SmartScreen may warn the first time: choose **More info**, then
   **Run anyway**.

The app works straight from its folder. If you prefer a normal installed program, open **Updates > This PC**
and choose **Install on this PC**. It moves to Program Files, gets a Start menu entry and appears under
Installed apps in Windows Settings. The same page has **Uninstall**, which removes everything the app set up
in Windows.

![Updates > This PC: install or uninstall](images/updates-this-pc.png)

## 3. Set up the PC you want to control

On the **host** PC:

1. **Check Tailscale.** The sidebar shows "Tailscale connected" when it is ready. If not, the
   **Computers > Tailscale** tab says what is missing and opens the sign-in page.
2. **Set a password.** Go to **Hosting > Security**, type a password of at least 8 characters twice and press
   **Set password**. Hosting starts by itself once a password exists. Leave **Tailscale only** switched on.
   The same page lists **Devices**: the first device that connects is allowed automatically, and every new one
   after that has to be allowed here (a question also pops up on the host's screen).
![Hosting > Security: password, Tailscale only and devices](images/hosting-security.png)

3. **Start with Windows (recommended).** On the **Hosting** page, turn on **Start with Windows**. The host then
   runs as a background service from the moment the PC boots, so you can reach the login screen after a
   restart and sign in remotely.
4. **Pick the picture settings.** **Hosting > Video & Audio** sets which monitor is shown, the frame rate, the
   quality and the bandwidth limit. For 120 fps the host's monitor must itself run at 120 Hz or more.

![Hosting > Video & Audio](images/hosting-video.png)

5. **Decide about privacy mode.** With **Privacy mode** on, the host's monitors go black while you are
   connected, its own keyboard and mouse are ignored, and the PC locks when you disconnect. Nobody in the room
   sees what you are doing.

![Hosting > Privacy](images/hosting-privacy.png)

## 4. Connect from the other PC

On the **client** PC, open **Computers**. Every PC on your Tailscale account that is running LuniRemoteDesk is
listed:

- **Ready** means it is hosting right now. Press **Connect** and enter the host's password (you can let the
  app remember it).
- A PC that is switched off stays in the list once you have connected to it before. If it is asleep and
  another of your PCs on the same home network is on, **Wake up** starts it.

![Computers: your devices](images/computers.png)

If a PC is not in the list, use **Connect by address** with its Tailscale address or name.

![Connect by address](images/connect-by-address.png)

## 5. While you are connected

Touch the middle of the top edge of the picture to get a small toolbar, or use the keyboard:

| Keys | What it does |
|---|---|
| Ctrl+Shift+M | Menu with settings and statistics |
| Ctrl+Shift+F | Fullscreen |
| Ctrl+Shift+I | Immersive mode: Alt+Tab, the Windows key and Alt+F4 go to the host |
| Ctrl+Shift+R | Game mouse on or off (normally automatic) |
| Ctrl+Shift+D | Next monitor of the host (when it has more than one) |
| Ctrl+Shift+S | Performance overlay |
| Ctrl+Shift+P | Save a picture of the remote screen (Pictures > LuniRemoteDesk) |
| Ctrl+Shift+V | Start or stop recording the session as a video (Videos > LuniRemoteDesk) |
| Ctrl+Alt+End or Ctrl+Shift+Del | Ctrl+Alt+Del on the host (the real Ctrl+Alt+Del always goes to your own PC) |
| Ctrl+Shift+Q | Disconnect |

Other things that work without setup: copy and paste between the two PCs, dragging a file onto the window
(or the toolbar's send-file button) to put it in the host's Downloads folder, and controllers (the host needs the free
[ViGEmBus](https://github.com/nefarius/ViGEmBus) driver for those).

If the connection gets shaky, a small icon appears and the picture pauses; the session reconnects by itself
and only restarts after 30 seconds without contact.

## 6. Make it look and feel right

**Client > Video** on the PC you sit at: the resolution, frame rate and bandwidth you ask the host for, and
the video codec. H.265 is the default and works almost everywhere; AV1 looks a little better at the same
bitrate on recent graphics cards.

![Client > Video](images/client-video.png)

**Client > Input & Gaming**: immersive mode, the automatic game mouse (for games that hide the cursor to
steer a camera), and the toolbar.

![Client > Input & Gaming](images/client-input.png)

## 7. From a phone or tablet

1. On the host: **Hosting > Web access**, switch **Web access** on. The app publishes a private web page
   through Tailscale (the first time, Tailscale may ask you to enable HTTPS certificates).
2. On the phone: install Tailscale, sign in with the same account, then scan the QR code the app shows and
   enter the host password.
3. **Add to Home Screen** turns it into a fullscreen app with an on-screen controller for games.

## 8. Keeping it up to date

The app checks this project's GitHub releases when it starts and shows a dot on **Updates** when there is a
new version. Nothing is installed until you press **Install and restart**. Your settings are kept, and the
previous version is saved so **Roll back** can return to it.

![Updates](images/updates-install.png)

Under **Where to look** you can switch the check off, point it at a folder or network share instead, or use
a different repository.

![Updates > Where to look](images/updates-where-to-look.png)

Update both PCs together: when a version changes how the two sides talk to each other, the app tells you.

## 9. When something goes wrong

- **Run the self-test.** **Activity > Self-test** makes the PC host and connect to itself for about a minute
  and reports pass or fail for each video encoder and for a bad network. It does not touch your real
  hosting. Attach the result when you report a problem.
- **Read the log.** **Activity** shows what the app has been doing, with problems in red.
- **Nothing in the Computers list?** Both PCs need Tailscale signed in to the same account, and the host
  needs a password set and hosting switched on.
- **Stutter or blur?** Lower the bandwidth limit, use a network cable or 5 GHz Wi-Fi, and check the menu
  (Ctrl+Shift+M) for "Relayed", which means Tailscale could not find a direct path between the PCs.
- **Still stuck?** Open an [issue](https://github.com/lunimater/LuniRemoteDesk/issues) with the self-test
  result and the relevant log lines. For security problems see [SECURITY.md](../SECURITY.md).

![The built-in Tutorial page](images/tutorial.png)
