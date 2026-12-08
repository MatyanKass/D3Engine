#include "core/log.h"

#include <cstdio>
#include <deque>
#include <mutex>

namespace d3 {
namespace {

constexpr std::size_t kRingSize = 2048;

// Cuts at a UTF-8 character boundary and says how much was dropped.
void cap_line(std::string& m, std::size_t total) {
  if (m.size() <= Log::kMaxLineBytes) return;
  std::size_t n = Log::kMaxLineBytes;
  while (n > 0 && (static_cast<unsigned char>(m[n]) & 0xC0) == 0x80) --n;
  m.resize(n);
  m += " ...[truncated, " + std::to_string(total) + " bytes]";
}

struct LogState {
  std::mutex mu;
  Log::Sink sink;
  std::deque<std::string> ring;
};

LogState& state() {
  static LogState s;
  return s;
}

}  // namespace

const char* log_level_name(LogLevel level) {
  switch (level) {
    case LogLevel::Info: return "info";
    case LogLevel::Warn: return "warn";
    case LogLevel::Error: return "error";
  }
  return "?";
}

namespace {

// One log entry = one line: control characters become visible escapes, so a
// name or script text with "\n[error] ..." cannot forge extra log lines.
void escape_controls(std::string& m) {
  bool clean = true;
  for (unsigned char c : m)
    if ((c < 0x20 && c != '\t') || c == 0x7f) clean = false;
  if (clean) return;
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(m.size() + 16);
  for (unsigned char c : m) {
    if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if ((c < 0x20 && c != '\t') || c == 0x7f) {
      out += "\\x";
      out += hex[c >> 4];
      out += hex[c & 15];
    } else {
      out += static_cast<char>(c);
    }
  }
  m = std::move(out);
}

}  // namespace

void Log::write(LogLevel level, std::string message) {
  // One line is capped (the ring keeps 2048 of them): a script printing huge
  // strings cannot grow the process. Cut before escaping (bounded work), again after.
  const std::size_t total = message.size();
  cap_line(message, total);
  escape_controls(message);
  cap_line(message, total);
  LogState& s = state();
  std::lock_guard lock(s.mu);
  std::string line = std::string("[") + log_level_name(level) + "] " + message;
  if (s.sink) {
    s.sink(level, message);
  } else {
    std::fprintf(stderr, "%s\n", line.c_str());
  }
  s.ring.push_back(std::move(line));
  if (s.ring.size() > kRingSize) s.ring.pop_front();
}

void Log::set_sink(Sink sink) {
  LogState& s = state();
  std::lock_guard lock(s.mu);
  s.sink = std::move(sink);
}

std::vector<std::string> Log::recent(std::size_t max_lines) {
  LogState& s = state();
  std::lock_guard lock(s.mu);
  const std::size_t n = max_lines < s.ring.size() ? max_lines : s.ring.size();
  return std::vector<std::string>(s.ring.end() - static_cast<std::ptrdiff_t>(n), s.ring.end());
}

void Log::clear_recent() {
  LogState& s = state();
  std::lock_guard lock(s.mu);
  s.ring.clear();
}

}  // namespace d3
