#pragma once
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace td {

inline uint64_t NowUs() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string ToHex(const uint8_t* p, size_t n);
bool FromHex(const std::string& s, uint8_t* out, size_t n);
std::wstring Widen(const std::string& s);
std::string Narrow(const std::wstring& s);
std::string ExeDir();
std::string ComputerName();
// Runs a command with no console window, capturing stdout+stderr.
bool RunHidden(const std::wstring& cmdline, std::string& out, unsigned long timeoutMs, unsigned long* exitCode);
void CopyStr(char* dst, size_t cap, const std::string& src);

// Log to file + in-memory ring (shown in the UI's Log page).
void LogInit(const std::string& path);
void Log(const char* fmt, ...);
std::vector<std::string> LogTail(size_t n);

}  // namespace td
