#include "video_decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

#include <emmintrin.h>
#include <algorithm>
#include <cstring>
#include <thread>
#include <vector>

#include "../common/util.h"

namespace td {

static AVPixelFormat PickHwFormat(AVCodecContext*, const AVPixelFormat* fmts) {
  for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
    if (*p == AV_PIX_FMT_D3D11) return *p;
  return fmts[0];  // stream not supported by the GPU decoder: software
}

// Full-resolution colour (4:4:4) to BGRA, BT.709, split over a few threads.
static void ConvertRows(const AVFrame* f, AVFrame* out, int y0, int y1, bool full) {
  const int w = f->width;
  // Fixed point (x256). Limited range: Y 16-235, C 16-240. Full range: 0-255.
  const int yk = full ? 256 : 298, yo = full ? 0 : 16;
  const int rv = full ? 403 : 459, gu = full ? 48 : 55, gv = full ? 120 : 136, bu = full ? 475 : 541;
  for (int y = y0; y < y1; ++y) {
    const uint8_t* py = f->data[0] + (ptrdiff_t)y * f->linesize[0];
    const uint8_t* pu = f->data[1] + (ptrdiff_t)y * f->linesize[1];
    const uint8_t* pv = f->data[2] + (ptrdiff_t)y * f->linesize[2];
    uint8_t* d = out->data[0] + (ptrdiff_t)y * out->linesize[0];
    for (int x = 0; x < w; ++x) {
      const int c = (py[x] - yo) * yk + 128, u = pu[x] - 128, v = pv[x] - 128;
      int r = (c + rv * v) >> 8, g = (c - gu * u - gv * v) >> 8, b = (c + bu * u) >> 8;
      d[x * 4 + 0] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
      d[x * 4 + 1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
      d[x * 4 + 2] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
      d[x * 4 + 3] = 255;
    }
  }
}

static AVFrame* Yuv444ToBgra(const AVFrame* f) {
  AVFrame* out = av_frame_alloc();
  out->format = AV_PIX_FMT_BGRA;
  out->width = f->width;
  out->height = f->height;
  if (av_frame_get_buffer(out, 0) < 0) {
    av_frame_free(&out);
    return nullptr;
  }
  const bool full = f->format == AV_PIX_FMT_YUVJ444P || f->color_range == AVCOL_RANGE_JPEG;
  const int parts = f->height >= 720 ? 4 : 1;
  std::vector<std::thread> workers;
  for (int i = 1; i < parts; ++i)
    workers.emplace_back(ConvertRows, f, out, f->height * i / parts, f->height * (i + 1) / parts, full);
  ConvertRows(f, out, 0, f->height / parts, full);
  for (auto& t : workers) t.join();
  return out;
}

bool VideoDecoder::Init(int hevc, bool allowHardware) {
  Shutdown();
  const bool av1 = hevc == 2;
  const AVCodec* codec = avcodec_find_decoder(av1 ? AV_CODEC_ID_AV1 : hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
  if (!codec) return false;
  if (av1 && !allowHardware) return false;  // there is no software AV1 decoder in this build
  c_ = avcodec_alloc_context3(codec);
  c_->flags |= AV_CODEC_FLAG_LOW_DELAY;
  // No AV_CODEC_FLAG2_FAST here. With several slices per frame (the 4:4:4 "sharp text" stream has six)
  // that flag makes the H.264 decoder skip the smoothing across slice edges. The result is no longer
  // exactly what the encoder expects, the difference builds up from frame to frame, and it shows as
  // discoloured (pink/green) patches until the next full frame.
  if (allowHardware && av_hwdevice_ctx_create(&hw_, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) == 0) {
    c_->hw_device_ctx = av_buffer_ref(hw_);
    c_->get_format = PickHwFormat;
    c_->thread_count = 1;  // frame threads add a frame of latency each
  } else {
    c_->thread_type = FF_THREAD_SLICE;
    c_->thread_count = 0;
  }
  if (avcodec_open2(c_, codec, nullptr) < 0) {
    Shutdown();
    if (allowHardware && !av1) return Init(hevc, false);
    return false;
  }
  if (av1 && !hw_) {
    Shutdown();
    return false;
  }
  pkt_ = av_packet_alloc();
  tenNoted_ = false;
  name_ = std::string(av1 ? "AV1" : hevc ? "HEVC" : "H.264") + (hw_ ? " (D3D11VA hardware)" : " (software)");
  Log("client: decoder %s", name_.c_str());
  return true;
}

void VideoDecoder::Shutdown() {
  if (c_) avcodec_free_context(&c_);
  if (hw_) av_buffer_unref(&hw_);
  if (pkt_) av_packet_free(&pkt_);
}

// A 10-bit picture as an 8-bit one the renderer can show (P010 -> NV12, yuv420p10 -> yuv420p).
// The screen is 8-bit anyway; what 10-bit buys is that the encoder's rounding errors, the cause
// of banding, are four times smaller before this last step.
// One row of 16-bit samples to 8-bit, 16 samples at a time.
static void Narrow16(const uint16_t* s, uint8_t* o, int n, int shift) {
  int x = 0;
  const __m128i count = _mm_cvtsi32_si128(shift);
  for (; x + 16 <= n; x += 16) {
    const __m128i a = _mm_srl_epi16(_mm_loadu_si128((const __m128i*)(s + x)), count);
    const __m128i b = _mm_srl_epi16(_mm_loadu_si128((const __m128i*)(s + x + 8)), count);
    _mm_storeu_si128((__m128i*)(o + x), _mm_packus_epi16(a, b));
  }
  for (; x < n; ++x) o[x] = (uint8_t)(s[x] >> shift);
}

static AVFrame* To8Bit(const AVFrame* src) {
  const bool p010 = src->format == AV_PIX_FMT_P010LE;
  AVFrame* dst = av_frame_alloc();
  dst->format = p010 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P;
  dst->width = src->width;
  dst->height = src->height;
  if (av_frame_get_buffer(dst, 32) < 0) {
    av_frame_free(&dst);
    return nullptr;
  }
  av_frame_copy_props(dst, src);
  const int shift = p010 ? 8 : 2;
  const int planes = p010 ? 2 : 3;
  // A 4K picture is 12 million samples, 60 or more times a second: share the rows between cores.
  const int parts = src->height >= 1000 ? (int)std::clamp(std::thread::hardware_concurrency(), 1u, 4u) : 1;
  auto band = [&](int part) {
    for (int p = 0; p < planes; ++p) {
      const int h = p == 0 ? src->height : (src->height + 1) / 2;
      const int w = p == 0 ? src->width : p010 ? ((src->width + 1) / 2) * 2 : (src->width + 1) / 2;  // samples per row
      for (int y = h * part / parts; y < h * (part + 1) / parts; ++y)
        Narrow16((const uint16_t*)(src->data[p] + (ptrdiff_t)y * src->linesize[p]), dst->data[p] + (ptrdiff_t)y * dst->linesize[p], w, shift);
    }
  };
  std::vector<std::thread> helpers;
  for (int i = 1; i < parts; ++i) helpers.emplace_back(band, i);
  band(0);
  for (auto& t : helpers) t.join();
  return dst;
}

AVFrame* VideoDecoder::Decode(const uint8_t* data, size_t len, bool show) {
  if (!c_) return nullptr;
  if (av_new_packet(pkt_, (int)len) < 0) return nullptr;
  memcpy(pkt_->data, data, len);
  int r = avcodec_send_packet(c_, pkt_);
  av_packet_unref(pkt_);
  if (r < 0) {
    corrupt_ = true;  // the decoder could not make sense of this frame
    return nullptr;
  }

  AVFrame* out = nullptr;
  AVFrame* f = av_frame_alloc();
  while (avcodec_receive_frame(c_, f) == 0) {
    av_frame_free(&out);
    if ((f->flags & AV_FRAME_FLAG_CORRUPT) || f->decode_error_flags) corrupt_ = true;  // patched-up picture
    if (!show) {
      av_frame_unref(f);
      continue;
    }
    if (f->format == AV_PIX_FMT_D3D11) {
      AVFrame* sw = av_frame_alloc();
      // The graphics card hands back NV12 for 8-bit video and P010 for 10-bit.
      const bool ten = f->hw_frames_ctx && ((AVHWFramesContext*)f->hw_frames_ctx->data)->sw_format == AV_PIX_FMT_P010LE;
      sw->format = ten ? AV_PIX_FMT_P010LE : AV_PIX_FMT_NV12;
      if (av_hwframe_transfer_data(sw, f, 0) == 0) {
        av_frame_copy_props(sw, f);
        if (ten) {
          out = To8Bit(sw);
          av_frame_free(&sw);
          Note10Bit();
        } else {
          out = sw;
        }
      } else {
        av_frame_free(&sw);
      }
      av_frame_unref(f);
    } else if (f->format == AV_PIX_FMT_YUV420P10LE || f->format == AV_PIX_FMT_P010LE) {
      out = To8Bit(f);
      Note10Bit();
      av_frame_unref(f);
    } else if (f->format == AV_PIX_FMT_YUV444P || f->format == AV_PIX_FMT_YUVJ444P) {
      out = Yuv444ToBgra(f);  // SDL has no 4:4:4 texture format
      av_frame_unref(f);
    } else {
      out = av_frame_clone(f);
      av_frame_unref(f);
    }
  }
  av_frame_free(&f);
  return out;
}

}  // namespace td
