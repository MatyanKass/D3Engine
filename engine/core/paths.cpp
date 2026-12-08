#include "core/paths.h"

#include <algorithm>
#include <cctype>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace d3 {

namespace {

std::filesystem::path executable_dir() {
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size()) return {};
  buf.resize(n);
  return std::filesystem::path(buf).parent_path();
#else
  std::error_code ec;
  const auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::filesystem::path() : p.parent_path();
#endif
}

}  // namespace

std::filesystem::path default_templates_root() {
  std::error_code ec;
  const std::filesystem::path near_exe = executable_dir() / "templates";
  if (!executable_dir().empty() && std::filesystem::is_directory(near_exe, ec)) return near_exe;
#ifdef KINEX_TEMPLATES_DIR
  const std::filesystem::path src(std::u8string(reinterpret_cast<const char8_t*>(KINEX_TEMPLATES_DIR)));
  if (std::filesystem::is_directory(src, ec)) return src;
#endif
  return {};
}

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
  // COM¹ COM² COM³ / LPT¹ LPT² LPT³ (UTF-8 C2 B9 / C2 B2 / C2 B3) are devices too.
  if (stem.size() == 5 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] == '\xC2' &&
      (stem[4] == '\xB9' || stem[4] == '\xB2' || stem[4] == '\xB3'))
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
  // Projects move between Windows and Android, so a path must mean the same on
  // both: '\\' (a separator on one, a plain character on the other) and ':' are
  // refused on every OS.
  if (user_path.find('\\') != std::string::npos) {
    error = "path '" + user_path + "' contains a backslash; use '/' between folders";
    return true;
  }
  if (user_path.find(':') != std::string::npos) {
    error = "path '" + user_path + "' contains ':' (drive letters and alternate streams are not allowed)";
    return true;
  }
  for (const auto& part : user) {
    // Windows drops trailing dots and spaces ("x. " is "x", ".. " is ".."): never portable.
    const std::string name = utf8(part);
    if (name != "." && name != ".." && !name.empty() && (name.back() == '.' || name.back() == ' ')) {
      error = "path '" + user_path + "' has a folder or file name ending in '.' or a space";
      return true;
    }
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
  if (root.empty()) {  // never "unconfined": a session without a project folder has no file access
    error = "no project folder is set for this session; file access is confined to a project folder";
    return false;
  }
  if (reject_unsafe_form(user_path, user, error)) return false;
  // ".." is folded lexically BEFORE the file system is consulted, so the path
  // that is checked below is the path that is used: "missing/../link/x" becomes
  // "link/x" and the link is then examined (weakly_canonical alone would skip it).
  const fs::path norm = user.lexically_normal();
  for (const auto& part : norm) {
    if (part == "..") {
      error = "path '" + user_path + "' is outside the project folder";
      return false;
    }
  }
  const fs::path canon_root = fs::weakly_canonical(fs::absolute(root, ec), ec);
  if (ec) {
    error = "cannot resolve project root: " + ec.message();
    return false;
  }
  auto inside = [&](const fs::path& p) {
    const fs::path rel = p.lexically_relative(canon_root);
    return !rel.empty() && *rel.begin() != "..";
  };
  // Every existing prefix must resolve (links, junctions) to a place inside the
  // root. The first missing component ends the walk: what follows does not exist
  // and has no "..", so it cannot leave the root.
  fs::path walk = canon_root;
  for (const auto& part : norm) {
    if (part.empty() || part == ".") continue;
    walk /= part;
    const fs::file_status st = fs::symlink_status(walk, ec);
    if (ec || st.type() == fs::file_type::not_found) break;
    const fs::path real = fs::canonical(walk, ec);  // fails for a dangling link: refuse it too
    if (ec || !inside(real)) {
      error = "path '" + user_path + "' is outside the project folder (a link leads out of it)";
      return false;
    }
  }
  ec.clear();
  const fs::path candidate = fs::weakly_canonical(canon_root / norm, ec);
  if (ec) {
    error = "cannot resolve path '" + user_path + "': " + ec.message();
    return false;
  }
  if (!inside(candidate)) {
    error = "path '" + user_path + "' is outside the project folder";
    return false;
  }
  out = candidate;
  return true;
}

}  // namespace d3
