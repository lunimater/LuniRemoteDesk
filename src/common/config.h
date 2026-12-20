// Minimal INI-style key=value store that keeps comments and ordering intact
// when saving, so the .ini files stay hand-editable.
#pragma once
#include <mutex>
#include <string>
#include <vector>

namespace td {

class Config {
 public:
  // Loads `path`; if it does not exist, writes `defaults` there first.
  bool Load(const std::string& path, const char* defaults);
  bool Save();

  std::string Get(const std::string& key, const std::string& def = "") const;
  int GetInt(const std::string& key, int def) const;
  bool GetBool(const std::string& key, bool def) const;
  void Set(const std::string& key, const std::string& value);
  void SetInt(const std::string& key, int v) { Set(key, std::to_string(v)); }
  void SetBool(const std::string& key, bool v) { Set(key, v ? "1" : "0"); }
  const std::string& Path() const { return path_; }

 private:
  int FindLine(const std::string& key) const;
  std::string path_;
  std::vector<std::string> lines_;
  mutable std::mutex mu_;
};

extern const char* kHostDefaults;
extern const char* kClientDefaults;

}  // namespace td
