// Kinex on Android: SDL_main for SDLActivity.
// 1. stdout/stderr -> logcat (tag "Kinex"): the engine logs to stderr.
// 2. Unpacks assets/project/** (list in assets/project.files) into internal storage,
//    because World::open reads a real folder.
// 3. Runs the CLI's `kinex run <dir>` (apps/kinex/main.cpp, compiled with main=kinex_cli_main).
#include <android/log.h>
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

int kinex_cli_main(int argc, char** argv);

namespace {

constexpr const char* kTag = "Kinex";

int g_pipe[2] = {-1, -1};

void* log_pump(void*) {
  std::string line;
  char buf[1024];
  for (;;) {
    const ssize_t n = read(g_pipe[0], buf, sizeof buf);
    if (n <= 0) break;
    for (ssize_t i = 0; i < n; ++i) {
      if (buf[i] != '\n') {
        line += buf[i];
        continue;
      }
      const int prio = line.rfind("[error]", 0) == 0                  ? ANDROID_LOG_ERROR
                       : line.rfind("[warn]", 0) == 0                 ? ANDROID_LOG_WARN
                       : line.find("failed") != std::string::npos ? ANDROID_LOG_ERROR
                                                                      : ANDROID_LOG_INFO;
      __android_log_write(prio, kTag, line.c_str());
      line.clear();
    }
  }
  return nullptr;
}

void redirect_stdio_to_logcat() {
  if (g_pipe[0] >= 0 || pipe(g_pipe) != 0) return;
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  dup2(g_pipe[1], STDOUT_FILENO);
  dup2(g_pipe[1], STDERR_FILENO);
  pthread_t t;
  if (pthread_create(&t, nullptr, log_pump, nullptr) == 0) pthread_detach(t);
}

bool safe_relative(const std::string& p) {
  if (p.empty() || p[0] == '/' || p.find('\\') != std::string::npos) return false;
  std::size_t start = 0;
  while (start <= p.size()) {
    const std::size_t end = p.find('/', start);
    const std::string part = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (part.empty() || part == "." || part == "..") return false;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return true;
}

// Copies assets/project/** to <internal>/project. Returns the folder or "" on error.
std::string unpack_project() {
  const char* internal = SDL_GetAndroidInternalStoragePath();
  if (!internal) {
    __android_log_print(ANDROID_LOG_ERROR, kTag, "no internal storage path: %s", SDL_GetError());
    return {};
  }
  const std::filesystem::path root = std::filesystem::path(internal) / "project";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);  // always start from the packaged state
  size_t list_size = 0;
  char* list = static_cast<char*>(SDL_LoadFile("project.files", &list_size));
  if (!list) {
    __android_log_print(ANDROID_LOG_ERROR, kTag, "assets/project.files missing: %s", SDL_GetError());
    return {};
  }
  const std::string text(list, list_size);
  SDL_free(list);
  int count = 0;
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    std::string rel = text.substr(pos, nl - pos);
    pos = nl + 1;
    if (!rel.empty() && rel.back() == '\r') rel.pop_back();
    if (rel.empty()) continue;
    if (!safe_relative(rel)) {
      __android_log_print(ANDROID_LOG_ERROR, kTag, "bad asset path '%s'", rel.c_str());
      return {};
    }
    size_t size = 0;
    void* data = SDL_LoadFile(("project/" + rel).c_str(), &size);
    if (!data) {
      __android_log_print(ANDROID_LOG_ERROR, kTag, "asset project/%s: %s", rel.c_str(), SDL_GetError());
      return {};
    }
    const std::filesystem::path dst = root / rel;
    std::filesystem::create_directories(dst.parent_path(), ec);
    std::ofstream f(dst, std::ios::binary | std::ios::trunc);
    f.write(static_cast<const char*>(data), std::streamsize(size));
    SDL_free(data);
    if (!f) {
      __android_log_print(ANDROID_LOG_ERROR, kTag, "cannot write %s", dst.c_str());
      return {};
    }
    ++count;
  }
  __android_log_print(ANDROID_LOG_INFO, kTag, "unpacked %d project files to %s", count, root.c_str());
  return root.string();
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int SDL_main(int /*argc*/, char* /*argv*/[]) {
  redirect_stdio_to_logcat();
  // Landscape only (the 2D demo is authored for 16:9); applies when the window is created.
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  const std::string dir = unpack_project();
  if (dir.empty()) return 1;
  std::vector<std::string> args = {"kinex", "run", dir};
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  const int rc = kinex_cli_main(int(args.size()), argv.data());
  __android_log_print(rc == 0 ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, kTag, "kinex run exited with %d", rc);
  std::fflush(stdout);
  std::fflush(stderr);
  return rc;
}
