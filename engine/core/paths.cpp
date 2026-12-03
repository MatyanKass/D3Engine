#include "core/paths.h"

#include <algorithm>
#include <cctype>

namespace d3 {

namespace fs = std::filesystem;

namespace {

// Windows reserved device names (any extension): CON, PRN, AUX, NUL, COM0-9, LPT0-9.
std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

bool is_device_name(const fs::path& part) {
  std::string stem = utf8(part);
  const auto dot = stem.find('.');
  if (dot != std::string::npos) stem.resize(dot);
  while (!stem.empty() && (stem.back() == ' ')) stem.pop_back();
  std::transform(stem.begin(), stem.end(), stem.begin(),
                 [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$")
    return true;
  if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
      std::isdigit(static_cast<unsigned char>(stem[3])))
    return true;
  return false;
}

// Rejects paths that must never be accepted relative to a sandbox root:
// absolute, drive-qualified ("C:x"), UNC/device ("\srv", "\?\"), rooted
// ("/x", "\x"), alternate data streams ("a:b") and device names ("NUL").
bool reject_unsafe_form(const std::string& user_path, const fs::path& user, std::string& error) {
  if (user.has_root_name() || user.has_root_directory() || user.is_absolute() || user_path.starts_with("/") ||
      user_path.starts_with("\\")) {
    error = "path '" + user_path + "' is absolute; use a path relative to the project folder";
    return true;
  }
  if (user_path.find(':') != std::string::npos) {
    error = "path '" + user_path + "' contains ':' (drive letters and alternate streams are not allowed)";
    return true;
  }
  for (const auto& part : user) {
    if (is_device_name(part)) {
      error = "path '" + user_path + "' names a reserved device ('" + utf8(part) + "')";
      return true;
    }
  }
  return false;
}

}  // namespace

bool resolve_inside(const fs::path& root, const std::string& user_path, fs::path& out, std::string& error) {
  if (user_path.find('\0') != std::string::npos) {
    error = "path contains a NUL byte";
    return false;
  }
  std::error_code ec;
  const fs::path user(std::u8string(user_path.begin(), user_path.end()));  // UTF-8 in
  if (root.empty()) {
    out = fs::weakly_canonical(fs::absolute(user, ec), ec);
    if (ec) {
      error = "cannot resolve path '" + user_path + "': " + ec.message();
      return false;
    }
    return true;
  }
  if (reject_unsafe_form(user_path, user, error)) return false;
  const fs::path canon_root = fs::weakly_canonical(fs::absolute(root, ec), ec);
  if (ec) {
    error = "cannot resolve project root: " + ec.message();
    return false;
  }
  const fs::path candidate = fs::weakly_canonical(canon_root / user, ec);
  if (ec) {
    error = "cannot resolve path '" + user_path + "': " + ec.message();
    return false;
  }
  const fs::path rel = candidate.lexically_relative(canon_root);
  if (rel.empty() || *rel.begin() == "..") {
    error = "path '" + user_path + "' is outside the project folder";
    return false;
  }
  out = candidate;
  return true;
}

}  // namespace d3
