#include "audio_player.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}

#include <cstring>

#include "../common/util.h"

namespace td {

bool AudioPlayer::Init() {
  Shutdown();
  if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
  SDL_AudioSpec want{}, have{};
  want.freq = 48000;
  want.format = AUDIO_F32SYS;
  want.channels = 2;
  want.samples = 256;
  dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
  if (!dev_) {
    Log("client: no audio output (%s)", SDL_GetError());
    return false;
  }
  SDL_PauseAudioDevice(dev_, 0);

  const AVCodec* dec = avcodec_find_decoder_by_name("libopus");
  if (!dec) dec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
  if (dec) {
    opus_ = avcodec_alloc_context3(dec);
    opus_->sample_rate = 48000;
    av_channel_layout_default(&opus_->ch_layout, 2);
    opus_->request_sample_fmt = AV_SAMPLE_FMT_FLT;
    if (avcodec_open2(opus_, dec, nullptr) < 0) avcodec_free_context(&opus_);
  }
  pkt_ = av_packet_alloc();
  frame_ = av_frame_alloc();
  return true;
}

void AudioPlayer::Shutdown() {
  if (dev_) SDL_CloseAudioDevice(dev_);
  dev_ = 0;
  if (opus_) avcodec_free_context(&opus_);
  if (pkt_) av_packet_free(&pkt_);
  if (frame_) av_frame_free(&frame_);
}

void AudioPlayer::Push(AudioCodec codec, const uint8_t* data, size_t len) {
  if (!dev_) return;
  buf_.clear();
  if (codec == AudioCodec::PCM16) {
    const int16_t* s = (const int16_t*)data;
    for (size_t i = 0; i < len / 2; ++i) buf_.push_back(s[i] / 32768.f);
  } else {
    if (!opus_ || av_new_packet(pkt_, (int)len) < 0) return;
    memcpy(pkt_->data, data, len);
    if (avcodec_send_packet(opus_, pkt_) == 0) {
      while (avcodec_receive_frame(opus_, frame_) == 0) {
        int n = frame_->nb_samples, ch = frame_->ch_layout.nb_channels;
        for (int i = 0; i < n; ++i) {
          for (int c = 0; c < 2; ++c) {
            int sc = c < ch ? c : 0;
            float v = 0;
            switch (frame_->format) {
              case AV_SAMPLE_FMT_FLT: v = ((float*)frame_->data[0])[i * ch + sc]; break;
              case AV_SAMPLE_FMT_FLTP: v = ((float*)frame_->data[sc])[i]; break;
              case AV_SAMPLE_FMT_S16: v = ((int16_t*)frame_->data[0])[i * ch + sc] / 32768.f; break;
              default: break;
            }
            buf_.push_back(v);
          }
        }
        av_frame_unref(frame_);
      }
    }
    av_packet_unref(pkt_);
  }
  // Keep latency bounded: if the queue grows past 80 ms, drop it and resync.
  const Uint32 maxQueued = 48000 * 2 * sizeof(float) * 80 / 1000;
  if (SDL_GetQueuedAudioSize(dev_) > maxQueued) SDL_ClearQueuedAudio(dev_);
  if (!buf_.empty()) SDL_QueueAudio(dev_, buf_.data(), (Uint32)(buf_.size() * sizeof(float)));
}

}  // namespace td
