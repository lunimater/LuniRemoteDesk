#include "util.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>

namespace td {

std::string ToHex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    s.push_back(d[p[i] >> 4]);
    s.push_back(d[p[i] & 15]);
  }
  return s;
}

static int HexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool FromHex(const std::string& s, uint8_t* out, size_t n) {
  if (s.size() != n * 2) return false;
  for (size_t i = 0; i < n; ++i) {
    int hi = HexVal(s[2 * i]), lo = HexVal(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

std::wstring Widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

std::string Narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

std::string ExeDir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  std::wstring p(buf, n);
  size_t slash = p.find_last_of(L"\\/");
  return Narrow(slash == std::wstring::npos ? L"." : p.substr(0, slash));
}

std::string ComputerName() {
  wchar_t buf[256];
  DWORD n = 256;
  if (GetComputerNameW(buf, &n)) return Narrow(std::wstring(buf, n));
  return "PC";
}

void CopyStr(char* dst, size_t cap, const std::string& src) {
  size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
  memcpy(dst, src.data(), n);
  dst[n] = 0;
}

static std::mutex g_logMu;
static FILE* g_logFile = nullptr;
static std::deque<std::string> g_logRing;

void LogInit(const std::string& path) {
  std::lock_guard<std::mutex> lk(g_logMu);
  if (g_logFile) fclose(g_logFile);
  g_logFile = _wfopen(Widen(path).c_str(), L"a");
}

void Log(const char* fmt, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  SYSTEMTIME st;
  GetLocalTime(&st);
  char line[1100];
  snprintf(line, sizeof(line), "%02d:%02d:%02d.%03d %s", st.wHour, st.wMinute, st.wSecond,
           st.wMilliseconds, msg);
  std::lock_guard<std::mutex> lk(g_logMu);
  g_logRing.push_back(line);
  if (g_logRing.size() > 500) g_logRing.pop_front();
  if (g_logFile) {
    fprintf(g_logFile, "%s\n", line);
    fflush(g_logFile);
  }
  OutputDebugStringA(line);
  OutputDebugStringA("\n");
}

std::vector<std::string> LogTail(size_t n) {
  std::lock_guard<std::mutex> lk(g_logMu);
  size_t start = g_logRing.size() > n ? g_logRing.size() - n : 0;
  return std::vector<std::string>(g_logRing.begin() + start, g_logRing.end());
}

bool RunHidden(const std::wstring& cmdline, std::string& out, unsigned long timeoutMs, unsigned long* exitCode) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{sizeof(si)};
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = wr;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION pi{};
  std::wstring cl = cmdline;
  BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                           nullptr, &si, &pi);
  CloseHandle(wr);
  if (!ok) {
    CloseHandle(rd);
    return false;
  }
  char b[4096];
  DWORD n;
  ULONGLONG start = GetTickCount64();
  for (;;) {
    DWORD avail = 0;
    if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;
    if (avail) {
      if (!ReadFile(rd, b, sizeof(b), &n, nullptr) || n == 0) break;
      out.append(b, n);
      continue;
    }
    if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
      while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail &&
             ReadFile(rd, b, sizeof(b), &n, nullptr) && n)
        out.append(b, n);
      break;
    }
    if (GetTickCount64() - start > timeoutMs) {
      TerminateProcess(pi.hProcess, 1);
      break;
    }
  }
  CloseHandle(rd);
  if (exitCode) {
    WaitForSingleObject(pi.hProcess, 2000);
    GetExitCodeProcess(pi.hProcess, exitCode);
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

}  // namespace td
