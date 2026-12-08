// kinex_light2p — the 2D+ light CPU reference from the command line.
//   kinex_light2p shot  [--out file.png] [--scale N] [--quality fast|default|offline] [--threads N] [--no-light]
//   kinex_light2p bench [--scale N] [--threads N]
// Renders the reference "building" scene (spec 4.15) and prints timings.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "light2p/light2p.h"

using namespace d3::light2p;

namespace {

Quality quality_by_name(const std::string& n) {
  if (n == "fast") return quality_fast();
  if (n == "offline") return quality_offline();
  return quality_default();
}

void report(const char* label, const LayerStack& s, const Stats& st) {
  const double mpx = static_cast<double>(s.width) * s.height / 1e6;
  std::printf("%-28s %4dx%-4d %8.1f ms  %6.2f Mpx  %8.2f Mrays  %8.2f Msteps  %6.1f ns/step\n", label, s.width,
              s.height, st.ms, mpx, static_cast<double>(st.rays) / 1e6, static_cast<double>(st.steps) / 1e6,
              st.steps ? st.ms * 1e6 / static_cast<double>(st.steps) : 0.0);
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  std::string out = "light2p.png", quality = "default";
  int scale = 8, threads = static_cast<int>(std::thread::hardware_concurrency());
  bool lighting = true;
  for (int i = 2; i < argc; ++i) {
    const std::string a = argv[i];
    const bool has = i + 1 < argc;
    if (a == "--out" && has) out = argv[++i];
    else if (a == "--scale" && has) scale = std::atoi(argv[++i]);
    else if (a == "--quality" && has) quality = argv[++i];
    else if (a == "--threads" && has) threads = std::atoi(argv[++i]);
    else if (a == "--no-light") lighting = false;
    else {
      std::fprintf(stderr, "unknown argument '%s'\n", a.c_str());
      return 2;
    }
  }
  if (scale < 1 || scale > 48) scale = 8;
  if (threads < 1) threads = 1;

  if (mode == "shot") {
    LayerStack s = demo_building(scale);
    s.lighting = lighting;
    if (const std::string err = s.validate(); !err.empty()) {
      std::fprintf(stderr, "invalid scene: %s\n", err.c_str());
      return 1;
    }
    Quality q = quality_by_name(quality);
    q.threads = threads;
    Stats st;
    const auto img = render(s, q, &st);
    std::string err;
    if (!write_png(out, img, s.width, s.height, err)) {
      std::fprintf(stderr, "%s\n", err.c_str());
      return 1;
    }
    report(("shot " + quality).c_str(), s, st);
    std::printf("wrote %s (hash %016llx)\n", out.c_str(), static_cast<unsigned long long>(hash_bytes(img)));
    return 0;
  }
  if (mode == "bench") {
    std::printf("2D+ light CPU reference, building scene: 4 layers, 3 lights. %d hardware threads.\n",
                static_cast<int>(std::thread::hardware_concurrency()));
    for (const char* qn : {"fast", "default", "offline"}) {
      for (int th : {1, threads}) {
        LayerStack s = demo_building(scale);
        Quality q = quality_by_name(qn);
        q.threads = th;
        Stats best;
        best.ms = 1e30;
        for (int rep = 0; rep < 3; ++rep) {  // best of three
          Stats st;
          render(s, q, &st);
          if (st.ms < best.ms) best = st;
        }
        report((std::string(qn) + ", " + std::to_string(th) + " thr").c_str(), s, best);
        if (threads == 1) break;
      }
    }
    LayerStack s = demo_building(scale);
    s.lighting = false;
    Stats st;
    render(s, quality_default(), &st);
    report("lighting off", s, st);
    return 0;
  }
  std::fprintf(stderr, "usage: kinex_light2p shot|bench [--out f.png] [--scale N] [--quality fast|default|offline] "
                       "[--threads N] [--no-light]\n");
  return 2;
}
