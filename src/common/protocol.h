// Wire protocol shared by host and client.
//
// Everything travels over one UDP port. The handshake (Hello/Challenge/Auth/
// Welcome) is plaintext but authenticated with HMAC-SHA256 over a PBKDF2 key
// derived from the host password. After Welcome, every packet is sealed with
// AES-256-GCM using a per-session key, so the stream is private even when you
// are not on Tailscale (on Tailscale it is additionally inside WireGuard).
#pragma once
#include <cstddef>
#include <cstdint>

namespace td {

// 3: reliable data channel, parity packets, cursor shapes, clipboard, files, microphone
constexpr uint32_t kProtocolVersion = 3;
constexpr uint16_t kDefaultHostPort = 47800;
// If the start port is busy the host takes the next free one; clients probe
// the same range when no explicit port is given.
constexpr int kHostPortSpan = 10;

// Tailscale's tunnel MTU is 1280. 1200-byte datagrams leave room for
// IPv4/IPv6 + UDP + WireGuard overhead, so we never fragment at the IP layer.
constexpr size_t kMaxDatagram = 1200;
constexpr size_t kTagSize = 16;

enum class PacketType : uint8_t {
  Hello = 1,
  Challenge = 2,
  Auth = 3,
  Welcome = 4,
  Reject = 5,
  WakeRequest = 6,  // plaintext, tailnet peers only: "send a Wake-on-LAN packet on your LAN"
  WakeAck = 7,
  Probe = 8,     // plaintext: "is LuniRemoteDesk hosting here?" (answered without keeping any state)
  ProbeAck = 9,
  // encrypted from here on
  Video = 16,
  Audio = 17,
  Input = 18,
  Control = 19,
  Reliable = 20,  // see reliable.h (clipboard, files, cursor shapes, host info)
  Mic = 21,       // client -> host: Opus microphone audio
};

// Messages on the reliable channel.
enum class RelMsg : uint8_t {
  HostInfo = 1,     // host -> client: "key=value\n" text (mac=, files=, clipboard=, mic=, chroma=)
  CursorShape = 2,  // host -> client: CursorShapeMsg [+ w*h*4 BGRA bytes]
  Clipboard = 3,    // both ways: u8 format (1 = UTF-8 text, 2 = PNG image) + data
  FileBegin = 4,    // client -> host: u32 id, u64 size, UTF-8 file name
  FileData = 5,     // client -> host: u32 id, bytes
  FileEnd = 6,      // client -> host: u32 id, u8 ok (0 = cancelled)
  FileResult = 7,   // host -> client: u32 id, u8 ok, UTF-8 text (saved path or error)
};

// Plaintext Wake-on-LAN relay request (see wol.h).
struct WakeMsg {
  uint8_t count;       // MAC addresses that follow (1-4)
  uint8_t mac[4][6];
};

enum class VideoCodec : uint8_t { H264 = 0, HEVC = 1, AV1 = 2 };
enum class AudioCodec : uint8_t { Opus = 0, PCM16 = 1 };

#pragma pack(push, 1)

struct PacketHeader {
  uint8_t type;
  uint8_t flags;
  uint16_t reserved;
  uint32_t session;
  uint64_t seq;  // also the AES-GCM nonce counter
};
static_assert(sizeof(PacketHeader) == 16, "header size");

constexpr size_t kMaxPayload = kMaxDatagram - sizeof(PacketHeader) - kTagSize;

struct HelloMsg {
  uint32_t version;
  uint8_t clientNonce[32];
  char clientName[64];
};

struct ChallengeMsg {
  uint8_t hostNonce[32];
  uint8_t salt[16];
  uint32_t pbkdf2Iterations;
  char hostName[64];
};

struct StreamRequest {
  uint16_t fps;              // 0 = use host setting
  uint8_t codec;             // VideoCodec preference
  uint8_t audioCodec;        // AudioCodec
  uint32_t maxBitrateKbps;   // 0 = use host setting
  uint16_t maxWidth;         // 0 = send the host's native resolution;
  uint16_t maxHeight;        // otherwise the host scales down (on its GPU) to fit
  uint16_t screenWidth;      // the client's screen, for "match resolution"
  uint16_t screenHeight;
  uint16_t screenHz;
  uint8_t flags;             // StreamFlags
  uint8_t reserved;
};
enum StreamFlags : uint8_t {
  kStreamMatchResolution = 1,  // switch the host display to the client's screen mode for the session
  kStream10Bit = 4,            // 10-bit colour (smoother gradients), if the host's encoder can
  kStream444 = 2,              // full-resolution colour (sharper text), if the host's encoder can
};

struct AuthMsg {
  uint8_t proof[32];
  StreamRequest request;
};

struct WelcomeMsg {
  uint32_t session;
  uint8_t proof[32];
  uint16_t fps;
  uint8_t codec;
  uint8_t audioCodec;
  uint32_t bitrateKbps;
  char hostName[64];
};

#pragma pack(pop)
#pragma pack(push, 1)
struct CursorShapeMsg {
  uint32_t id;       // host-chosen; the client caches images by id
  uint16_t width, height, hotX, hotY;
  uint8_t hasImage;  // 0: reuse the cached image with this id
};
struct MicHeader {
  uint32_t seq;
};

enum class RejectReason : uint8_t { BadPassword = 1, Busy = 2, NotTailnet = 3, Disabled = 4, Version = 5, Locked = 6, NotApproved = 7 };

struct RejectMsg {
  uint8_t reason;
  char text[96];
};

enum VideoFlags : uint8_t { kVideoKeyframe = 1, kVideo444 = 2 /* decode in software */, kVideo10Bit = 4 };

struct VideoFragHeader {
  uint32_t frameId;
  uint16_t fragIndex;
  uint16_t fragCount;
  uint32_t frameSize;
  uint8_t flags;
  uint8_t codec;
  uint16_t width;
  uint16_t height;
  uint8_t fecPct;    // parity fragments follow the data: index fragCount + n (layout in fec.h)
  uint8_t reserved;
  uint64_t hostTimeUs;
};
constexpr size_t kVideoChunk = kMaxPayload - sizeof(VideoFragHeader);

struct AudioHeader {
  uint32_t seq;
  uint16_t samples;  // per channel
  uint8_t codec;
  uint8_t channels;
};

enum class InputKind : uint8_t {
  MouseAbs = 1,    // x,y in 0..65535 over the streamed display
  MouseRel = 2,    // x,y deltas
  MouseButton = 3, // a = 1 left, 2 middle, 3 right, 4 x1, 5 x2; x = down
  MouseWheel = 4,  // x = horizontal, y = vertical, in 1/120 notches
  Key = 5,         // b = set-1 scancode, a = extended, x = down
  ReleaseAll = 6,
  // Game controllers (Xbox 360 layout). a = pad index 0-3.
  Gamepad = 7,          // b = XInput buttons, x = LX | LY<<16, y = RX | RY<<16
  GamepadTriggers = 8,  // b = LT | RT<<8 (0-255 each)
  GamepadRemove = 9,
  Text = 10,            // b = UTF-16 code unit to type (browser soft keyboards)
};

struct InputEvent {
  uint8_t kind;
  uint8_t a;
  uint16_t b;
  int32_t x;
  int32_t y;
};

constexpr int kMaxInputEvents = 64;
struct InputPacketHeader {
  uint32_t inputSeq;  // packets are sent twice; host drops duplicates
  uint16_t count;
  uint16_t reserved;
};

enum class ControlKind : uint8_t {
  RequestKeyframe = 1,
  Ping = 2,
  Pong = 3,
  Stats = 4,   // value1 = loss permille, value2 = received kbps
  Bye = 5,
  Kicked = 6,
  // host -> client: value1 = 0 when the game wants raw mouse movement (cursor
  // hidden and pinned), else 1; value2 = 1 when the cursor is hidden at all.
  CursorVisibility = 7,
  GamepadRumble = 8,       // host -> client: value1 = pad index, value2 = large<<8 | small
  GamepadUnavailable = 9,  // host -> client: ViGEmBus driver missing on the host
  BitrateInfo = 10,        // host -> client: value1 = current target kbps, value2 = width<<16 | height
  CodecFallback = 12,      // client -> host: "I can't decode AV1 on this PC, send H.265/H.264 instead"
  SelectDisplay = 13,      // client -> host: value1 = index of the host monitor to show
  SendSas = 14,            // client -> host: press Ctrl+Alt+Del on the host
  RestartHost = 15,        // client -> host: restart the host PC
  Delay = 16,              // client -> host: value1 = measured round trip in ms (sent with Stats)
  AppLimit = 17,           // host -> client: input was ignored, the window isn't one of the host's allowed apps
  No10Bit = 18,            // client -> host: "10-bit is too heavy for this PC, send 8-bit"
  DecoderBehind = 19,      // client -> host: value1 = how often the decoder fell behind so far (for the host's log)
  SetFps = 20,             // client -> host: value1 = lower frame rate to send at (this PC can't decode faster)
  KeepAlive = 11,          // host -> client while the guest is silent: "still here, session kept"
};

struct ControlMsg {
  uint8_t kind;
  uint8_t reserved[3];
  uint32_t value1;
  uint64_t value2;
};

#pragma pack(pop)

}  // namespace td
