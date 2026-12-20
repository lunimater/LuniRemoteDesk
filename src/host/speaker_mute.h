// Mutes the host's speakers for the duration of a session (so you don't hear
// everything twice when both PCs are in the same room) and restores them.
// A marker file records that *we* muted them, so a crash or power loss is
// undone the next time the host starts.
#pragma once
#include <string>

namespace td {

class SpeakerMute {
 public:
  void SetMarkerPath(const std::string& path) { marker_ = path; }
  void RecoverIfNeeded();  // unmute if a previous run left the speakers muted
  bool Mute();             // true if the speakers were on and are now muted
  void Restore();

 private:
  bool mutedByUs_ = false;
  std::string marker_;
};

}  // namespace td
