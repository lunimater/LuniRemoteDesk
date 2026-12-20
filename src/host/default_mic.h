// Makes the virtual cable's recording end ("CABLE Output") the Windows default
// microphone while a guest's microphone is being played into the cable, and
// puts the previous default back afterwards. Without this, every game and
// chat app on the host would have to be pointed at the cable by hand.
//
// Windows has no documented API for changing the default device; this uses
// the same IPolicyConfig interface that the Sound control panel itself uses.
#pragma once
#include <string>

namespace td {

// Body of the helper process (LuniRemoteDesk.exe --default-mic id0 id1 id2; "-" skips a role).
int RunDefaultMicHelper(const std::wstring ids[3]);

class DefaultMicSwitch {
 public:
  void SetMarkerPath(const std::string& p) { marker_ = p; }
  // Undo a switch left behind by a host that died mid-session.
  void RecoverIfNeeded();
  // playbackDevice: the device the guest's voice is played into (e.g.
  // "CABLE Input (VB-Audio Virtual Cable)"). Returns the microphone name that
  // became the default, or empty if no matching recording device was found.
  std::string Apply(const std::string& playbackDevice);
  void Restore();
  bool Active() const { return active_; }

 private:
  std::string marker_;
  std::wstring saved_[3];  // previous default per role (console, multimedia, communications)
  bool active_ = false;
};

}  // namespace td
