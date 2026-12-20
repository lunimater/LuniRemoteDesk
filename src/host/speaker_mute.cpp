#include "speaker_mute.h"

#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <functional>

#include "../common/util.h"

using Microsoft::WRL::ComPtr;

namespace td {

static bool WithEndpointVolume(const std::function<void(IAudioEndpointVolume*)>& fn) {
  HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool ok = false;
  {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioEndpointVolume> vol;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)vol.GetAddressOf()))) {
      fn(vol.Get());
      ok = true;
    }
  }
  if (SUCCEEDED(co)) CoUninitialize();
  return ok;
}

void SpeakerMute::RecoverIfNeeded() {
  if (marker_.empty() || GetFileAttributesW(Widen(marker_).c_str()) == INVALID_FILE_ATTRIBUTES) return;
  WithEndpointVolume([](IAudioEndpointVolume* v) { v->SetMute(FALSE, nullptr); });
  DeleteFileW(Widen(marker_).c_str());
  Log("audio: restored host speakers left muted by an earlier session");
}

bool SpeakerMute::Mute() {
  if (mutedByUs_) return true;
  bool done = false;
  WithEndpointVolume([&](IAudioEndpointVolume* v) {
    BOOL muted = FALSE;
    v->GetMute(&muted);
    if (!muted && SUCCEEDED(v->SetMute(TRUE, nullptr))) done = true;  // already muted by the user: leave it
  });
  if (done) {
    mutedByUs_ = true;
    if (!marker_.empty()) {
      HANDLE h = CreateFileW(Widen(marker_).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
      if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    Log("audio: host speakers muted for this session");
  }
  return done;
}

void SpeakerMute::Restore() {
  if (!mutedByUs_) return;
  WithEndpointVolume([](IAudioEndpointVolume* v) { v->SetMute(FALSE, nullptr); });
  mutedByUs_ = false;
  if (!marker_.empty()) DeleteFileW(Widen(marker_).c_str());
  Log("audio: host speakers unmuted");
}

}  // namespace td
