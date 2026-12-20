#include "recorder.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
}

#include <cstring>

#include "../common/util.h"

namespace td {

namespace {
// The parameter sets (H.264: SPS/PPS, H.265: VPS/SPS/PPS) out of an Annex-B frame, still in
// Annex-B form. The container needs them up front to describe the stream.
std::vector<uint8_t> ParameterSets(const uint8_t* d, size_t n, bool hevc) {
  std::vector<uint8_t> out;
  size_t i = 0;
  auto startCode = [&](size_t p) -> int {
    if (p + 3 <= n && d[p] == 0 && d[p + 1] == 0 && d[p + 2] == 1) return 3;
    if (p + 4 <= n && d[p] == 0 && d[p + 1] == 0 && d[p + 2] == 0 && d[p + 3] == 1) return 4;
    return 0;
  };
  while (i < n) {
    const int sc = startCode(i);
    if (!sc) { ++i; continue; }
    const size_t nal = i + sc;
    size_t end = nal;
    while (end < n && !startCode(end)) ++end;
    if (nal < n) {
      const int type = hevc ? (d[nal] >> 1) & 0x3F : d[nal] & 0x1F;
      const bool keep = hevc ? (type >= 32 && type <= 34) : (type == 7 || type == 8);
      if (keep) {
        static const uint8_t code[4] = {0, 0, 0, 1};
        out.insert(out.end(), code, code + 4);
        out.insert(out.end(), d + nal, d + end);
      }
    }
    i = end;
  }
  return out;
}

// The sequence header out of an AV1 frame (a series of "OBUs", each with its own size).
std::vector<uint8_t> Av1SequenceHeader(const uint8_t* d, size_t n) {
  size_t i = 0;
  while (i < n) {
    const size_t start = i;
    const uint8_t h = d[i++];
    const int type = (h >> 3) & 0xF;
    if (h & 0x04) ++i;        // extension byte
    if (!(h & 0x02)) break;   // no size field: cannot walk further
    uint64_t size = 0;
    for (int k = 0; k < 8 && i < n; ++k) {
      const uint8_t b = d[i++];
      size |= (uint64_t)(b & 0x7F) << (7 * k);
      if (!(b & 0x80)) break;
    }
    if (i + size > n) break;
    if (type == 1) return std::vector<uint8_t>(d + start, d + i + size);
    i += (size_t)size;
  }
  return {};
}
}  // namespace

void Recorder::Start(const std::string& utf8Path) {
  std::lock_guard<std::mutex> lk(mu_);
  CloseLocked();
  path_ = utf8Path;
  error_.clear();
  wanted_ = true;
  bytes_ = 0;
  startUs_ = 0;
}

void Recorder::Stop() {
  std::lock_guard<std::mutex> lk(mu_);
  wanted_ = false;
  CloseLocked();
}

bool Recorder::Active() {
  std::lock_guard<std::mutex> lk(mu_);
  return wanted_;
}

double Recorder::Seconds() {
  std::lock_guard<std::mutex> lk(mu_);
  return fmt_ && startUs_ ? (NowUs() - startUs_) / 1e6 : 0;
}

uint64_t Recorder::Bytes() {
  std::lock_guard<std::mutex> lk(mu_);
  return bytes_;
}

std::string Recorder::Error() {
  std::lock_guard<std::mutex> lk(mu_);
  return error_;
}

void Recorder::CloseLocked() {
  if (!fmt_) return;
  av_write_trailer(fmt_);
  avio_closep(&fmt_->pb);
  avformat_free_context(fmt_);
  fmt_ = nullptr;
  Log("recording: saved %s (%.1f MB)", path_.c_str(), bytes_ / 1048576.0);
}

bool Recorder::Open(const uint8_t* key, size_t size, int codec, int width, int height) {
  std::vector<uint8_t> extra = codec == 2 ? Av1SequenceHeader(key, size) : ParameterSets(key, size, codec == 1);
  if (extra.empty() || width <= 0 || height <= 0) return false;  // not a usable first frame; wait for the next one
  if (avformat_alloc_output_context2(&fmt_, nullptr, "matroska", path_.c_str()) < 0 || !fmt_) {
    error_ = "Could not start the recording.";
    return false;
  }
  AVStream* v = avformat_new_stream(fmt_, nullptr);
  v->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
  v->codecpar->codec_id = codec == 2 ? AV_CODEC_ID_AV1 : codec == 1 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
  v->codecpar->width = width;
  v->codecpar->height = height;
  v->codecpar->extradata = (uint8_t*)av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE);
  memcpy(v->codecpar->extradata, extra.data(), extra.size());
  v->codecpar->extradata_size = (int)extra.size();
  v->time_base = AVRational{1, 1000};

  AVStream* a = avformat_new_stream(fmt_, nullptr);
  a->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
  a->codecpar->codec_id = AV_CODEC_ID_OPUS;
  a->codecpar->sample_rate = 48000;
  av_channel_layout_default(&a->codecpar->ch_layout, 2);
  static const uint8_t opusHead[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xBB, 0, 0, 0, 0, 0};
  a->codecpar->extradata = (uint8_t*)av_mallocz(sizeof(opusHead) + AV_INPUT_BUFFER_PADDING_SIZE);
  memcpy(a->codecpar->extradata, opusHead, sizeof(opusHead));
  a->codecpar->extradata_size = sizeof(opusHead);
  a->time_base = AVRational{1, 1000};

  if (avio_open(&fmt_->pb, path_.c_str(), AVIO_FLAG_WRITE) < 0) {
    error_ = "Could not create the video file.";
    avformat_free_context(fmt_);
    fmt_ = nullptr;
    return false;
  }
  if (avformat_write_header(fmt_, nullptr) < 0) {
    error_ = "Could not write the video file.";
    avio_closep(&fmt_->pb);
    avformat_free_context(fmt_);
    fmt_ = nullptr;
    return false;
  }
  codec_ = codec;
  width_ = width;
  height_ = height;
  startUs_ = NowUs();
  lastVideoPts_ = lastAudioPts_ = -1;
  Log("recording: started %s (%s %dx%d)", path_.c_str(), codec == 2 ? "AV1" : codec == 1 ? "H.265" : "H.264", width, height);
  return true;
}

void Recorder::OnVideo(const uint8_t* data, size_t size, bool key, int codec, int width, int height) {
  std::lock_guard<std::mutex> lk(mu_);
  if (!wanted_ || !size) return;
  // A change of codec or picture size (the host switched encoder, monitor or resolution) can't
  // continue in the same video track: finish this file and carry on in a new one.
  if (fmt_ && key && (codec != codec_ || width != width_ || height != height_)) {
    CloseLocked();
    const size_t dot = path_.rfind('.');
    path_ = path_.substr(0, dot) + " (2)" + (dot == std::string::npos ? "" : path_.substr(dot));
  }
  if (!fmt_) {
    if (!key) return;
    if (!Open(data, size, codec, width, height)) {
      if (!error_.empty()) wanted_ = false;
      return;
    }
  }
  if (codec != codec_) return;  // frames of the old kind still arriving
  AVPacket* pkt = av_packet_alloc();
  if (av_new_packet(pkt, (int)size) == 0) {
    memcpy(pkt->data, data, size);
    int64_t pts = (int64_t)((NowUs() - startUs_) / 1000);
    if (pts <= lastVideoPts_) pts = lastVideoPts_ + 1;
    lastVideoPts_ = pts;
    pkt->pts = pkt->dts = pts;
    pkt->stream_index = 0;
    if (key) pkt->flags |= AV_PKT_FLAG_KEY;
    if (av_interleaved_write_frame(fmt_, pkt) < 0) {
      error_ = "Writing the video file failed (disk full?). The recording was stopped.";
      wanted_ = false;
      CloseLocked();
    } else {
      bytes_ += size;
    }
  }
  av_packet_free(&pkt);
}

int CountRecordedFrames(const std::string& utf8Path, int* width, int* height) {
  AVFormatContext* in = nullptr;
  if (avformat_open_input(&in, utf8Path.c_str(), nullptr, nullptr) < 0) return -1;
  int video = -1, frames = 0;
  for (unsigned i = 0; i < in->nb_streams; ++i)
    if (in->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      video = (int)i;
      if (width) *width = in->streams[i]->codecpar->width;
      if (height) *height = in->streams[i]->codecpar->height;
    }
  AVPacket* pkt = av_packet_alloc();
  while (video >= 0 && av_read_frame(in, pkt) >= 0) {
    if (pkt->stream_index == video) ++frames;
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  avformat_close_input(&in);
  return video >= 0 ? frames : -1;
}

void Recorder::OnAudio(const uint8_t* opus, size_t size) {
  std::lock_guard<std::mutex> lk(mu_);
  if (!wanted_ || !fmt_ || !size) return;
  AVPacket* pkt = av_packet_alloc();
  if (av_new_packet(pkt, (int)size) == 0) {
    memcpy(pkt->data, opus, size);
    int64_t pts = (int64_t)((NowUs() - startUs_) / 1000);
    if (pts <= lastAudioPts_) pts = lastAudioPts_ + 1;
    lastAudioPts_ = pts;
    pkt->pts = pkt->dts = pts;
    pkt->stream_index = 1;
    pkt->flags |= AV_PKT_FLAG_KEY;
    if (av_interleaved_write_frame(fmt_, pkt) >= 0) bytes_ += size;
  }
  av_packet_free(&pkt);
}

}  // namespace td
