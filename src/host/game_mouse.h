// Decides whether a game on the host wants raw (relative) mouse movement or
// has merely hidden the Windows cursor to draw its own in-game cursor.
//
// A hidden cursor alone doesn't tell: menus, inventories and strategy games
// hide it and draw their own pointer, and those need the pointer to go where
// the guest points (absolute). Camera and aiming modes also hide it, but they
// *pin* it: the game puts the cursor back to the same spot every frame, or
// confines it to a tiny area. Pinned means relative; free means absolute.
//
// Plain logic, no Windows calls, so it can be unit-tested anywhere.
#pragma once
#include <cstdint>
#include <algorithm>
#include <cstdlib>

namespace td {

struct MouseSample {
  bool hidden = false;    // the game hid the Windows cursor
  bool clipTiny = false;  // the cursor is confined to a few pixels
  int x = 0, y = 0;       // where the cursor is now (screen pixels)
  bool absRecent = false; // the guest's pointer was placed at (absX, absY) a moment ago
  int absX = 0, absY = 0;
};

class GameMouseDetector {
 public:
  void Reset() {
    relative_ = havePin_ = false;
    mismatch_ = away_ = 0;
  }
  // Call about every 30 ms. True = the client should send raw movement.
  bool Update(const MouseSample& s) {
    if (!s.hidden) {
      Reset();
      return false;
    }
    if (s.clipTiny) {
      relative_ = true;
      havePin_ = false;
      away_ = 0;
      return true;
    }
    if (!relative_) {
      // We put the cursor somewhere; did the game leave it there?
      if (s.absRecent) {
        if (Dist(s.x, s.y, s.absX, s.absY) > kMoved) ++mismatch_;
        else mismatch_ = 0;  // it stayed: a free in-game cursor
        if (mismatch_ >= kPinnedSamples) {
          relative_ = true;
          havePin_ = false;
          away_ = 0;
        }
      }
    } else {
      // In relative mode the cursor should keep returning to its pin point.
      if (!havePin_) {
        pinX_ = s.x;
        pinY_ = s.y;
        havePin_ = true;
      }
      if (Dist(s.x, s.y, pinX_, pinY_) <= kNearPin) away_ = 0;
      else ++away_;
      if (away_ >= kFreeSamples) {  // wandered off and never came back: the game released it
        relative_ = false;
        mismatch_ = 0;
      }
    }
    return relative_;
  }
  bool Relative() const { return relative_; }

 private:
  static int Dist(int ax, int ay, int bx, int by) { return std::max(std::abs(ax - bx), std::abs(ay - by)); }
  // kNearPin is generous: between two of the game's re-centrings a fast hand moves the cursor a long way.
  static constexpr int kMoved = 24, kNearPin = 160, kPinnedSamples = 5, kFreeSamples = 10;
  bool relative_ = false, havePin_ = false;
  int mismatch_ = 0, away_ = 0, pinX_ = 0, pinY_ = 0;
};

}  // namespace td
