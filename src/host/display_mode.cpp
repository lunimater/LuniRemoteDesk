#include "display_mode.h"

#include <algorithm>
#include <cstdio>

#include "../common/util.h"

namespace td {

// ------------------------------------------------------------ match resolution

bool DisplayModeSwitch::Apply(const std::wstring& device, int width, int height, int hz) {
  Restore();
  if (device.empty() || width < 640 || height < 480) return false;
  DEVMODEW cur{};
  cur.dmSize = sizeof(cur);
  if (!EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &cur)) return false;
  if (hz <= 0) hz = 60;

  // Best mode with exactly the client's size: the client's refresh rate if the
  // display offers it, otherwise the closest one.
  DEVMODEW best{};
  int bestScore = -1;
  DEVMODEW m{};
  m.dmSize = sizeof(m);
  for (DWORD i = 0; EnumDisplaySettingsW(device.c_str(), i, &m); ++i) {
    if ((int)m.dmPelsWidth != width || (int)m.dmPelsHeight != height || m.dmBitsPerPel != 32) continue;
    if (m.dmDisplayFlags & DM_INTERLACED) continue;
    const int f = (int)m.dmDisplayFrequency;
    // Rates within 1 Hz count as equal (59 vs 60). Prefer not exceeding what the client can show.
    const int score = std::abs(f - hz) <= 1 ? 100000 : f < hz ? 50000 + f : 10000 - std::min(9999, f - hz);
    if (score > bestScore) {
      bestScore = score;
      best = m;
    }
  }
  if (bestScore < 0) {
    Log("display: %s has no %dx%d mode, keeping %lux%lu", Narrow(device).c_str(), width, height, cur.dmPelsWidth,
        cur.dmPelsHeight);
    return false;
  }
  if (cur.dmPelsWidth == best.dmPelsWidth && cur.dmPelsHeight == best.dmPelsHeight &&
      cur.dmDisplayFrequency == best.dmDisplayFrequency)
    return false;  // already there
  best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
  // CDS_FULLSCREEN: temporary. Not written to the registry, so a reboot or
  // Restore() brings the user's own mode back.
  const LONG r = ChangeDisplaySettingsExW(device.c_str(), &best, nullptr, CDS_FULLSCREEN, nullptr);
  if (r != DISP_CHANGE_SUCCESSFUL) {
    Log("display: could not switch %s to %dx%d@%lu (code %ld)", Narrow(device).c_str(), width, height,
        best.dmDisplayFrequency, r);
    return false;
  }
  Log("display: %s switched from %lux%lu@%lu to %lux%lu@%lu for this session", Narrow(device).c_str(),
      cur.dmPelsWidth, cur.dmPelsHeight, cur.dmDisplayFrequency, best.dmPelsWidth, best.dmPelsHeight,
      best.dmDisplayFrequency);
  device_ = device;
  active_ = true;
  return true;
}

void DisplayModeSwitch::Restore() {
  if (!active_) return;
  active_ = false;
  // Null mode = back to what the registry says (the user's own setting).
  ChangeDisplaySettingsExW(device_.c_str(), nullptr, nullptr, 0, nullptr);
  Log("display: %s restored", Narrow(device_).c_str());
}

// ------------------------------------------------------------ virtual display

static bool LooksVirtual(const wchar_t* adapterString) {
  std::wstring s = adapterString;
  for (auto& c : s) c = (wchar_t)towlower(c);
  for (const wchar_t* k : {L"virtual display", L"iddsample", L"indirect display", L"mttvdd"})
    if (s.find(k) != std::wstring::npos) return true;
  return false;
}

// GDI source names (\\.\DISPLAYn) that belong to a virtual display adapter.
static std::vector<std::wstring> VirtualSources(std::string* adapterName) {
  std::vector<std::wstring> out;
  DISPLAY_DEVICEW dd{};
  dd.cb = sizeof(dd);
  for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
    if (LooksVirtual(dd.DeviceString) || LooksVirtual(dd.DeviceID)) {
      out.push_back(dd.DeviceName);
      if (adapterName && adapterName->empty()) *adapterName = Narrow(dd.DeviceString);
    }
  }
  return out;
}

std::string VirtualDisplayAdapterName() {
  std::string name;
  VirtualSources(&name);
  return name;
}

static bool QueryConfig(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                        std::vector<DISPLAYCONFIG_MODE_INFO>& modes) {
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(flags, &np, &nm) != ERROR_SUCCESS) return false;
    paths.resize(np);
    modes.resize(nm);
    const LONG r = QueryDisplayConfig(flags, &np, paths.data(), &nm, modes.data(), nullptr);
    if (r == ERROR_SUCCESS) {
      paths.resize(np);
      modes.resize(nm);
      return true;
    }
    if (r != ERROR_INSUFFICIENT_BUFFER) return false;
  }
  return false;
}

static std::wstring SourceName(const DISPLAYCONFIG_PATH_INFO& p) {
  DISPLAYCONFIG_SOURCE_DEVICE_NAME n{};
  n.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
  n.header.size = sizeof(n);
  n.header.adapterId = p.sourceInfo.adapterId;
  n.header.id = p.sourceInfo.id;
  if (DisplayConfigGetDeviceInfo(&n.header) != ERROR_SUCCESS) return L"";
  return n.viewGdiDeviceName;
}

void VirtualDisplaySession::RecoverIfNeeded() {
  if (marker_.empty()) return;
  const DWORD attr = GetFileAttributesW(Widen(marker_).c_str());
  if (attr == INVALID_FILE_ATTRIBUTES) return;
  Log("display: the last session ended without restoring the monitors; restoring now");
  if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT) != ERROR_SUCCESS)
    SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
  DeleteFileW(Widen(marker_).c_str());
}

bool VirtualDisplaySession::Activate(std::wstring* device, std::string* error) {
  Restore();
  const auto sources = VirtualSources(nullptr);
  if (sources.empty()) {
    *error = "no virtual display driver is installed";
    return false;
  }
  if (!QueryConfig(QDC_ONLY_ACTIVE_PATHS, paths_, modes_)) {
    *error = "could not read the current display layout";
    return false;
  }
  // Already the only active display? Nothing to change (and nothing to restore).
  if (paths_.size() == 1) {
    const std::wstring name = SourceName(paths_[0]);
    if (std::find(sources.begin(), sources.end(), name) != sources.end()) {
      *device = name;
      paths_.clear();
      modes_.clear();
      return true;
    }
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> all;
  std::vector<DISPLAYCONFIG_MODE_INFO> allModes;
  if (!QueryConfig(QDC_ALL_PATHS, all, allModes)) {
    *error = "could not list display paths";
    return false;
  }
  const DISPLAYCONFIG_PATH_INFO* pick = nullptr;
  std::wstring pickName;
  for (auto& p : all) {
    if (!p.targetInfo.targetAvailable) continue;
    const std::wstring name = SourceName(p);
    if (std::find(sources.begin(), sources.end(), name) == sources.end()) continue;
    // Prefer a path that is already active (keeps its current mode).
    if (!pick || (p.flags & DISPLAYCONFIG_PATH_ACTIVE)) {
      pick = &p;
      pickName = name;
      if (p.flags & DISPLAYCONFIG_PATH_ACTIVE) break;
    }
  }
  if (!pick) {
    *error = "the virtual display driver is installed but has no monitor (enable one in its control app)";
    return false;
  }
  DISPLAYCONFIG_PATH_INFO one = *pick;
  one.flags = DISPLAYCONFIG_PATH_ACTIVE;
  one.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  one.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;

  if (!marker_.empty()) {
    if (FILE* f = _wfopen(Widen(marker_).c_str(), L"wb")) {
      fputs("virtual display active\n", f);
      fclose(f);
    }
  }
  // Not saved to the display database, so the user's own layout stays the
  // remembered one (a reboot brings it back even if we never get to Restore).
  const LONG r = SetDisplayConfig(1, &one, 0, nullptr,
                                  SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (r != ERROR_SUCCESS) {
    if (!marker_.empty()) DeleteFileW(Widen(marker_).c_str());
    paths_.clear();
    modes_.clear();
    *error = "Windows refused the display switch (error " + std::to_string(r) + ")";
    return false;
  }
  active_ = true;
  *device = pickName;
  // The GDI name can change with the topology; ask again.
  std::vector<DISPLAYCONFIG_PATH_INFO> now;
  std::vector<DISPLAYCONFIG_MODE_INFO> nowModes;
  if (QueryConfig(QDC_ONLY_ACTIVE_PATHS, now, nowModes) && now.size() == 1) {
    const std::wstring name = SourceName(now[0]);
    if (!name.empty()) *device = name;
  }
  Log("display: virtual display %s is now the only active display", Narrow(*device).c_str());
  return true;
}

void VirtualDisplaySession::Restore() {
  if (!active_) return;
  active_ = false;
  LONG r = ERROR_GEN_FAILURE;
  if (!paths_.empty())
    r = SetDisplayConfig((UINT32)paths_.size(), paths_.data(), (UINT32)modes_.size(), modes_.data(),
                         SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (r != ERROR_SUCCESS) r = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT);
  if (r != ERROR_SUCCESS) r = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND);
  Log("display: monitors restored%s", r == ERROR_SUCCESS ? "" : " (Windows reported an error; press Win+P to fix)");
  paths_.clear();
  modes_.clear();
  if (!marker_.empty()) DeleteFileW(Widen(marker_).c_str());
}

}  // namespace td
