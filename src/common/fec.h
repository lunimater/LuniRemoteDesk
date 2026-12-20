// Loss recovery for video: Reed-Solomon parity packets (Cauchy matrix over
// GF(256)). A frame's fragments are grouped into blocks of up to kBlock; each
// block gets its own parity fragments. Any `e` lost fragments in a block can
// be rebuilt from any `e` of its parity fragments, so a lost packet no longer
// costs a keyframe.
#pragma once
#include <cstddef>
#include <cstdint>

namespace td::fec {

constexpr int kBlock = 64;      // data fragments per block
constexpr int kMaxParity = 64;  // parity fragments per block

inline int BlockCount(int k) { return (k + kBlock - 1) / kBlock; }
inline int BlockData(int k, int b) { return b == BlockCount(k) - 1 ? k - b * kBlock : kBlock; }
inline int BlockParity(int blockData, int pct) {
  if (pct <= 0 || blockData <= 0) return 0;
  int p = (blockData * pct + 99) / 100;
  return p < 1 ? 1 : p > kMaxParity ? kMaxParity : p;
}
inline int TotalParity(int k, int pct) {
  int t = 0;
  for (int b = 0; b < BlockCount(k); ++b) t += BlockParity(BlockData(k, b), pct);
  return t;
}

// parity[j][0..len) = sum_i C[j][i] * data[i][0..len), for j < m.
void Encode(const uint8_t* const* data, int k, size_t len, int m, uint8_t* const* parity);

// Rebuilds missing data fragments in place. data[i] must each have room for
// `len` bytes; have[i] says which are present. parity[n] is the parity
// fragment with index parityIdx[n] (its j in Encode). Returns false if there
// are more missing fragments than parity fragments.
bool Decode(uint8_t* const* data, const bool* have, int k, const uint8_t* const* parity, const int* parityIdx,
            int nParity, size_t len);

}  // namespace td::fec
