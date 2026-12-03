// Kinex command-line app (v0): manifest dump. Runtime modes (run/shot/--mcp)
// are added in E4/E5.
#include <cstdio>
#include <string>
#include <string_view>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "mcp/server_stdio.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

void usage() {
  std::fprintf(stderr,
               "Kinex %s (D3 Engine)\n"
               "usage:\n"
               "  kinex --version\n"
               "  kinex --dump-manifest      print all commands as JSON (stdout)\n",
               d3::kKinexVersion);
}

}  // namespace

int main(int argc, char** argv) {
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
  if (arg == "--mcp") return d3::mcp::mcp_main(argc, argv);
  usage();
  return 2;
}
