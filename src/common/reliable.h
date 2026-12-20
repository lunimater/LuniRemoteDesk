// A small reliable, ordered message channel on top of the encrypted UDP
// session. Video and audio stay unreliable (late data is useless), but
// clipboard contents, files and cursor shapes must arrive complete.
//
// Messages are framed into one byte stream ([type][len][payload]) which is cut
// into numbered packets. The receiver acknowledges with a cumulative ack plus
// a 64-packet selective-ack bitmap; the sender retransmits on timeout or after
// three later packets were acknowledged. A window and a rate limit keep big
// transfers from starving the video stream.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

#include "protocol.h"

namespace td {

#pragma pack(push, 1)
struct RelHeader {
  uint32_t seq;   // packet number of the data in this packet (if any)
  uint32_t ack;   // next packet number the sender of this header expects
  uint64_t sack;  // bit i: packet ack+1+i already received
  uint8_t flags;  // bit 0: carries data
};
#pragma pack(pop)
constexpr size_t kRelChunk = kMaxPayload - sizeof(RelHeader);
constexpr size_t kRelMaxMessage = 96u * 1024 * 1024;

class ReliableChannel {
 public:
  using Handler = std::function<void(uint8_t type, std::vector<uint8_t>& data)>;
  using Sender = std::function<void(const uint8_t* payload, size_t len)>;

  void Reset();
  // Queues one message. Thread-safe. False if it is too large.
  bool Send(uint8_t type, const void* data, size_t len);
  // Bytes queued or in flight (for back-pressure on large transfers).
  size_t Backlog();
  void SetRateLimit(size_t bytesPerSec) { rate_ = bytesPerSec; }

  // Both called from the network thread.
  void OnPacket(const uint8_t* p, size_t n, uint64_t nowUs, const Handler& handler);
  void Tick(uint64_t nowUs, const Sender& send);

 private:
  struct Out {
    uint32_t seq;
    std::vector<uint8_t> data;
    uint64_t sentUs = 0;
    int sends = 0;
    bool acked = false;
  };
  void Emit(const Out* o, const Sender& send);

  std::mutex mu_;
  // send side
  std::deque<std::vector<uint8_t>> msgs_;  // framed messages not yet packetised
  size_t msgOff_ = 0, queuedBytes_ = 0, inflightBytes_ = 0;
  std::deque<Out> out_;
  uint32_t nextSeq_ = 0, fastRetxSeq_ = 0xFFFFFFFF;
  double cwnd_ = 16, srttUs_ = 0;
  std::atomic<size_t> rate_{2500000};  // 20 Mbit/s
  double tokens_ = 0;
  uint64_t lastRefillUs_ = 0;
  // receive side
  uint32_t recvNext_ = 0;
  std::map<uint32_t, std::vector<uint8_t>> ooo_;
  std::vector<uint8_t> stream_;
  size_t streamOff_ = 0;
  bool ackDirty_ = false;
};

}  // namespace td
