# Security

LuniRemoteDesk gives whoever knows the host password full control of that PC, including the Windows login
screen. Please read this before hosting.

## How it is protected

- **Tailscale only by default.** The host answers only addresses in Tailscale's range (100.64.0.0/10), so the
  people who can even reach it are the devices on your own tailnet. Tailscale already encrypts that traffic.
- **Password login.** Both sides prove they know the password with a challenge (PBKDF2-SHA256, 200,000
  rounds, then HMAC-SHA256); the password itself is never sent. After five wrong tries an address is locked
  out for a minute.
- **Encryption of its own.** Every packet after login is AES-256-GCM with a per-session key, and a packet is
  accepted only once (replays are dropped).
- **Phone/web access** listens on this PC only (127.0.0.1) and is published to your tailnet through
  `tailscale serve`, which adds HTTPS. Other websites cannot open its control connection.
- **Device approval.** Besides the password, a device has to be approved on the host once (the first device
  to connect is approved automatically). Devices are recognised by their Tailscale address, which Tailscale
  ties to one device. With "Tailscale only" turned off this protection is much weaker, because other
  addresses can be faked more easily.
- **Settings.** The host stores a key derived from the password, not the password. The host settings file
  is readable only by SYSTEM, administrators and its owner.
- **What a guest can do** is switchable on the host: clipboard, file transfer (into Downloads only),
  microphone, resolution changes. Privacy mode blacks out the monitors and the PC locks on disconnect.

## Known limits

- This is a custom protocol written for this project. **It has not had an independent security review.**
- There is no two-factor step. Use a long, unique password, and keep device approval on.
- Someone who can record the login exchange can try passwords against it offline, and the session key
  depends on the password (no forward secrecy). Inside Tailscale nobody else sees that traffic; this matters
  if you turn "Tailscale only" off.
- **Do not turn off "Tailscale only" and forward the port to the internet.** That mode exists for trusted
  local networks.
- The app runs as administrator, and the optional background service runs as SYSTEM, because Windows
  requires that for controlling the login screen and UAC prompts. A bug in the host is therefore serious.
- Installing the background service (Start with Windows) sets a Windows policy that lets services send
  Ctrl+Alt+Del (`SoftwareSASGeneration` = 1), so that a guest can reach the sign-in screen. Uninstalling does
  not change it back.
- A connected guest can restart the host unless "Remote restart" is switched off under Hosting > Privacy.
- Releases are not code-signed. The in-app GitHub update downloads over HTTPS from github.com only and
  checks that the file is a LuniRemoteDesk build, but it cannot verify who built it. Only point it at a
  repository you trust.
- Anyone on your tailnet can ask a host to send a Wake-on-LAN packet on its network (no password; it can only
  wake PCs). Turn off "Wake relay" under Hosting if you share your tailnet with people you don't trust.

## Reporting a problem

Please report security problems privately through the repository's **Security > Report a vulnerability**
page (GitHub private advisories) rather than a public issue. Include the version and, if you can, the
relevant lines of the Activity log.
