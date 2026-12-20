#include "app_filter.h"

#include <algorithm>

#include "../common/util.h"

namespace td {

std::wstring ExeOfWindow(HWND w) {
  DWORD pid = 0;
  if (!w || !GetWindowThreadProcessId(w, &pid) || !pid) return L"";
  std::wstring out;
  if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    wchar_t path[MAX_PATH];
    DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
      const wchar_t* base = wcsrchr(path, L'\\');
      out = base ? base + 1 : path;
    }
    CloseHandle(p);
  }
  for (wchar_t& c : out) c = (wchar_t)towlower(c);
  return out;
}

void AppFilter::Configure(bool on, const std::string& list) {
  names_.clear();
  size_t a = 0;
  while (a <= list.size()) {
    size_t b = list.find('|', a);
    if (b == std::string::npos) b = list.size();
    std::wstring n = Widen(list.substr(a, b - a));
    for (wchar_t& c : n) c = (wchar_t)towlower(c);
    if (!n.empty()) names_.push_back(n);
    a = b + 1;
  }
  on_ = on;
  lastWnd_ = nullptr;
}

bool AppFilter::Listed(HWND w) {
  if (!w) return false;
  const ULONGLONG now = GetTickCount64();
  if (w == lastWnd_ && now - lastMs_ < 250) return lastOk_;
  const std::wstring exe = ExeOfWindow(w);
  lastWnd_ = w;
  lastMs_ = now;
  lastOk_ = !exe.empty() && std::find(names_.begin(), names_.end(), exe) != names_.end();
  return lastOk_;
}

bool AppFilter::Allows(const InputEvent& e) {
  if (!on_) return true;
  switch ((InputKind)e.kind) {
    case InputKind::MouseAbs:
    case InputKind::MouseRel:
    case InputKind::ReleaseAll:
      return true;
    case InputKind::MouseButton: {
      if (!e.x) return true;  // releases always pass
      POINT p;
      if (!GetCursorPos(&p)) return false;
      return Listed(GetAncestor(WindowFromPoint(p), GA_ROOT));
    }
    case InputKind::MouseWheel: {
      POINT p;
      if (!GetCursorPos(&p)) return false;
      return Listed(GetAncestor(WindowFromPoint(p), GA_ROOT));
    }
    case InputKind::Key:
      if (!e.x) return true;
      return Listed(GetForegroundWindow());
    default:  // typed text and anything newer: only into a listed program
      return Listed(GetForegroundWindow());
  }
}

std::vector<std::string> AppsWithWindows() {
  std::vector<std::string> out;
  EnumWindows(
      [](HWND w, LPARAM lp) -> BOOL {
        if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || GetWindowTextLengthW(w) == 0) return TRUE;
        if (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        const std::string exe = Narrow(ExeOfWindow(w));
        auto& v = *(std::vector<std::string>*)lp;
        if (!exe.empty() && exe != "luniremotedesk.exe" && std::find(v.begin(), v.end(), exe) == v.end()) v.push_back(exe);
        return TRUE;
      },
      (LPARAM)&out);
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace td
