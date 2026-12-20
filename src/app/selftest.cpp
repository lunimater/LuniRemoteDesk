#include "selftest.h"

#include <SDL.h>
#include <windows.h>

extern "C" {
#include <libavutil/frame.h>
}

#include <cstdio>
#include <string>
#include <vector>

#include "../client/client_session.h"
#include "../common/config.h"
#include "../common/net.h"
#include "../common/paths.h"
#include "../common/util.h"
#include "../host/host_server.h"
#include "../version.h"

namespace td {

std::string SelfTestReportPath() { return AppDataDir() + "\\selftest.txt"; }

namespace {
struct Case {
  const char* name;
  const char* vendor;
  bool hevc;
  bool av1;
  bool chroma444;
  int dropPermille;
  bool optional;  // not every PC has this hardware: "not available" instead of "failed"
  int approval = 0;
  bool record = false;
  bool tenBit = false;  // record a few seconds and read the file back  // 1: empty device list, must be let in and remembered; 2: another device is approved, must be refused
};

struct Outcome {
  bool hostStarted = false, connected = false;
  int frames = 0;
  ClientStats stats;
  std::string encoder, message, approvedList;
  int recordedFrames = -2, recW = 0, recH = 0;
  int targetKbps = 0;
};

Outcome RunCase(const Case& c, const std::string& dir, uint32_t eventType) {
  Outcome o;
  const std::string cfgPath = dir + "\\host.ini";
  const std::string password = "selftest-" + std::to_string(GetTickCount64());
  {
    DeleteFileW(Widen(cfgPath).c_str());
    Config cfg;
    cfg.Load(cfgPath, kHostDefaults);
    cfg.Set("hosting_enabled", "1");
    cfg.Set("host_port", "47950");        // away from the real host's ports
    cfg.Set("tailscale_only", "1");       // loopback is always allowed
    cfg.Set("privacy_mode", "0");
    cfg.Set("lock_on_disconnect", "0");
    cfg.Set("audio", "0");                // no sound: it would feed back into itself
    cfg.Set("mute_host_audio", "0");
    cfg.Set("web_access", "0");
    cfg.Set("clipboard_sync", "0");
    cfg.Set("file_transfer", "0");
    cfg.Set("virtual_display", "0");
    cfg.Set("allow_match_resolution", "0");
    cfg.Set("wake_relay", "0");
    cfg.Set("mic_set_default", "0");
    cfg.Set("constant_fps", "1");         // frames even while the screen is still
    cfg.Set("fps", "60");
    cfg.Set("bandwidth_mbps", "20");
    cfg.Set("allow_hevc", "1");
    cfg.Set("allow_444", "1");
    cfg.Set("allow_av1", "1");
    cfg.Set("allow_10bit", "1");
    cfg.Set("encoder", c.vendor);
    if (c.approval) {
      cfg.Set("selftest", "1");
      cfg.Set("require_approval", "1");
      cfg.Set("approved_devices", c.approval == 2 ? "100.64.0.99|another-pc" : "");
    }
    HostServer::SetPassword(cfg, password);
    cfg.Save();
  }
  gTestDropPermille = 0;
  HostServer host;
  if (!host.Start(cfgPath)) {
    o.message = host.Status().error.empty() ? "the host did not start" : host.Status().error;
    return o;
  }
  o.hostStarted = true;

  ClientSession client;
  ClientOptions opt;
  opt.host = "127.0.0.1";
  opt.port = 47950;
  opt.portSpan = kHostPortSpan;
  opt.password = password;
  opt.fps = 60;
  opt.maxWidth = 1280;
  opt.maxHeight = 720;
  opt.hevc = c.hevc;
  opt.av1 = c.av1;
  opt.tenBit = c.tenBit;
  opt.chroma444 = c.chroma444;
  opt.clipboard = false;
  client.Start(opt, eventType);

  const uint64_t start = NowUs();
  uint64_t streamingSince = 0;
  bool recording = false;
  const std::string recPath = dir + "\\selftest-recording.mkv";
  int framesAtDrop = 0;
  while (NowUs() - start < 12'000'000ull) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {}
    while (AVFrame* f = client.TakeFrame()) {
      ++o.frames;
      av_frame_free(&f);
    }
    const ClientState st = client.State();
    if (st == ClientState::Failed || st == ClientState::Ended) break;
    if (st == ClientState::Streaming) {
      if (!streamingSince) streamingSince = NowUs();
      o.connected = true;
      // Let it settle for two seconds, then (for the loss cases) start dropping packets.
      if (c.dropPermille && !gTestDropPermille && NowUs() - streamingSince > 2'000'000ull) {
        gTestDropPermille = c.dropPermille;
        framesAtDrop = o.frames;
      }
      if (c.record && !recording && NowUs() - streamingSince > 1'500'000ull) {
        DeleteFileW(Widen(recPath).c_str());
        client.StartRecording(recPath);
        recording = true;
      }
      if (NowUs() - streamingSince > 7'000'000ull) break;
    }
    Sleep(5);
  }
  if (recording) {
    client.StopRecording();
    o.recordedFrames = CountRecordedFrames(recPath, &o.recW, &o.recH);
  }
  o.stats = client.Stats();
  o.encoder = host.Status().encoder;
  if (c.approval) {
    Config after;
    after.Load(cfgPath, kHostDefaults);
    o.approvedList = after.Get("approved_devices");
  }
  o.targetKbps = host.Status().targetKbps;
  if (!o.connected) o.message = client.Message().empty() ? "no connection within 12 seconds" : client.Message();
  if (c.dropPermille) o.frames -= framesAtDrop;  // judge the loss cases on the lossy part only
  gTestDropPermille = 0;
  client.Stop();
  host.Stop();
  Sleep(400);
  return o;
}
}  // namespace

int RunSelfTest() {
  const std::string dir = AppDataDir() + "\\selftest";
  CreateDirectoryW(Widen(AppDataDir()).c_str(), nullptr);
  CreateDirectoryW(Widen(dir).c_str(), nullptr);
  LogInit(dir + "\\selftest.log");
  Log("self-test starting (version %s)", LRD_VERSION_STRING);
  const std::string report = SelfTestReportPath();
  auto write = [&](const std::string& text, bool append) {
    if (FILE* f = _wfopen(Widen(report).c_str(), append ? L"ab" : L"wb")) {
      fwrite(text.data(), 1, text.size(), f);
      fclose(f);
    }
  };
  SYSTEMTIME t;
  GetLocalTime(&t);
  char head[256];
  snprintf(head, sizeof(head), "LuniRemoteDesk %s self-test, %04d-%02d-%02d %02d:%02d\r\nThis PC hosts and connects to itself. RUNNING...\r\n\r\n",
           LRD_VERSION_STRING, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
  write(head, false);

  if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
    write(std::string("FAILED to start: ") + SDL_GetError() + "\r\nRESULT: could not run\r\n", true);
    return 1;
  }
  NetInit();
  const uint32_t eventType = SDL_RegisterEvents(1);
  const Case cases[] = {
      {"Automatic encoder, H.265", "auto", true, false, false, 0, false},
      {"Automatic encoder, H.264", "auto", false, false, false, 0, false},
      {"NVIDIA (NVENC)", "nvidia", true, false, false, 0, true},
      {"AMD (AMF)", "amd", true, false, false, 0, true},
      {"Intel / Media Foundation", "intel", false, false, false, 0, true},
      {"Software encoder", "software", false, false, false, 0, false},
      {"AV1", "auto", true, true, false, 0, true},
      {"10-bit colour", "auto", true, false, false, 0, true, 0, false, true},
      {"Sharp text 4:4:4", "auto", false, false, true, 0, true},
      {"Device approval: first device", "auto", true, false, false, 0, false, 1},
      {"Device approval: unknown device", "auto", true, false, false, 0, false, 2},
      {"Recording to a video file", "auto", true, false, false, 0, false, 0, true},
      {"3% of packets lost", "auto", true, false, false, 30, false},
      {"10% of packets lost", "auto", true, false, false, 100, false},
  };
  int passed = 0, failed = 0, unavailable = 0;
  for (const Case& c : cases) {
    Log("self-test: case '%s'", c.name);
    const Outcome o = RunCase(c, dir, eventType);
    // Which encoder family actually ran (a forced one that isn't in this PC falls back to software).
    const std::string enc = o.encoder;
    const bool isNv = enc.find("nvenc") != std::string::npos, isAmf = enc.find("amf") != std::string::npos;
    const bool isSoft = enc.find("@cpu") != std::string::npos, isMf = enc.find("_mf") != std::string::npos && !isSoft;
    const std::string v = c.vendor;
    bool wanted = v == "auto" || (v == "nvidia" && isNv) || (v == "amd" && isAmf) || (v == "intel" && isMf) || (v == "software" && isSoft);
    if (c.chroma444) wanted = o.stats.chroma444;
    if (c.tenBit) wanted = enc.find("10-bit") != std::string::npos && o.stats.decoder.find("10-bit") != std::string::npos;
    if (c.av1) wanted = enc.find("av1") != std::string::npos && o.stats.decoder.find("AV1") != std::string::npos;
    const bool flowing = o.connected && o.frames >= 60;  // about a second's worth over the five measured
    const char* verdict;
    if (c.approval == 1) {
      const bool ok = flowing && o.approvedList.find("127.0.0.1") != std::string::npos;
      verdict = ok ? "PASS" : "FAIL";
      ++(ok ? passed : failed);
    } else if (c.approval == 2) {
      const bool ok = !o.connected && o.message.find("not approved") != std::string::npos &&
                      o.approvedList.find("127.0.0.1") == std::string::npos;
      verdict = ok ? "PASS (refused, as it should be)" : "FAIL";
      ++(ok ? passed : failed);
    } else if (c.record) {
      const bool ok = flowing && o.recordedFrames >= 120 && o.recW == o.stats.width && o.recH == o.stats.height;
      verdict = ok ? "PASS" : "FAIL";
      ++(ok ? passed : failed);
    } else if (flowing && wanted) { verdict = "PASS"; ++passed; }
    else if (c.optional && !wanted && (flowing || !o.connected)) { verdict = "NOT AVAILABLE on this PC"; ++unavailable; }
    else { verdict = "FAIL"; ++failed; }
    char line[700];
    snprintf(line, sizeof(line),
             "%-28s %s\r\n    encoder: %s | decoder: %s | %dx%d | frames shown: %d | %.0f fps | %.1f Mbps | loss seen: %.1f%% | "
             "frames repaired: %llu | keyframe requests: %llu | bitrate target at the end: %d of 20 Mbps%s%s%s\r\n",
             c.name, verdict, enc.empty() ? "-" : enc.c_str(), o.stats.decoder.empty() ? "-" : o.stats.decoder.c_str(), o.stats.width,
             o.stats.height, o.frames, o.stats.fps, o.stats.mbps, o.stats.lossPct, (unsigned long long)o.stats.framesRecovered,
             (unsigned long long)o.stats.keyframeRequests, o.targetKbps / 1000, o.message.empty() ? "" : " | ", o.message.c_str(),
             c.record ? (" | frames read back from the file: " + std::to_string(o.recordedFrames) + " at " + std::to_string(o.recW) + "x" +
                         std::to_string(o.recH)).c_str()
                      : "");
    write(line, true);
    Log("self-test: %s -> %s", c.name, verdict);
  }
  char tail[256];
  snprintf(tail, sizeof(tail), "\r\nRESULT: %d passed, %d failed, %d not available on this PC. FINISHED.\r\nDetails: %s\\selftest.log\r\n", passed,
           failed, unavailable, dir.c_str());
  write(tail, true);
  SDL_Quit();
  return failed ? 1 : 0;
}

}  // namespace td
