#include "crypto.h"

#include <wincrypt.h>

#include <cstring>
#include <vector>

#include "util.h"

#ifndef NT_SUCCESS
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#endif

namespace td {

bool RandomBytes(void* out, size_t n) {
  return NT_SUCCESS(BCryptGenRandom(nullptr, (PUCHAR)out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool Pbkdf2Sha256(const std::string& password, const uint8_t* salt, size_t saltLen,
                  uint32_t iterations, uint8_t out[32]) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                              BCRYPT_ALG_HANDLE_HMAC_FLAG)))
    return false;
  NTSTATUS s = BCryptDeriveKeyPBKDF2(alg, (PUCHAR)password.data(), (ULONG)password.size(),
                                     (PUCHAR)salt, (ULONG)saltLen, iterations, out, 32, 0);
  BCryptCloseAlgorithmProvider(alg, 0);
  return NT_SUCCESS(s);
}

bool HmacSha256(const uint8_t* key, size_t keyLen, const void* data, size_t len, uint8_t out[32]) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE h = nullptr;
  bool ok = false;
  if (NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                             BCRYPT_ALG_HANDLE_HMAC_FLAG)) &&
      NT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, (PUCHAR)key, (ULONG)keyLen, 0)) &&
      NT_SUCCESS(BCryptHashData(h, (PUCHAR)data, (ULONG)len, 0)) &&
      NT_SUCCESS(BCryptFinishHash(h, out, 32, 0)))
    ok = true;
  if (h) BCryptDestroyHash(h);
  if (alg) BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t d = 0;
  for (size_t i = 0; i < n; ++i) d |= a[i] ^ b[i];
  return d == 0;
}

void HandshakeMac(const uint8_t pwKey[32], const char* label, const uint8_t clientNonce[32],
                  const uint8_t hostNonce[32], uint8_t out[32]) {
  uint8_t buf[128];
  size_t l = strlen(label);
  memcpy(buf, label, l);
  memcpy(buf + l, clientNonce, 32);
  memcpy(buf + l + 32, hostNonce, 32);
  HmacSha256(pwKey, 32, buf, l + 64, out);
}

std::string ProtectString(const std::string& plain) {
  if (plain.empty()) return {};
  DATA_BLOB in{(DWORD)plain.size(), (BYTE*)plain.data()}, out{};
  if (!CryptProtectData(&in, L"LuniRemoteDesk", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
    return {};
  std::string hex = ToHex(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return hex;
}

std::string UnprotectString(const std::string& hex) {
  if (hex.empty() || hex.size() % 2) return {};
  std::vector<uint8_t> raw(hex.size() / 2);
  if (!FromHex(hex, raw.data(), raw.size())) return {};
  DATA_BLOB in{(DWORD)raw.size(), raw.data()}, out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
    return {};
  std::string s((char*)out.pbData, out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return s;
}

AesGcm::~AesGcm() {
  if (key_) BCryptDestroyKey(key_);
  if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
}

bool AesGcm::Init(const uint8_t key[32]) {
  if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg_, BCRYPT_AES_ALGORITHM, nullptr, 0))) return false;
  if (!NT_SUCCESS(BCryptSetProperty(alg_, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
                                    sizeof(BCRYPT_CHAIN_MODE_GCM), 0)))
    return false;
  return NT_SUCCESS(BCryptGenerateSymmetricKey(alg_, &key_, nullptr, 0, (PUCHAR)key, 32, 0));
}

bool AesGcm::Seal(const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in,
                  size_t len, uint8_t* out, uint8_t tag[16]) {
  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = (PUCHAR)nonce;
  info.cbNonce = 12;
  info.pbAuthData = (PUCHAR)aad;
  info.cbAuthData = (ULONG)aadLen;
  info.pbTag = tag;
  info.cbTag = 16;
  ULONG outLen = 0;
  std::lock_guard<std::mutex> lk(mu_);
  return NT_SUCCESS(BCryptEncrypt(key_, (PUCHAR)in, (ULONG)len, &info, nullptr, 0, out, (ULONG)len,
                                  &outLen, 0));
}

bool AesGcm::Open(const uint8_t nonce[12], const uint8_t* aad, size_t aadLen, const uint8_t* in,
                  size_t len, uint8_t* out, const uint8_t tag[16]) {
  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = (PUCHAR)nonce;
  info.cbNonce = 12;
  info.pbAuthData = (PUCHAR)aad;
  info.cbAuthData = (ULONG)aadLen;
  info.pbTag = (PUCHAR)tag;
  info.cbTag = 16;
  ULONG outLen = 0;
  std::lock_guard<std::mutex> lk(mu_);
  return NT_SUCCESS(BCryptDecrypt(key_, (PUCHAR)in, (ULONG)len, &info, nullptr, 0, out, (ULONG)len,
                                  &outLen, 0));
}

static void MakeNonce(uint8_t dir, uint64_t seq, uint8_t nonce[12]) {
  memset(nonce, 0, 12);
  nonce[0] = dir;
  memcpy(nonce + 4, &seq, 8);
}

bool SecureChannel::Init(const uint8_t key[32], uint32_t session, uint8_t sendDir) {
  session_ = session;
  sendDir_ = sendDir;
  return enc_.Init(key) && dec_.Init(key);
}

size_t SecureChannel::Seal(PacketType type, const void* payload, size_t len, uint8_t* out) {
  if (len > kMaxPayload) return 0;
  PacketHeader h{};
  h.type = (uint8_t)type;
  h.session = session_;
  h.seq = seq_.fetch_add(1);
  memcpy(out, &h, sizeof(h));
  uint8_t nonce[12];
  MakeNonce(sendDir_, h.seq, nonce);
  if (!enc_.Seal(nonce, out, sizeof(h), (const uint8_t*)payload, len, out + sizeof(h),
                 out + sizeof(h) + len))
    return 0;
  return sizeof(h) + len + kTagSize;
}

bool SecureChannel::Open(uint8_t* pkt, size_t len, PacketHeader& hdr, uint8_t*& payload,
                         size_t& payloadLen) {
  if (len < sizeof(PacketHeader) + kTagSize || len > kMaxDatagram) return false;
  memcpy(&hdr, pkt, sizeof(hdr));
  if (hdr.session != session_) return false;
  // Replay guard, part 1: nothing older than the window, and nothing seen before.
  if (hdr.seq + kReplayWindow <= highest_) return false;
  const uint64_t bit = hdr.seq % kReplayWindow;
  if (hdr.seq <= highest_ && (seen_[bit / 64] >> (bit % 64) & 1)) return false;
  size_t clen = len - sizeof(hdr) - kTagSize;
  uint8_t nonce[12];
  MakeNonce(sendDir_ ^ 1, hdr.seq, nonce);
  uint8_t plain[kMaxDatagram];
  if (!dec_.Open(nonce, pkt, sizeof(hdr), pkt + sizeof(hdr), clen, plain, pkt + sizeof(hdr) + clen))
    return false;
  memcpy(pkt + sizeof(hdr), plain, clen);
  payload = pkt + sizeof(hdr);
  payloadLen = clen;
  // Part 2 (only now that the packet is proven genuine): remember its number.
  if (hdr.seq > highest_) {
    // Forget the numbers that slide out of the window as it moves forward.
    const uint64_t step = hdr.seq - highest_;
    if (step >= kReplayWindow) {
      memset(seen_, 0, sizeof(seen_));
    } else {
      for (uint64_t s = highest_ + 1; s < hdr.seq; ++s) seen_[(s % kReplayWindow) / 64] &= ~(1ull << (s % kReplayWindow % 64));
    }
    highest_ = hdr.seq;
  }
  seen_[bit / 64] |= 1ull << (bit % 64);
  return true;
}

}  // namespace td
