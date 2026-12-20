#include "reliable.h"

#include <algorithm>
#include <cstring>

namespace td {

void ReliableChannel::Reset() {
  std::lock_guard<std::mutex> lk(mu_);
  msgs_.clear();
  msgOff_ = queuedBytes_ = inflightBytes_ = 0;
  out_.clear();
  nextSeq_ = 0;
  fastRetxSeq_ = 0xFFFFFFFF;
  cwnd_ = 16;
  srttUs_ = 0;
  tokens_ = 0;
  lastRefillUs_ = 0;
  recvNext_ = 0;
  ooo_.clear();
  stream_.clear();
  streamOff_ = 0;
  ackDirty_ = false;
}

bool ReliableChannel::Send(uint8_t type, const void* data, size_t len) {
  if (len > kRelMaxMessage) return false;
  std::vector<uint8_t> m(5 + len);
  m[0] = type;
  const uint32_t l = (uint32_t)len;
  memcpy(&m[1], &l, 4);
  if (len) memcpy(&m[5], data, len);
  std::lock_guard<std::mutex> lk(mu_);
  queuedBytes_ += m.size();
  msgs_.push_back(std::move(m));
  return true;
}

size_t ReliableChannel::Backlog() {
  std::lock_guard<std::mutex> lk(mu_);
  return queuedBytes_ + inflightBytes_;
}

void ReliableChannel::OnPacket(const uint8_t* p, size_t n, uint64_t nowUs, const Handler& handler) {
  if (n < sizeof(RelHeader)) return;
  RelHeader h;
  memcpy(&h, p, sizeof(h));
  std::vector<std::pair<uint8_t, std::vector<uint8_t>>> ready;
  {
    std::lock_guard<std::mutex> lk(mu_);
    // ---- acknowledgements for what we sent
    int newlyAcked = 0;
    auto sample = [&](const Out& o) {
      if (o.sends != 1 || nowUs <= o.sentUs) return;
      const double rtt = (double)(nowUs - o.sentUs);
      srttUs_ = srttUs_ == 0 ? rtt : srttUs_ * 0.875 + rtt * 0.125;
    };
    while (!out_.empty() && (int32_t)(h.ack - out_.front().seq) > 0) {
      if (!out_.front().acked) {
        sample(out_.front());
        inflightBytes_ -= out_.front().data.size();
        ++newlyAcked;
      }
      out_.pop_front();
    }
    int sacked = 0;
    for (auto& o : out_) {
      const uint32_t d = o.seq - h.ack;
      if (d == 0 || d > 64) {
        if (d > 64) break;
        continue;
      }
      if (h.sack >> (d - 1) & 1) {
        ++sacked;
        if (!o.acked) {
          o.acked = true;
          sample(o);
          inflightBytes_ -= o.data.size();
          ++newlyAcked;
        }
      }
    }
    if (newlyAcked) cwnd_ = std::min(512.0, cwnd_ < 64 ? cwnd_ + newlyAcked : cwnd_ + newlyAcked / cwnd_);
    // Fast retransmit: later packets arrived but the oldest one did not.
    if (!out_.empty() && !out_.front().acked && sacked >= 3 && fastRetxSeq_ != out_.front().seq) {
      fastRetxSeq_ = out_.front().seq;
      out_.front().sentUs = 0;
      cwnd_ = std::max(8.0, cwnd_ * 0.7);
    }

    // ---- data for us
    if (h.flags & 1) {
      const uint8_t* d = p + sizeof(h);
      const size_t len = n - sizeof(h);
      const int32_t diff = (int32_t)(h.seq - recvNext_);
      ackDirty_ = true;
      if (diff == 0) {
        stream_.insert(stream_.end(), d, d + len);
        ++recvNext_;
        for (auto it = ooo_.begin(); it != ooo_.end() && it->first == recvNext_; it = ooo_.erase(it)) {
          stream_.insert(stream_.end(), it->second.begin(), it->second.end());
          ++recvNext_;
        }
      } else if (diff > 0 && diff < 4096) {
        ooo_.emplace(h.seq, std::vector<uint8_t>(d, d + len));
      }
      // Cut complete messages out of the stream.
      for (;;) {
        const size_t avail = stream_.size() - streamOff_;
        if (avail < 5) break;
        uint32_t len32;
        memcpy(&len32, &stream_[streamOff_ + 1], 4);
        if (len32 > kRelMaxMessage) {  // corrupt stream: cannot recover framing
          stream_.clear();
          streamOff_ = 0;
          break;
        }
        if (avail < 5 + (size_t)len32) break;
        ready.emplace_back(stream_[streamOff_],
                           std::vector<uint8_t>(stream_.begin() + streamOff_ + 5,
                                                stream_.begin() + streamOff_ + 5 + len32));
        streamOff_ += 5 + len32;
      }
      if (streamOff_ == stream_.size()) {
        stream_.clear();
        streamOff_ = 0;
      } else if (streamOff_ > (1u << 20)) {
        stream_.erase(stream_.begin(), stream_.begin() + streamOff_);
        streamOff_ = 0;
      }
    }
  }
  for (auto& m : ready) handler(m.first, m.second);
}

void ReliableChannel::Emit(const Out* o, const Sender& send) {
  uint8_t buf[kMaxPayload];
  RelHeader h{};
  h.seq = o ? o->seq : 0;
  h.ack = recvNext_;
  for (auto& kv : ooo_) {
    const uint32_t d = kv.first - recvNext_;
    if (d >= 1 && d <= 64) h.sack |= 1ull << (d - 1);
  }
  h.flags = o ? 1 : 0;
  memcpy(buf, &h, sizeof(h));
  size_t n = sizeof(h);
  if (o) {
    memcpy(buf + n, o->data.data(), o->data.size());
    n += o->data.size();
  }
  send(buf, n);
  ackDirty_ = false;
}

void ReliableChannel::Tick(uint64_t nowUs, const Sender& send) {
  std::lock_guard<std::mutex> lk(mu_);
  if (lastRefillUs_ == 0) lastRefillUs_ = nowUs;
  if (nowUs > lastRefillUs_) {
    const double rate = (double)rate_.load();
    tokens_ = std::min<double>(rate / 20, tokens_ + (double)(nowUs - lastRefillUs_) * rate / 1e6);
    lastRefillUs_ = nowUs;
  }
  const uint64_t rto = (uint64_t)std::clamp(srttUs_ * 2 + 20000, 40000.0, 500000.0);
  const uint64_t baseRto = srttUs_ == 0 ? 150000 : rto;

  // Retransmissions first.
  size_t idx = 0;
  bool timedOut = false;
  for (auto& o : out_) {
    if (idx++ >= (size_t)cwnd_ + 64) break;
    if (o.acked) continue;
    const uint64_t wait = baseRto * (uint64_t)std::min(std::max(o.sends, 1), 4);
    if (o.sentUs != 0 && nowUs - o.sentUs < wait) continue;
    if (tokens_ < 0) break;
    if (o.sentUs != 0) timedOut = true;
    o.sentUs = nowUs;
    ++o.sends;
    tokens_ -= (double)o.data.size();
    Emit(&o, send);
  }
  if (timedOut) cwnd_ = std::max(8.0, cwnd_ * 0.5);

  // New data.
  while (!msgs_.empty() && out_.size() < (size_t)cwnd_ && tokens_ > 0) {
    Out o;
    o.seq = nextSeq_++;
    o.data.reserve(kRelChunk);
    while (o.data.size() < kRelChunk && !msgs_.empty()) {
      auto& m = msgs_.front();
      const size_t take = std::min(kRelChunk - o.data.size(), m.size() - msgOff_);
      o.data.insert(o.data.end(), m.begin() + msgOff_, m.begin() + msgOff_ + take);
      msgOff_ += take;
      if (msgOff_ == m.size()) {
        msgs_.pop_front();
        msgOff_ = 0;
      }
    }
    queuedBytes_ -= o.data.size();
    inflightBytes_ += o.data.size();
    o.sentUs = nowUs;
    o.sends = 1;
    tokens_ -= (double)o.data.size();
    out_.push_back(std::move(o));
    Emit(&out_.back(), send);
  }
  if (ackDirty_) Emit(nullptr, send);
}

}  // namespace td
