// Crypto via Windows CNG (bcrypt.dll): no third-party crypto dependency.
#pragma once
#include <windows.h>
#include <bcrypt.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "protocol.h"

namespace td {

bool RandomBytes(void* out, size_t n);
bool Pbkdf2Sha256(const std::string& password, const uint8_t* salt, size_t saltLen,
                  uint32_t iterations, uint8_t out[32]);
bool HmacSha256(const uint8_t* key, size_t keyLen, const void* data, size_t len, uint8_t out[32]);
bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n);

// Proofs and session key for the handshake. `label` separates uses.
void HandshakeMac(const uint8_t pwKey[32], const char* label, const uint8_t clientNonce[32],
                  const uint8_t hostNonce[32], uint8_t out[32]);

// DPAPI helpers for remembering a client password on this Windows account.
std::string ProtectString(const std::string& plain);    // returns hex
std::string UnprotectString(const std::string& hex);

class AesGcm {
 public:
  ~AesGcm();
  bool Init(const uint8_t key[32]);
  bool Seal(const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in,
            size_t len, uint8_t* out, uint8_t tag[16]);
  bool Open(const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in,
            size_t len, uint8_t* out, const uint8_t tag[16]);

 private:
  BCRYPT_ALG_HANDLE alg_ = nullptr;
  BCRYPT_KEY_HANDLE key_ = nullptr;
  std::mutex mu_;
};

// Builds and opens encrypted datagrams for one session/direction pair.
class SecureChannel {
 public:
  static constexpr uint64_t kReplayWindow = 8192;  // packets may arrive out of order, but each only once
  // dir: 0 = host->client, 1 = client->host. Each side passes its send dir.
  bool Init(const uint8_t key[32], uint32_t session, uint8_t sendDir);
  // Writes header + ciphertext + tag into out (kMaxDatagram bytes). Returns size or 0.
  size_t Seal(PacketType type, const void* payload, size_t len, uint8_t* out);
  // Decrypts in place. On success payload points into pkt.
  bool Open(uint8_t* pkt, size_t len, PacketHeader& hdr, uint8_t*& payload, size_t& payloadLen);
  uint64_t HighestRecvSeq() const { return highest_; }

 private:
  AesGcm enc_, dec_;
  std::atomic<uint64_t> seq_{1};
  uint64_t highest_ = 0;
  uint64_t seen_[kReplayWindow / 64] = {};  // one bit per recent packet number
  uint32_t session_ = 0;
  uint8_t sendDir_ = 0;
};

}  // namespace td
