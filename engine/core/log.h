// Kinex (D3 Engine) — logging. Writes to stderr by default (stdout is reserved
// for machine protocols such as MCP stdio) and keeps a ring buffer of recent
// lines for `logs.read`.
#pragma once

#include <cstddef>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace d3 {

enum class LogLevel { Info, Warn, Error };

const char* log_level_name(LogLevel level);

class Log {
 public:
  using Sink = std::function<void(LogLevel, std::string_view)>;

  template <class... A>
  static void info(std::format_string<A...> fmt, A&&... args) {
    write(LogLevel::Info, std::format(fmt, std::forward<A>(args)...));
  }
  template <class... A>
  static void warn(std::format_string<A...> fmt, A&&... args) {
    write(LogLevel::Warn, std::format(fmt, std::forward<A>(args)...));
  }
  template <class... A>
  static void error(std::format_string<A...> fmt, A&&... args) {
    write(LogLevel::Error, std::format(fmt, std::forward<A>(args)...));
  }

  // Longest message kept for one line; the rest is cut and replaced by
  // " ...[truncated, N bytes]" (N = original size).
  static constexpr std::size_t kMaxLineBytes = 4096;

  static void write(LogLevel level, std::string message);
  // nullptr restores the default stderr sink.
  static void set_sink(Sink sink);
  // Most recent lines, oldest first, formatted as "[level] message".
  static std::vector<std::string> recent(std::size_t max_lines = 200);
  static void clear_recent();
};

}  // namespace d3
