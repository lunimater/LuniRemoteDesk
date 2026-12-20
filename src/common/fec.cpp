#include "fec.h"

#include <cstring>
#include <vector>

namespace td::fec {

namespace {
struct Tables {
  uint8_t mul[256][256];
  uint8_t inv[256];
  Tables() {
    uint8_t exp[512], log[256] = {};
    int x = 1;
    for (int i = 0; i < 255; ++i) {
      exp[i] = (uint8_t)x;
      log[x] = (uint8_t)i;
      x <<= 1;
      if (x & 0x100) x ^= 0x11d;
    }
    for (int i = 255; i < 512; ++i) exp[i] = exp[i - 255];
    for (int a = 0; a < 256; ++a)
      for (int b = 0; b < 256; ++b) mul[a][b] = (a && b) ? exp[log[a] + log[b]] : 0;
    inv[0] = 0;
    for (int a = 1; a < 256; ++a) inv[a] = exp[255 - log[a]];
  }
};
const Tables& T() {
  static const Tables t;
  return t;
}
// Cauchy coefficient for parity row j and data column i. Rows use 255-j and
// columns use i, which never collide for j < 128, i < 128.
inline uint8_t Coef(int j, int i) { return T().inv[(uint8_t)((255 - j) ^ i)]; }

inline void AddMul(uint8_t* dst, const uint8_t* src, uint8_t c, size_t len) {
  if (!c) return;
  const uint8_t* row = T().mul[c];
  for (size_t b = 0; b < len; ++b) dst[b] ^= row[src[b]];
}
}  // namespace

void Encode(const uint8_t* const* data, int k, size_t len, int m, uint8_t* const* parity) {
  for (int j = 0; j < m; ++j) {
    memset(parity[j], 0, len);
    for (int i = 0; i < k; ++i) AddMul(parity[j], data[i], Coef(j, i), len);
  }
}

bool Decode(uint8_t* const* data, const bool* have, int k, const uint8_t* const* parity, const int* parityIdx,
            int nParity, size_t len) {
  std::vector<int> miss;
  for (int i = 0; i < k; ++i)
    if (!have[i]) miss.push_back(i);
  const int e = (int)miss.size();
  if (e == 0) return true;
  if (e > nParity) return false;

  // rhs[r] = parity[r] - sum over present data; then solve A * x = rhs.
  std::vector<std::vector<uint8_t>> rhs(e, std::vector<uint8_t>(len));
  std::vector<uint8_t> A((size_t)e * e), B((size_t)e * e, 0);
  for (int r = 0; r < e; ++r) {
    const int j = parityIdx[r];
    memcpy(rhs[r].data(), parity[r], len);
    for (int i = 0; i < k; ++i)
      if (have[i]) AddMul(rhs[r].data(), data[i], Coef(j, i), len);
    for (int c = 0; c < e; ++c) A[(size_t)r * e + c] = Coef(j, miss[c]);
    B[(size_t)r * e + r] = 1;
  }
  // Gauss-Jordan: B becomes A^-1.
  const auto& t = T();
  for (int col = 0; col < e; ++col) {
    int piv = -1;
    for (int r = col; r < e && piv < 0; ++r)
      if (A[(size_t)r * e + col]) piv = r;
    if (piv < 0) return false;
    if (piv != col)
      for (int c = 0; c < e; ++c) {
        std::swap(A[(size_t)piv * e + c], A[(size_t)col * e + c]);
        std::swap(B[(size_t)piv * e + c], B[(size_t)col * e + c]);
      }
    const uint8_t iv = t.inv[A[(size_t)col * e + col]];
    for (int c = 0; c < e; ++c) {
      A[(size_t)col * e + c] = t.mul[iv][A[(size_t)col * e + c]];
      B[(size_t)col * e + c] = t.mul[iv][B[(size_t)col * e + c]];
    }
    for (int r = 0; r < e; ++r) {
      if (r == col) continue;
      const uint8_t f = A[(size_t)r * e + col];
      if (!f) continue;
      for (int c = 0; c < e; ++c) {
        A[(size_t)r * e + c] ^= t.mul[f][A[(size_t)col * e + c]];
        B[(size_t)r * e + c] ^= t.mul[f][B[(size_t)col * e + c]];
      }
    }
  }
  for (int c = 0; c < e; ++c) {
    uint8_t* dst = data[miss[c]];
    memset(dst, 0, len);
    for (int r = 0; r < e; ++r) AddMul(dst, rhs[r].data(), B[(size_t)c * e + r], len);
  }
  return true;
}

}  // namespace td::fec
