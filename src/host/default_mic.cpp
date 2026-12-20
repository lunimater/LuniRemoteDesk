#include "default_mic.h"

#include <windows.h>
#include <objbase.h>
#include <wtsapi32.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <wrl/client.h>

#include <cstdio>
#include <vector>

#include <cstdarg>

#include "../common/paths.h"
#include "../common/util.h"
#include "../version.h"

using Microsoft::WRL::ComPtr;

namespace td {

namespace {
// Undocumented but stable since Windows 7 (used by the Sound control panel).
struct IPolicyConfig : IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, void*, void*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR deviceId, ERole role) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
const GUID kClsidPolicyConfig = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
const GUID kIidPolicyConfig = {0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
const ERole kRoles[3] = {eConsole, eMultimedia, eCommunications};

struct ComScope {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

std::wstring Lower(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

// The helper's own diary (mic-helper.log in the shared data folder): this call has crashed on
// one PC for reasons not yet understood, and the diary is how the cause gets found.
FILE* gDiary = nullptr;
void Diary(const char* fmt, ...) {
  if (!gDiary) return;
  SYSTEMTIME t;
  GetLocalTime(&t);
  fprintf(gDiary, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(gDiary, fmt, ap);
  va_end(ap);
  fputs("\r\n", gDiary);
  fflush(gDiary);
}

bool SetDefault(const std::wstring& id, ERole role) {
  ComPtr<IPolicyConfig> pc;
  const HRESULT made = CoCreateInstance(kClsidPolicyConfig, nullptr, CLSCTX_ALL, kIidPolicyConfig, (void**)pc.GetAddressOf());
  Diary("role %d: device %s; policy object %s (0x%08lX)", (int)role, Narrow(id).c_str(), SUCCEEDED(made) ? "created" : "NOT created",
        (unsigned long)made);
  if (FAILED(made)) return false;
  // Does Windows know this device at all, and is it a recording device?
  {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
      const HRESULT got = en->GetDevice(id.c_str(), &dev);
      DWORD state = 0;
      if (dev) dev->GetState(&state);
      ComPtr<IMMEndpoint> ep;
      EDataFlow flow = eAll;
      if (dev && SUCCEEDED(dev.As(&ep))) ep->GetDataFlow(&flow);
      Diary("  lookup 0x%08lX, state %lu, kind %s", (unsigned long)got, state, flow == eCapture ? "recording" : flow == eRender ? "playback" : "unknown");
      if (FAILED(got) || !dev) return false;  // never hand an unknown device to the undocumented call
    }
  }
  // Who really implements this object, and is the function we are about to call real code?
  // (Audio add-on software can replace Windows' own implementation, and then the layout
  // of the object may not be the one this call assumes.)
  auto where = [](const void* addr, bool* executable) {
    std::string text = "?";
    MEMORY_BASIC_INFORMATION mbi{};
    bool exec = false;
    if (VirtualQuery(addr, &mbi, sizeof(mbi))) {
      exec = mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
      wchar_t name[MAX_PATH] = L"";
      if (mbi.Type == MEM_IMAGE && GetModuleFileNameW((HMODULE)mbi.AllocationBase, name, MAX_PATH)) {
        std::wstring n = name;
        n = n.substr(n.find_last_of(L'\\') + 1);
        char off[40];
        snprintf(off, sizeof(off), "+0x%llX", (unsigned long long)((uintptr_t)addr - (uintptr_t)mbi.AllocationBase));
        text = Narrow(n) + off;
      } else {
        char raw[60];
        snprintf(raw, sizeof(raw), "not in a module (0x%llX)", (unsigned long long)(uintptr_t)addr);
        text = raw;
      }
    }
    if (executable) *executable = exec;
    return text;
  };
  void** vtable = *(void***)pc.Get();
  Diary("  object table at %s", where(vtable, nullptr).c_str());
  bool callable = false;
  for (int i = 0; i < 16; ++i) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(vtable + i, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) break;
    bool exec = false;
    const std::string target = where(vtable[i], &exec);
    Diary("    entry %2d -> %s%s", i, target.c_str(), exec ? "" : "  (NOT code)");
    if (i == 13) callable = exec;
  }
  static const struct { const char* name; GUID iid; } others[] = {
      {"Vista", {0x568b9108, 0x44bf, 0x40b4, {0x90, 0x06, 0x86, 0xaf, 0xe5, 0xb5, 0xa6, 0x20}}},
      {"Redstone", {0x6be54be8, 0xa068, 0x4875, {0xa4, 0x9d, 0x0c, 0x29, 0x66, 0x47, 0x3b, 0x11}}},
      {"Redstone2", {0x8f9fb2aa, 0x1c0b, 0x4d54, {0xb6, 0xbb, 0xb2, 0xf2, 0xa1, 0x0c, 0xe0, 0x3c}}},
      {"Redstone3", {0xca286fc3, 0x91fd, 0x42c3, {0x8e, 0x9b, 0xca, 0xaf, 0xa6, 0x62, 0x42, 0xe3}}},
      {"Unknown", {0xab3d4648, 0xe242, 0x459f, {0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24}}},
  };
  for (auto& o : others) {
    ComPtr<IUnknown> alt;
    const HRESULT q = pc->QueryInterface(o.iid, (void**)alt.GetAddressOf());
    Diary("  other variant %s: %s", o.name, SUCCEEDED(q) ? ("offered, table at " + where(*(void***)alt.Get(), nullptr)).c_str() : "not offered");
  }
  if (!callable) {
    Diary("  NOT calling: the entry for SetDefaultEndpoint is not code, so this object is not laid out the way Windows' own is");
    return false;
  }
  Diary("  calling SetDefaultEndpoint");
  const HRESULT hr = pc->SetDefaultEndpoint(id.c_str(), role);
  Diary("  result 0x%08lX", (unsigned long)hr);
  return SUCCEEDED(hr);
}

std::wstring DefaultCaptureId(IMMDeviceEnumerator* en, ERole role) {
  ComPtr<IMMDevice> dev;
  std::wstring out;
  if (SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, role, &dev))) {
    LPWSTR id = nullptr;
    if (SUCCEEDED(dev->GetId(&id)) && id) {
      out = id;
      CoTaskMemFree(id);
    }
  }
  return out;
}
}  // namespace

// Changing the default device goes through an undocumented Windows interface.
// On some systems that call crashes the calling program, and the host must
// never go down because of it. So it runs in a short-lived helper process
// (this same exe with --default-mic); if the helper dies, we log it and carry on.
static bool gHelperBroken = false;

// The service's host runs as SYSTEM, and Windows' sound settings belong to the
// person signed in. Asked as SYSTEM, the call fails (on some PCs it crashes),
// so the helper is started as that person instead whenever that is possible.
// Returns false if it could not be started that way.
static bool RunHelperAsSignedInUser(std::wstring cmd, unsigned long* code) {
  DWORD session = 0;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return false;
  HANDLE user = nullptr;
  if (!WTSQueryUserToken(session, &user)) return false;  // only SYSTEM may do this
  // This exe asks for administrator rights; the person's full token is the "linked" one.
  HANDLE run = user;
  TOKEN_LINKED_TOKEN linked{};
  DWORD len = 0;
  if (GetTokenInformation(user, TokenLinkedToken, &linked, sizeof(linked), &len) && linked.LinkedToken) {
    HANDLE primary = nullptr;
    if (DuplicateTokenEx(linked.LinkedToken, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &primary))
      run = primary;
    CloseHandle(linked.LinkedToken);
  }
  STARTUPINFOW si{sizeof(si)};
  wchar_t desk[] = L"winsta0\\default";
  si.lpDesktop = desk;
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessAsUserW(run, nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  if (run != user) CloseHandle(run);
  CloseHandle(user);
  if (!ok) return false;
  if (WaitForSingleObject(pi.hProcess, 8000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
  WaitForSingleObject(pi.hProcess, 2000);
  GetExitCodeProcess(pi.hProcess, code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

// Version of Windows' audio component (AudioSes.dll). The call used here is undocumented, and a
// Windows update can change it; a version it has crashed with is remembered and not tried again.
static std::string AudioComponentVersion() {
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  const std::wstring dll = std::wstring(sys) + L"\\AudioSes.dll";
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(dll.c_str(), &handle);
  if (!size) return "unknown";
  std::string buf(size, '\0');
  VS_FIXEDFILEINFO* info = nullptr;
  UINT len = 0;
  if (!GetFileVersionInfoW(dll.c_str(), 0, size, buf.data()) || !VerQueryValueW(buf.data(), L"\\", (void**)&info, &len) || !info)
    return "unknown";
  char v[64];
  snprintf(v, sizeof(v), "%u.%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS),
           LOWORD(info->dwFileVersionLS));
  return v;
}

static std::wstring UnsupportedMarker() { return Widen(ProgramDataDir()) + L"\\mic-default-unsupported.txt"; }

static bool RunHelper(const std::wstring ids[3]) {
  if (gHelperBroken) return false;
  const std::string audioVersion = AudioComponentVersion();
  {
    char seen[80] = "";
    if (FILE* f = _wfopen(UnsupportedMarker().c_str(), L"rb")) {
      const size_t n = fread(seen, 1, sizeof(seen) - 1, f);
      seen[n] = 0;
      fclose(f);
    }
    if (audioVersion == seen) {
      gHelperBroken = true;
      Log("mic: not changing the default microphone: that does not work with this version of Windows' audio component (%s). "
          "Pick the virtual microphone by hand in the app that should use it.", audioVersion.c_str());
      return false;
    }
  }
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --default-mic";
  for (int i = 0; i < 3; ++i) cmd += L" \"" + (ids[i].empty() ? std::wstring(L"-") : ids[i]) + L"\"";
  std::string out;
  unsigned long code = 99;
  const bool asUser = RunHelperAsSignedInUser(cmd, &code);
  if (!asUser || code != 0) {
    code = 99;
    RunHidden(cmd, out, 8000, &code);  // not running as SYSTEM, or that didn't work: try as ourselves
  }
  if (code == 0) return true;
  gHelperBroken = true;  // don't try again until the host restarts
  if (code == 3) {
    // It crashed inside Windows: remember this version so later sessions don't repeat it.
    if (FILE* f = _wfopen(UnsupportedMarker().c_str(), L"wb")) {
      fwrite(audioVersion.data(), 1, audioVersion.size(), f);
      fclose(f);
    }
  }
  Log("mic: Windows did not let us change the default microphone (helper exit code %lu, audio component %s). In the app on "
      "this PC, pick the virtual microphone by hand.", code, audioVersion.c_str());
  return false;
}

int RunDefaultMicHelper(const std::wstring ids[3]) {
  // No crash dialogs, and a crash becomes a plain exit code for the host to read.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  {
    gDiary = _wfopen((Widen(ProgramDataDir()) + L"\\mic-helper.log").c_str(), L"ab");
    wchar_t user[128] = L"?";
    DWORD n = 128;
    GetUserNameW(user, &n);
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    Diary("---- helper %s started as %s in session %lu; Windows audio component %s", LRD_VERSION_STRING, Narrow(user).c_str(), session,
          AudioComponentVersion().c_str());
  }
  AddVectoredExceptionHandler(1, [](PEXCEPTION_POINTERS info) -> LONG {
    const DWORD c = info->ExceptionRecord->ExceptionCode;
    if (c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_ILLEGAL_INSTRUCTION || c == EXCEPTION_STACK_OVERFLOW ||
        c == EXCEPTION_PRIV_INSTRUCTION || c == EXCEPTION_IN_PAGE_ERROR) {
      HMODULE mod = nullptr;
      wchar_t name[MAX_PATH] = L"?";
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCWSTR)info->ExceptionRecord->ExceptionAddress, &mod))
        GetModuleFileNameW(mod, name, MAX_PATH);
      Diary("  CRASH 0x%08lX in %s at offset 0x%llX", (unsigned long)c, Narrow(name).c_str(),
            (unsigned long long)((uintptr_t)info->ExceptionRecord->ExceptionAddress - (uintptr_t)mod));
      TerminateProcess(GetCurrentProcess(), 3);
    }
    return EXCEPTION_CONTINUE_SEARCH;
  });
  ComScope com;
  bool any = false, ok = true;
  for (int i = 0; i < 3; ++i) {
    if (ids[i].empty() || ids[i] == L"-") continue;
    any = true;
    ok = SetDefault(ids[i], kRoles[i]) && ok;
  }
  return any && ok ? 0 : 2;
}

void DefaultMicSwitch::RecoverIfNeeded() {
  if (marker_.empty()) return;
  FILE* f = _wfopen(Widen(marker_).c_str(), L"rb");
  if (!f) return;
  char line[600];
  std::wstring ids[3];
  for (int i = 0; i < 3 && fgets(line, sizeof(line), f); ++i) {
    std::string s = line;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    ids[i] = Widen(s);
  }
  fclose(f);
  // Remove the marker before doing anything else: whatever happens next, the host must not trip over it again.
  DeleteFileW(Widen(marker_).c_str());
  if (ids[0].empty() && ids[1].empty() && ids[2].empty()) return;
  if (RunHelper(ids)) Log("mic: restored the default microphone left changed by an earlier session");
}

std::string DefaultMicSwitch::Apply(const std::string& playbackDevice) {
  Restore();
  // The recording end of the same cable: "CABLE Input" pairs with "CABLE Output", and so on.
  const std::wstring play = Lower(Widen(playbackDevice));
  std::vector<std::wstring> wanted;
  if (play.find(L"cable input") != std::wstring::npos || play.find(L"vb-audio") != std::wstring::npos)
    wanted = {L"cable output"};
  else if (play.find(L"steam streaming microphone") != std::wstring::npos)
    wanted = {L"steam streaming microphone"};  // same name on the recording side
  else if (play.find(L"voicemeeter") != std::wstring::npos)
    wanted = {L"voicemeeter out", L"voicemeeter output"};
  else if (play.find(L"virtual") != std::wstring::npos)
    wanted = {L"virtual mic", L"virtual audio"};
  if (wanted.empty()) return {};

  ComScope com;
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDeviceCollection> list;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
      FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &list)))
    return {};
  UINT count = 0;
  list->GetCount(&count);
  std::wstring targetId, targetName;
  for (UINT i = 0; i < count && targetId.empty(); ++i) {
    ComPtr<IMMDevice> dev;
    ComPtr<IPropertyStore> props;
    if (FAILED(list->Item(i, &dev)) || FAILED(dev->OpenPropertyStore(STGM_READ, &props))) continue;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal) {
      const std::wstring name = Lower(v.pwszVal);
      for (auto& w : wanted)
        if (name.find(w) != std::wstring::npos) {
          LPWSTR id = nullptr;
          if (SUCCEEDED(dev->GetId(&id)) && id) {
            targetId = id;
            targetName = v.pwszVal;
            CoTaskMemFree(id);
          }
          break;
        }
    }
    PropVariantClear(&v);
  }
  if (targetId.empty()) {
    Log("mic: found no recording device that belongs to \"%s\"", playbackDevice.c_str());
    return {};
  }
  bool changed = false;
  for (int i = 0; i < 3; ++i) {
    saved_[i] = DefaultCaptureId(en.Get(), kRoles[i]);
    if (saved_[i] == targetId) saved_[i].clear();  // already the default: nothing to restore
  }
  if (!marker_.empty() && (!saved_[0].empty() || !saved_[1].empty() || !saved_[2].empty())) {
    if (FILE* f = _wfopen(Widen(marker_).c_str(), L"wb")) {
      for (auto& s : saved_) fprintf(f, "%s\n", Narrow(s).c_str());
      fclose(f);
    }
  }
  {
    std::wstring ids[3];
    for (int i = 0; i < 3; ++i)
      if (!saved_[i].empty()) ids[i] = targetId;
    if (!ids[0].empty() || !ids[1].empty() || !ids[2].empty()) changed = RunHelper(ids);
  }
  active_ = changed;
  if (!changed && !marker_.empty()) DeleteFileW(Widen(marker_).c_str());  // nothing to undo
  if (changed) Log("mic: \"%s\" is the default microphone while the guest is connected", Narrow(targetName).c_str());
  // Empty when the switch did not happen: the guest is then told to pick the device by hand.
  return changed || (saved_[0].empty() && saved_[1].empty() && saved_[2].empty()) ? Narrow(targetName) : std::string();
}

void DefaultMicSwitch::Restore() {
  if (!active_) return;
  active_ = false;
  if (!marker_.empty()) DeleteFileW(Widen(marker_).c_str());
  const bool ok = RunHelper(saved_);
  for (auto& s : saved_) s.clear();
  if (ok) Log("mic: default microphone restored");
}

}  // namespace td
