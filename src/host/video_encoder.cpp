#include "video_encoder.h"
#include <algorithm>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <cstring>

#include "../common/util.h"

namespace td {

using Microsoft::WRL::ComPtr;

static void SetOpt(AVCodecContext* c, const char* k, const char* v) {
  av_opt_set(c->priv_data, k, v, 0);  // unknown options are simply ignored
}

static void ApplyEncoderOptions(AVCodecContext* c, const std::string& name, EncodeQuality q) {
  const int qi = (int)q;
  if (name.find("nvenc") != std::string::npos) {
    // Lowest Latency keeps NVENC's fastest path; Balanced/Quality spend more GPU
    // time per frame (still well under 8 ms on RTX cards) for visibly sharper detail.
    const char* presets[] = {"p1", "p4", "p6"};
    SetOpt(c, "preset", presets[qi]);
    SetOpt(c, "tune", q == EncodeQuality::LowLatency ? "ull" : "ll");
    SetOpt(c, "zerolatency", "1");
    SetOpt(c, "delay", "0");
    SetOpt(c, "rc", "cbr");
    SetOpt(c, "forced-idr", "1");
    SetOpt(c, "rc-lookahead", "0");
    if (q != EncodeQuality::LowLatency) {
      SetOpt(c, "multipass", "qres");   // quarter-res first pass: better bit allocation
      SetOpt(c, "spatial-aq", "1");      // more bits to flat areas/text, fewer to noise
      SetOpt(c, "aq-strength", "8");
    }
    if (q == EncodeQuality::Quality) SetOpt(c, "temporal-aq", "1");
  } else if (name.find("amf") != std::string::npos) {
    SetOpt(c, "usage", q == EncodeQuality::LowLatency ? "ultralowlatency" : "lowlatency");
    const char* quality[] = {"speed", "balanced", "quality"};
    SetOpt(c, "quality", quality[qi]);
    SetOpt(c, "rc", "cbr");
    SetOpt(c, "header_insertion_mode", "idr");
    SetOpt(c, "forced_idr", "1");
    if (q != EncodeQuality::LowLatency) SetOpt(c, "vbaq", "1");
  } else if (name.find("qsv") != std::string::npos) {
    const char* presets[] = {"veryfast", "faster", "medium"};
    SetOpt(c, "preset", presets[qi]);
    SetOpt(c, "async_depth", "1");
    SetOpt(c, "look_ahead", "0");
    SetOpt(c, "forced_idr", "1");
  } else if (name.find("_mf") != std::string::npos) {  // Media Foundation (Intel, others)
    SetOpt(c, "rate_control", "cbr");
    SetOpt(c, "scenario", "display_remoting");
    SetOpt(c, "hw_encoding", name.find("@cpu") == std::string::npos ? "1" : "0");
  } else {  // libx264
    const char* presets[] = {"ultrafast", "superfast", "veryfast"};
    SetOpt(c, "preset", presets[qi]);
    SetOpt(c, "tune", "zerolatency");
    SetOpt(c, "forced-idr", "1");
  }
}

// Size of the rate-control buffer in frames. Bigger lets detailed or
// fast-moving frames borrow bits (sharper), at the cost of occasional
// larger frames (a little more latency on slow links).
// (Counted in frames at 60 fps; at higher rates the callers scale it up so the allowance stays
// the same length of time. Otherwise full frames at 120 fps get half the data and look coarse.)
static double VbvFrames(EncodeQuality q) {
  switch (q) {
    case EncodeQuality::LowLatency: return 1.5;
    case EncodeQuality::Balanced: return 4.0;
    case EncodeQuality::Quality: return 8.0;
  }
  return 4.0;
}

bool VideoEncoder::Init(ID3D11Device* dev, ID3D11DeviceContext* ctx, const EncoderSettings& s) {
  Shutdown();
  dev_ = dev;
  ctx_ = ctx;
  s_ = s;
  s_.width &= ~1;  // 4:2:0 needs even dimensions
  s_.height &= ~1;
  pkt_ = av_packet_alloc();

  // Which encoder goes with which GPU:
  //   NVIDIA  nvenc  takes the captured picture straight from the GPU (zero-copy)
  //   AMD     amf    same
  //   Intel   Windows' own encoder interface (Media Foundation), which uses the
  //           GPU's encoder; the picture is converted on the CPU first
  //   none    the same interface with Windows' software encoder ("@cpu")
  // An encoder for a GPU that isn't there simply fails to open and the next is tried.
  struct Candidate { const char* name; bool gpu; bool hevc; };
  std::vector<Candidate> list;
  const std::string& want = s.vendor;
  auto wants = [&](const char* v) { return want.empty() || want == "auto" || want == v; };
  auto add = [&](bool hevc) {
    if (wants("nvidia")) list.push_back({hevc ? "hevc_nvenc" : "h264_nvenc", true, hevc});
    if (wants("amd")) list.push_back({hevc ? "hevc_amf" : "h264_amf", true, hevc});
    if (wants("nvidia")) list.push_back({hevc ? "hevc_nvenc" : "h264_nvenc", false, hevc});
    if (wants("amd")) list.push_back({hevc ? "hevc_amf" : "h264_amf", false, hevc});
    if (wants("intel")) list.push_back({hevc ? "hevc_mf" : "h264_mf", false, hevc});
    if (!hevc && wants("software")) list.push_back({"h264_mf@cpu", false, false});
  };
  av1_ = false;
  if (s.chroma444 && wants("nvidia")) {
    hevc_ = false;
    if (TryOpen("h264_nvenc", true, true)) {
      Log("encoder: h264_nvenc 4:4:4 (D3D11 zero-copy) %dx%d@%d %d kbps", s_.width, s_.height, s_.fps, s_.bitrateKbps);
      return true;
    }
    Log("encoder: 4:4:4 needs an NVIDIA GPU on the host; using normal 4:2:0 colour");
  }
  if (s.av1) {
    // AV1 exists only in hardware here, so a GPU without it just moves on to H.265/H.264 below.
    struct { const char* name; const char* vendor; bool gpu; } av1s[] = {
        {"av1_nvenc", "nvidia", true}, {"av1_amf", "amd", true}, {"av1_nvenc", "nvidia", false}, {"av1_amf", "amd", false}};
    for (auto& a : av1s) {
      if (!wants(a.vendor)) continue;
      hevc_ = false;
      if (TryOpen(a.name, a.gpu)) {
        av1_ = true;
        Log("encoder: %s (%s input) %dx%d@%d %d kbps", a.name, a.gpu ? "D3D11 zero-copy" : "NV12", s_.width, s_.height, s_.fps,
            s_.bitrateKbps);
        return true;
      }
    }
    Log("encoder: no AV1 encoder in this PC's graphics card; using H.265/H.264");
  }
  if (s.hevc) add(true);
  add(false);
  // A forced choice that doesn't work on this PC must not leave the guest with a black screen.
  if (!wants("software")) list.push_back({"h264_mf@cpu", false, false});

  for (auto& cand : list) {
    hevc_ = cand.hevc;
    if (TryOpen(cand.name, cand.gpu)) {
      Log("encoder: %s (%s input) %dx%d@%d %d kbps", cand.name, cand.gpu ? "D3D11 zero-copy" : "NV12",
          s_.width, s_.height, s_.fps, s_.bitrateKbps);
      return true;
    }
  }
  Log("encoder: no usable encoder found");
  return false;
}

bool VideoEncoder::TryOpen(const char* name, bool gpuInput, bool chroma444) {
  Cleanup();
  is444_ = false;
  is10_ = false;
  std::string codecName = name;
  codecName = codecName.substr(0, codecName.find('@'));  // "h264_mf@cpu" is h264_mf in software mode
  const AVCodec* codec = avcodec_find_encoder_by_name(codecName.c_str());
  if (!codec) return false;
  c_ = avcodec_alloc_context3(codec);
  c_->width = s_.width;
  c_->height = s_.height;
  c_->time_base = AVRational{1, s_.fps};
  c_->framerate = AVRational{s_.fps, 1};
  c_->bit_rate = (int64_t)s_.bitrateKbps * 1000;
  c_->rc_max_rate = c_->bit_rate;
  c_->rc_buffer_size = (int)(c_->bit_rate / s_.fps * VbvFrames(s_.quality) * std::max(1.0, s_.fps / 60.0));
  c_->gop_size = s_.fps * 120;  // keyframes come on request, not on a timer
  c_->max_b_frames = 0;
  c_->flags |= AV_CODEC_FLAG_LOW_DELAY;
  c_->colorspace = AVCOL_SPC_BT709;
  c_->color_primaries = AVCOL_PRI_BT709;
  c_->color_trc = AVCOL_TRC_BT709;
  c_->color_range = AVCOL_RANGE_MPEG;
  ApplyEncoderOptions(c_, name, s_.quality);
  if (chroma444) {
    SetOpt(c_, "rgb_mode", "yuv444");
    SetOpt(c_, "profile", "high444p");
    c_->slices = 6;
  }
  // 10-bit from the normal 8-bit desktop picture: the encoder works at higher precision, which is
  // what removes most banding. (A true HDR picture would need a different capture path.)
  bool want10 = s_.tenBit && tenBitTry_ && !chroma444 && codecName.find("nvenc") != std::string::npos &&
                codecName.find("h264") == std::string::npos;
  if (want10 && av_opt_set(c_->priv_data, "highbitdepth", "1", 0) < 0) want10 = false;

  if (gpuInput) {
    hwDevice_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    auto* dc = (AVHWDeviceContext*)hwDevice_->data;
    auto* d3d = (AVD3D11VADeviceContext*)dc->hwctx;
    d3d->device = dev_.Get();
    d3d->device->AddRef();  // FFmpeg releases it when the context is freed
    if (av_hwdevice_ctx_init(hwDevice_) < 0) {
      Cleanup();
      return false;
    }
    hwFrames_ = av_hwframe_ctx_alloc(hwDevice_);
    auto* fc = (AVHWFramesContext*)hwFrames_->data;
    fc->format = AV_PIX_FMT_D3D11;
    fc->sw_format = AV_PIX_FMT_BGRA;
    fc->width = s_.width;
    fc->height = s_.height;
    fc->initial_pool_size = 8;
    ((AVD3D11VAFramesContext*)fc->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
    if (av_hwframe_ctx_init(hwFrames_) < 0) {
      Cleanup();
      return false;
    }
    c_->pix_fmt = AV_PIX_FMT_D3D11;
    c_->sw_pix_fmt = AV_PIX_FMT_BGRA;
    c_->hw_frames_ctx = av_buffer_ref(hwFrames_);
  } else {
    c_->pix_fmt = AV_PIX_FMT_NV12;
  }

  if (avcodec_open2(c_, codec, nullptr) < 0) {
    Cleanup();
    if (want10) {  // this graphics card can't do 10-bit: same encoder again in 8-bit
      tenBitTry_ = false;
      const bool ok = TryOpen(name, gpuInput, chroma444);
      tenBitTry_ = true;
      return ok;
    }
    return false;
  }
  gpu_ = gpuInput;
  is444_ = chroma444;
  is10_ = want10;
  name_ = chroma444 ? std::string(name) + " 4:4:4" : want10 ? std::string(name) + " 10-bit" : name;
  firstFrame_ = true;
  pts_ = 0;
  return true;
}

void VideoEncoder::Cleanup() {
  if (c_) avcodec_free_context(&c_);
  if (hwFrames_) av_buffer_unref(&hwFrames_);
  if (hwDevice_) av_buffer_unref(&hwDevice_);
  if (sws_) sws_freeContext(sws_);
  sws_ = nullptr;
  staging_.Reset();
  gpu_ = false;
}

void VideoEncoder::Shutdown() {
  Cleanup();
  if (pkt_) av_packet_free(&pkt_);
  dev_.Reset();
  ctx_.Reset();
  name_.clear();
}

void VideoEncoder::SetBitrate(int kbps) {
  if (!c_ || kbps == s_.bitrateKbps) return;
  s_.bitrateKbps = kbps;
  // NVENC/AMF pick this up on the next frame without a keyframe.
  c_->bit_rate = (int64_t)kbps * 1000;
  c_->rc_max_rate = c_->bit_rate;
  c_->rc_buffer_size = (int)(c_->bit_rate / s_.fps * VbvFrames(s_.quality) * std::max(1.0, s_.fps / 60.0));
}

bool VideoEncoder::Encode(ID3D11Texture2D* src, bool forceKey, std::vector<EncodedPacket>& out) {
  if (!c_ || !src) return false;
  AVFrame* f = av_frame_alloc();
  bool ok = false;

  if (gpu_) {
    if (av_hwframe_get_buffer(hwFrames_, f, 0) == 0) {
      auto* dst = (ID3D11Texture2D*)f->data[0];
      UINT slice = (UINT)(intptr_t)f->data[1];
      auto* d3d = (AVD3D11VADeviceContext*)((AVHWDeviceContext*)hwDevice_->data)->hwctx;
      D3D11_BOX box{0, 0, 0, (UINT)s_.width, (UINT)s_.height, 1};
      d3d->lock(d3d->lock_ctx);
      ctx_->CopySubresourceRegion(dst, slice, 0, 0, 0, src, 0, &box);
      d3d->unlock(d3d->lock_ctx);
      ok = EncodeFrame(f, forceKey, out);
    }
    if (!ok && firstFrame_) {
      // Some drivers accept the D3D11 setup but fail on the first frame.
      std::string n = name_;
      av_frame_free(&f);
      if (is444_) {
        // No CPU path for 4:4:4: start over with normal colour.
        Log("encoder: 4:4:4 was rejected by the GPU driver, using normal 4:2:0 colour");
        EncoderSettings s = s_;
        s.chroma444 = false;
        ComPtr<ID3D11Device> dev = dev_;
        ComPtr<ID3D11DeviceContext> ctx = ctx_;
        if (!Init(dev.Get(), ctx.Get(), s)) return false;
        return Encode(src, true, out);
      }
      Log("encoder: %s rejected D3D11 input, retrying with NV12 input", n.c_str());
      if (!TryOpen(n.c_str(), false)) return false;
      return Encode(src, true, out);
    }
  } else {
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    if (!staging_) {
      D3D11_TEXTURE2D_DESC sd = d;
      sd.Usage = D3D11_USAGE_STAGING;
      sd.BindFlags = 0;
      sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      sd.MiscFlags = 0;
      if (FAILED(dev_->CreateTexture2D(&sd, nullptr, &staging_))) {
        av_frame_free(&f);
        return false;
      }
    }
    ctx_->CopyResource(staging_.Get(), src);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) {
      f->format = AV_PIX_FMT_NV12;
      f->width = s_.width;
      f->height = s_.height;
      if (av_frame_get_buffer(f, 0) == 0) {
        sws_ = sws_getCachedContext(sws_, s_.width, s_.height, AV_PIX_FMT_BGRA, s_.width, s_.height,
                                    AV_PIX_FMT_NV12, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        if (sws_) {
          const int* coefs = sws_getCoefficients(SWS_CS_ITU709);
          sws_setColorspaceDetails(sws_, coefs, 0, coefs, 0, 0, 1 << 16, 1 << 16);
          const uint8_t* srcData[4] = {(const uint8_t*)m.pData, nullptr, nullptr, nullptr};
          int srcStride[4] = {(int)m.RowPitch, 0, 0, 0};
          sws_scale(sws_, srcData, srcStride, 0, s_.height, f->data, f->linesize);
          ctx_->Unmap(staging_.Get(), 0);
          ok = EncodeFrame(f, forceKey, out);
        } else {
          ctx_->Unmap(staging_.Get(), 0);
        }
      } else {
        ctx_->Unmap(staging_.Get(), 0);
      }
    }
  }
  av_frame_free(&f);
  if (ok) firstFrame_ = false;
  return ok;
}

bool VideoEncoder::EncodeFrame(AVFrame* f, bool forceKey, std::vector<EncodedPacket>& out) {
  f->pts = pts_++;
  f->pict_type = (forceKey || firstFrame_) ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
  f->colorspace = AVCOL_SPC_BT709;
  f->color_range = AVCOL_RANGE_MPEG;
  if (avcodec_send_frame(c_, f) < 0) return false;
  for (;;) {
    int r = avcodec_receive_packet(c_, pkt_);
    if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
    if (r < 0) return false;
    EncodedPacket p;
    p.data.assign(pkt_->data, pkt_->data + pkt_->size);
    p.key = (pkt_->flags & AV_PKT_FLAG_KEY) != 0;
    out.push_back(std::move(p));
    av_packet_unref(pkt_);
  }
  return true;
}

}  // namespace td
