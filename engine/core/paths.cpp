#include "core/paths.h"

namespace d3 {

namespace fs = std::filesystem;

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
