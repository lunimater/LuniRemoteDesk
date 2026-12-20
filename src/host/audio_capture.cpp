#include "audio_capture.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <vector>

#include "../common/util.h"

using Microsoft::WRL::ComPtr;

// Process-loopback activation types (audioclientactivationparams.h, Windows
// 10 2004+), defined here so older SDKs/MinGW headers build too.
namespace {
struct LrdProcessLoopbackParams {
  DWORD TargetProcessId;
  int ProcessLoopbackMode;  // 0 = include target tree, 1 = exclude target tree
};
struct LrdActivationParams {
  int ActivationType;  // 1 = process loopback
  LrdProcessLoopbackParams ProcessLoopbackParams;
};

class ActivateHandler : public IActivateAudioInterfaceCompletionHandler {
 public:
  ActivateHandler() { done = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
  virtual ~ActivateHandler() { CloseHandle(done); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    // IAgileObject {94ea2b94-e9cc-49e0-c0ff-ee64ca8f5b90}: activation calls us back on any thread.
    static const GUID kAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler) || riid == kAgile) {
      *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&refs);
    if (!r) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
    IUnknown* unk = nullptr;
    HRESULT act = E_FAIL;
    if (SUCCEEDED(op->GetActivateResult(&act, &unk)) && SUCCEEDED(act) && unk) {
      unk->QueryInterface(__uuidof(IAudioClient), (void**)&client);
      unk->Release();
    }
    SetEvent(done);
    return S_OK;
  }
  HANDLE done;
  IAudioClient* client = nullptr;
  LONG refs = 1;
};

// Activates a loopback client for every process except this one.
bool ActivateProcessLoopback(ComPtr<IAudioClient>& out) {
  using ActivateFn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                      IActivateAudioInterfaceAsyncOperation**);
  HMODULE mod = LoadLibraryW(L"Mmdevapi.dll");
  auto activate = mod ? (ActivateFn)(void*)GetProcAddress(mod, "ActivateAudioInterfaceAsync") : nullptr;
  if (!activate) return false;
  LrdActivationParams params{};
  params.ActivationType = 1;
  params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
  params.ProcessLoopbackParams.ProcessLoopbackMode = 1;
  PROPVARIANT pv{};
  pv.vt = VT_BLOB;
  pv.blob.cbSize = sizeof(params);
  pv.blob.pBlobData = (BYTE*)&params;
  auto* handler = new ActivateHandler();
  IActivateAudioInterfaceAsyncOperation* op = nullptr;
  HRESULT hr = activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &pv, handler, &op);
  bool ok = false;
  if (SUCCEEDED(hr) && WaitForSingleObject(handler->done, 3000) == WAIT_OBJECT_0 && handler->client) {
    out.Attach(handler->client);
    handler->client = nullptr;
    ok = true;
  }
  if (op) op->Release();
  handler->Release();
  return ok;
}
}  // namespace

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, defined locally so no extra GUID lib is needed.
static const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

namespace td {

void AudioCapture::Start(AudioCodec preferred, Sink sink, bool preferProcessLoopback) {
  Stop();
  sink_ = std::move(sink);
  source_ = Source::Pending;
  run_ = true;
  th_ = std::thread([this, preferred, preferProcessLoopback] { Run(preferred, preferProcessLoopback); });
}

AudioCapture::Source AudioCapture::WaitForSource(int ms) const {
  for (int waited = 0; source_ == Source::Pending && waited < ms; waited += 20) Sleep(20);
  return source_;
}

void AudioCapture::Stop() {
  run_ = false;
  if (th_.joinable()) th_.join();
}

void AudioCapture::Run(AudioCodec preferred, bool preferProcess) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> cap;
    WAVEFORMATEX* mix = nullptr;
    HANDLE ready = nullptr;  // event used by process loopback

    if (preferProcess && ActivateProcessLoopback(client)) {
      // Process loopback has no mix format: we choose one (48 kHz s16 stereo).
      mix = (WAVEFORMATEX*)CoTaskMemAlloc(sizeof(WAVEFORMATEX));
      *mix = WAVEFORMATEX{};
      mix->wFormatTag = WAVE_FORMAT_PCM;
      mix->nChannels = 2;
      mix->nSamplesPerSec = 48000;
      mix->wBitsPerSample = 16;
      mix->nBlockAlign = 4;
      mix->nAvgBytesPerSec = 48000 * 4;
      ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                       AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0,
                                       mix, nullptr)) &&
          SUCCEEDED(client->SetEventHandle(ready)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&cap)))) {
        source_ = Source::ProcessLoopback;
      } else {
        client.Reset();
        cap.Reset();
        CoTaskMemFree(mix);
        mix = nullptr;
        CloseHandle(ready);
        ready = nullptr;
        Log("audio: per-app capture unavailable, using device loopback");
      }
    }
    if (source_ != Source::ProcessLoopback) {
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
          FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
          FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf())) ||
          FAILED(client->GetMixFormat(&mix)) ||
          FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 200000, 0, mix,
                                    nullptr)) ||
          FAILED(client->GetService(IID_PPV_ARGS(&cap)))) {
        Log("audio: WASAPI loopback init failed; streaming without audio");
        if (mix) CoTaskMemFree(mix);
        source_ = Source::Failed;
        CoUninitialize();
        return;
      }
      source_ = Source::DeviceLoopback;
    }

    AVSampleFormat inFmt = AV_SAMPLE_FMT_FLT;
    bool isFloat = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
      isFloat = ((WAVEFORMATEXTENSIBLE*)mix)->SubFormat == kSubtypeFloat;
    if (!isFloat) inFmt = mix->wBitsPerSample == 16 ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_S32;
    const int inCh = mix->nChannels, inRate = (int)mix->nSamplesPerSec, inBlock = mix->nBlockAlign;

    AVChannelLayout inLayout, outLayout;
    av_channel_layout_default(&inLayout, inCh);
    av_channel_layout_default(&outLayout, 2);
    SwrContext* swr = nullptr;
    swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_FLT, 48000, &inLayout, inFmt, inRate, 0, nullptr);
    swr_init(swr);

    // Encoder
    AudioCodec codec = preferred;
    AVCodecContext* enc = nullptr;
    int frameSamples = 240;  // 5 ms PCM fits in one datagram
    if (codec == AudioCodec::Opus) {
      const AVCodec* oc = avcodec_find_encoder_by_name("libopus");
      if (oc) {
        enc = avcodec_alloc_context3(oc);
        enc->sample_fmt = AV_SAMPLE_FMT_FLT;
        enc->sample_rate = 48000;
        av_channel_layout_copy(&enc->ch_layout, &outLayout);
        enc->bit_rate = 160000;
        av_opt_set(enc->priv_data, "application", "lowdelay", 0);
        av_opt_set(enc->priv_data, "frame_duration", "10", 0);
        if (avcodec_open2(enc, oc, nullptr) < 0) avcodec_free_context(&enc);
      }
      if (enc) {
        frameSamples = enc->frame_size > 0 ? enc->frame_size : 480;
      } else {
        Log("audio: libopus unavailable, sending uncompressed PCM");
        codec = AudioCodec::PCM16;
      }
    }
    Log("audio: %s %d Hz %d ch -> 48 kHz stereo %s",
        source_ == Source::ProcessLoopback ? "per-app capture (all apps)" : "device loopback", inRate, inCh,
        codec == AudioCodec::Opus ? "Opus" : "PCM");

    std::vector<float> fifo;
    std::vector<float> conv(48000);
    std::vector<uint8_t> zeros;
    AVPacket* pkt = av_packet_alloc();
    int64_t pts = 0;
    client->Start();

    while (run_) {
      if (ready) WaitForSingleObject(ready, 10); else Sleep(4);
      UINT32 next = 0;
      while (SUCCEEDED(cap->GetNextPacketSize(&next)) && next > 0) {
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
          zeros.assign((size_t)frames * inBlock, 0);
          data = zeros.data();
        }
        int maxOut = swr_get_out_samples(swr, (int)frames);
        if ((int)conv.size() < maxOut * 2) conv.resize(maxOut * 2);
        uint8_t* outp = (uint8_t*)conv.data();
        const uint8_t* inp = data;
        int got = swr_convert(swr, &outp, maxOut, &inp, (int)frames);
        if (got > 0) fifo.insert(fifo.end(), conv.begin(), conv.begin() + got * 2);
        cap->ReleaseBuffer(frames);
      }

      while ((int)fifo.size() >= frameSamples * 2) {
        if (codec == AudioCodec::Opus) {
          AVFrame* f = av_frame_alloc();
          f->nb_samples = frameSamples;
          f->format = AV_SAMPLE_FMT_FLT;
          f->sample_rate = 48000;
          av_channel_layout_copy(&f->ch_layout, &outLayout);
          av_frame_get_buffer(f, 0);
          memcpy(f->data[0], fifo.data(), frameSamples * 2 * sizeof(float));
          f->pts = pts;
          pts += frameSamples;
          if (avcodec_send_frame(enc, f) == 0) {
            while (avcodec_receive_packet(enc, pkt) == 0) {
              sink_(codec, pkt->data, pkt->size, frameSamples);
              av_packet_unref(pkt);
            }
          }
          av_frame_free(&f);
        } else {
          int16_t pcm[480];
          for (int i = 0; i < frameSamples * 2; ++i) {
            float v = fifo[i] * 32767.f;
            pcm[i] = (int16_t)(v > 32767.f ? 32767.f : v < -32768.f ? -32768.f : v);
          }
          sink_(codec, (const uint8_t*)pcm, frameSamples * 4, frameSamples);
        }
        fifo.erase(fifo.begin(), fifo.begin() + frameSamples * 2);
      }
      // Never let a backlog build up: audio latency matters more than gaps.
      if (fifo.size() > 48000 / 5 * 2) fifo.clear();
    }

    client->Stop();
    av_packet_free(&pkt);
    if (enc) avcodec_free_context(&enc);
    swr_free(&swr);
    CoTaskMemFree(mix);
    if (ready) CloseHandle(ready);
  }
  CoUninitialize();
}

}  // namespace td
