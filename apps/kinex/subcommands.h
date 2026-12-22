// Kinex CLI subcommands: one function per `kinex <name> ...` (argv[0] = name).
#pragma once

namespace kinex_cli {

int cmd_run(int argc, char** argv);   // kinex run <dir> [--validation]          (runtime.cpp)
int cmd_shot(int argc, char** argv);  // kinex shot <dir> --out x.png [--steps N] (runtime.cpp)

}  // namespace kinex_cli
