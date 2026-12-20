#include "voice.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <cstring>

namespace td {

bool VoiceEncoder::Init() {
  Shutdown();
  const AVCodec* codec = avcodec_find_encoder_by_name("libopus");
  if (!codec) return false;
  c_ = avcodec_alloc_context3(codec);
  c_->sample_fmt = AV_SAMPLE_FMT_FLT;
  c_->sample_rate = 48000;
  av_channel_layout_default(&c_->ch_layout, 1);
  c_->bit_rate = 40000;
  av_opt_set(c_->priv_data, "application", "voip", 0);
  av_opt_set(c_->priv_data, "frame_duration", "20", 0);
  if (avcodec_open2(c_, codec, nullptr) < 0) {
    avcodec_free_context(&c_);
    return false;
  }
  pkt_ = av_packet_alloc();
  pts_ = 0;
  return true;
}

void VoiceEncoder::Shutdown() {
  if (c_) avcodec_free_context(&c_);
  if (pkt_) av_packet_free(&pkt_);
}

void VoiceEncoder::Encode(const float* pcm, std::vector<std::vector<uint8_t>>& out) {
  if (!c_) return;
  AVFrame* f = av_frame_alloc();
  f->nb_samples = kVoiceFrame;
  f->format = AV_SAMPLE_FMT_FLT;
  f->sample_rate = 48000;
  av_channel_layout_default(&f->ch_layout, 1);
  if (av_frame_get_buffer(f, 0) == 0) {
    memcpy(f->data[0], pcm, kVoiceFrame * sizeof(float));
    f->pts = pts_;
    pts_ += kVoiceFrame;
    if (avcodec_send_frame(c_, f) == 0) {
      while (avcodec_receive_packet(c_, pkt_) == 0) {
        out.emplace_back(pkt_->data, pkt_->data + pkt_->size);
        av_packet_unref(pkt_);
      }
    }
  }
  av_frame_free(&f);
}

bool VoiceDecoder::Init() {
  Shutdown();
  const AVCodec* codec = avcodec_find_decoder_by_name("libopus");
  if (!codec) codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
  if (!codec) return false;
  c_ = avcodec_alloc_context3(codec);
  c_->sample_rate = 48000;
  av_channel_layout_default(&c_->ch_layout, 1);
  c_->request_sample_fmt = AV_SAMPLE_FMT_FLT;
  if (avcodec_open2(c_, codec, nullptr) < 0) {
    avcodec_free_context(&c_);
    return false;
  }
  pkt_ = av_packet_alloc();
  frame_ = av_frame_alloc();
  return true;
}

void VoiceDecoder::Shutdown() {
  if (c_) avcodec_free_context(&c_);
  if (pkt_) av_packet_free(&pkt_);
  if (frame_) av_frame_free(&frame_);
}

void VoiceDecoder::Decode(const uint8_t* data, size_t len, std::vector<float>& out) {
  if (!c_ || av_new_packet(pkt_, (int)len) < 0) return;
  memcpy(pkt_->data, data, len);
  if (avcodec_send_packet(c_, pkt_) == 0) {
    while (avcodec_receive_frame(c_, frame_) == 0) {
      const int n = frame_->nb_samples, ch = frame_->ch_layout.nb_channels;
      for (int i = 0; i < n; ++i) {
        float v = 0;
        switch (frame_->format) {
          case AV_SAMPLE_FMT_FLT: v = ((float*)frame_->data[0])[i * ch]; break;
          case AV_SAMPLE_FMT_FLTP: v = ((float*)frame_->data[0])[i]; break;
          case AV_SAMPLE_FMT_S16: v = ((int16_t*)frame_->data[0])[i * ch] / 32768.f; break;
          case AV_SAMPLE_FMT_S16P: v = ((int16_t*)frame_->data[0])[i] / 32768.f; break;
          default: break;
        }
        out.push_back(v);
      }
      av_frame_unref(frame_);
    }
  }
  av_packet_unref(pkt_);
}

}  // namespace td
