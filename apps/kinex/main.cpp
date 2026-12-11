// Kinex command-line app: manifest dump, subcommands from the table below
// (run/shot: apps/kinex/runtime.cpp).
#include <cstdio>
#include <string>
#include <string_view>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "subcommands.h"
#include "mcp/server_stdio.h"
#include "physics2d/builtin_backends.h"
#ifdef KINEX_HAS_RUNTIME
#include "runtime/mcp_runtime.h"
#endif

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

// `kinex <name> ...` -> fn(argc - 1, argv + 1). Add new modes here.
struct Subcommand {
  const char* name;
  int (*fn)(int, char**);
  const char* help;
};
constexpr Subcommand kSubcommands[] = {
#ifdef KINEX_HAS_RUNTIME
    {"run", kinex_cli::cmd_run, "run <dir> [--light g2d|raypath] [--validation] [--frames N] [--report] [--no-vsync] [--width W] [--height H] [--no-splash] [--fps 30|60|120]  open in a window (plays the Made with Kinex splash first)"},
    {"shot", kinex_cli::cmd_shot, "shot <dir> --out x.png [--steps N] [--width W --height H]  headless PNG\n  kinex shot [dir] --splash rise|oled|assemble|prism --time S --out x.png [--palette ID] [--demo-game] [--trail]  splash frame"},
#endif
    {nullptr, nullptr, nullptr},
};

void usage() {
  std::fprintf(stderr,
               "Kinex %s (D3 Engine)\n"
               "usage:\n"
               "  kinex --version\n"
               "  kinex --dump-manifest      print all commands as JSON (stdout)\n",
               d3::kKinexVersion);
  for (const Subcommand& c : kSubcommands)
    if (c.name) std::fprintf(stderr, "  kinex %s\n", c.help);
}

}  // namespace

int main(int argc, char** argv) {
  d3::register_builtin_physics_backends();  // physics.info / project.set_physics_backend see them
  if (argc < 2) {
    usage();
    return 2;
  }
  const std::string_view arg = argv[1];
  if (arg == "--version") {
    std::printf("Kinex %s (D3 Engine)\n", d3::kKinexVersion);
    return 0;
  }
  if (arg == "--dump-manifest") {
    d3::Registry reg;
    d3::register_builtin_commands(reg);
    const std::string text = reg.manifest().dump(2) + "\n";
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);  // LF only: identical bytes on every OS
#endif
    std::fwrite(text.data(), 1, text.size(), stdout);
    return 0;
  }
  for (const Subcommand& c : kSubcommands)
    if (c.name && arg == c.name) return c.fn(argc - 1, argv + 1);
  if (arg == "--mcp") {
#ifdef KINEX_HAS_RUNTIME
    d3::McpRuntime runtime;  // outlives the server inside mcp_main
    return d3::mcp::mcp_main(argc, argv, &runtime);
#else
    return d3::mcp::mcp_main(argc, argv);
#endif
  }
  usage();
  return 2;
}
