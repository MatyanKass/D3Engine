// Kinex (D3 Engine) — the "Made with Kinex" splash: settings, palettes, styles and the
// timeline lengths. Pure data, no GPU: lives in d3engine so the project file, the
// splash.* commands and scripts can use it. Drawing is engine/splash/splash_draw.h.
//
// Settings are stored in kinex.project.json under "splash" (absent = defaults):
//   {"enabled":true,"style":"rise","palette":"graphite","colors":{"bg":"#000000"},
//    "font":"default","weight":0.5,"scale":1,"subtitle":"D3 ENGINE","made_with":true,
//    "line":true,"hold":0,"trail":false,"trail_strength":0.75,"trail_length_ms":40,
//    "demo_game":false}
// Styles and palettes follow the HTML prototype (prototypes/splash/index.html).
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/vec.h"

namespace d3::splash {

struct StyleInfo {
  const char* id;
  const char* name;  // as in the prototype (Russian)
  const char* description;
};
// rise, oled, assemble, prism.
const std::vector<StyleInfo>& styles();
bool is_style(std::string_view id);

struct Palette {
  const char* id;
  const char* name;
  vec3 bg, fg, sub, acc;
};
// graphite, paper, oled, concrete, sunset, mint, crimson (the prototype's seven).
const std::vector<Palette>& palettes();
const Palette* find_palette(std::string_view id);

struct Settings {
  bool enabled = true;
  std::string style = "rise";
  std::string palette = "graphite";
  // Custom colours over the palette ("#rrggbb" in JSON); has_* = overridden.
  bool has_bg = false, has_fg = false, has_sub = false, has_acc = false;
  vec3 bg{}, fg{}, sub{}, acc{};
  std::string font = "default";  // "default" (Inter) or a project-relative .ttf/.otf for KINEX
  float weight = 0.5f;           // 0..1: how much KINEX is emboldened (SDF dilation)
  float scale = 1.0f;            // 0.6..1.4: KINEX size
  std::string subtitle = "D3 ENGINE";
  bool made_with = true;
  bool line = true;
  float hold = 0.0f;  // s, 0..3: extra time before the fade-out
  bool trail = false;  // OLED ghost trail on every style (always on in "oled")
  float trail_strength = 0.75f;   // 0.2..1
  float trail_length_ms = 40.0f;  // 15..80: lag between ghosts
  bool demo_game = false;         // bottom line "KINEX: DEMONSTRATION GAME"
  bool operator==(const Settings&) const = default;
};

// JSON schema of the settings object (every field optional).
const nlohmann::json& settings_schema();
// Applies the fields present in `j` over `s` (validated; on error `s` is unchanged).
bool apply_json(const nlohmann::json& j, Settings& s, std::string& error);
// All fields (colours only when overridden).
nlohmann::json to_json(const Settings& s);

// Final colours of a settings set (palette + overrides) and the derived ones.
struct Colors {
  vec3 bg, fg, sub, acc;
  vec3 line;  // mix(bg, sub, .45)
  bool light_bg = false;
};
Colors resolve_colors(const Settings& s);

bool parse_hex_color(std::string_view s, vec3& out);
std::string hex_color(vec3 c);

// Timeline. All times in seconds from the start of the splash.
inline constexpr double kSkipAfter = 1.0;  // input before this is ignored
inline constexpr double kSkipFade = 0.45;  // a skip fades to the background this long
inline constexpr double kOutroFade = 1.0;  // the regular fade-out at the end
inline constexpr double kGameFadeIn = 0.4; // the game fades in from the background after the splash
double outro_start(const Settings& s);  // style's own moment + hold
double duration(const Settings& s);     // outro_start + kOutroFade (+ the OLED trail's tail)
double hit_time(const Settings& s);     // when KINEX lands (the demo line follows it)

}  // namespace d3::splash
