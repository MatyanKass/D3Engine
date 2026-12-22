// Kinex command-line app: manifest dump, subcommands from the table below
// (run/shot: apps/kinex/runtime.cpp).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "script/api_docs.h"
#include "subcommands.h"
#include "mcp/server_stdio.h"
#include "audio/builtin_backends.h"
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
    {"run", kinex_cli::cmd_run, "run <dir> [--light g2d|raypath] [--validation] [--frames N] [--report] [--no-vsync] [--width W] [--height H] [--no-splash] [--fps 30|60|120] [--sim-cost-ms MS]  open in a window (plays the Made with Kinex splash first)"},
    {"shot", kinex_cli::cmd_shot, "shot <dir> --out x.png [--steps N] [--width W --height H]  headless PNG\n  kinex shot [dir] --splash rise|oled|assemble|prism --time S --out x.png [--palette ID] [--demo-game] [--trail]  splash frame"},
#endif
    {nullptr, nullptr, nullptr},
};

void usage() {
  std::fprintf(stderr,
               "Kinex %s (D3 Engine)\n"
               "usage:\n"
               "  kinex --version\n"
               "  kinex --dump-manifest      print all commands as JSON (stdout)\n"
               "  kinex --dump-dts           print the script API as TypeScript declarations (stdout)\n"
               "  kinex --dump-docs <dir>    write the API reference (Markdown) into <dir>\n",
               d3::kKinexVersion);
  for (const Subcommand& c : kSubcommands)
    if (c.name) std::fprintf(stderr, "  kinex %s\n", c.help);
}

// --dump-dts (stdout) / --dump-docs <dir>: generated from the registry (script/api_docs.h).
int dump_api_docs(int argc, char** argv) {
  d3::Registry reg;
  d3::register_builtin_commands(reg);
  if (std::string_view(argv[1]) == "--dump-dts") {
    const std::string text = d3::generate_dts(reg);
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);  // LF only
#endif
    std::fwrite(text.data(), 1, text.size(), stdout);
    return 0;
  }
  if (argc < 3) {
    std::fprintf(stderr, "usage: kinex --dump-docs <dir>\n");
    return 2;
  }
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::u8path(argv[2]);
  std::filesystem::create_directories(dir, ec);
  for (const auto& [name, text] : d3::generate_api_docs(reg)) {
    std::ofstream f(dir / name, std::ios::binary);
    f << text;
    if (!f) {
      std::fprintf(stderr, "kinex: cannot write %s\n", (dir / name).string().c_str());
      return 1;
    }
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  d3::register_builtin_audio_backends();    // audio.backends / project.set_audio_backend see them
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
  if (arg == "--dump-dts" || arg == "--dump-docs") return dump_api_docs(argc, argv);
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
