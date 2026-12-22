// Splash settings, palettes, styles and timeline lengths. See splash.h.
#include "splash/splash.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "commands/schema.h"

namespace d3::splash {

using nlohmann::json;

namespace {

constexpr vec3 rgb(unsigned v) {
  return {float((v >> 16) & 255) / 255.0f, float((v >> 8) & 255) / 255.0f, float(v & 255) / 255.0f};
}

vec3 mix(vec3 a, vec3 b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}; }

float lin(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float luminance(vec3 c) { return 0.2126f * lin(c.x) + 0.7152f * lin(c.y) + 0.0722f * lin(c.z); }

}  // namespace

const std::vector<StyleInfo>& styles() {
  static const std::vector<StyleInfo> s = {
      {"rise", "Подъём",
       "MADE WITH and KINEX fade in, the lockup rises, a line draws under it and the subtitle appears."},
      {"oled", "OLED-след",
       "The text drops in under an accent curtain and leaves an accent-coloured ghost trail, like an OLED screen "
       "(the trail is always on here)."},
      {"assemble", "Сборка",
       "Particles fly in from the screen edges and assemble KINEX, then the word becomes crisp."},
      {"prism", "Призма · D3 Graphics 2D",
       "Real-time d3graphics2d light: a white beam through a glass prism disperses into a spectrum that sweeps "
       "across KINEX. Always on a black background (palette colours are used for the small text)."},
  };
  return s;
}

bool is_style(std::string_view id) {
  for (const StyleInfo& s : styles())
    if (id == s.id) return true;
  return false;
}

const std::vector<Palette>& palettes() {
  static const std::vector<Palette> p = {
      {"graphite", "Графит", rgb(0x0a0b0d), rgb(0xf3f4f6), rgb(0x6f7784), rgb(0x78b4ff)},
      {"paper", "Бумага", rgb(0xf5f5f2), rgb(0x111213), rgb(0x85857f), rgb(0x0a5cff)},
      {"oled", "OLED", rgb(0x000000), rgb(0xffffff), rgb(0x6b6b78), rgb(0x8a3dff)},
      {"concrete", "Бетон", rgb(0xefefec), rgb(0x1b1b1b), rgb(0x8c8c88), rgb(0x4a4a4a)},
      {"sunset", "Закат", rgb(0x150c14), rgb(0xffe9dc), rgb(0xa07a86), rgb(0xff5a3c)},
      {"mint", "Мята", rgb(0x0a1412), rgb(0xe6fff6), rgb(0x5f8a7f), rgb(0x3dffb0)},
      {"crimson", "Багрянец", rgb(0x0c0606), rgb(0xf4e9e9), rgb(0x7a5a5a), rgb(0xe0242f)},
  };
  return p;
}

const Palette* find_palette(std::string_view id) {
  for (const Palette& p : palettes())
    if (id == p.id) return &p;
  return nullptr;
}

bool parse_hex_color(std::string_view s, vec3& out) {
  if (s.size() != 7 || s[0] != '#') return false;
  unsigned v = 0;
  for (std::size_t i = 1; i < 7; ++i) {
    const char c = s[i];
    unsigned d = 0;
    if (c >= '0' && c <= '9') d = unsigned(c - '0');
    else if (c >= 'a' && c <= 'f') d = unsigned(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = unsigned(c - 'A' + 10);
    else return false;
    v = v * 16 + d;
  }
  out = rgb(v);
  return true;
}

std::string hex_color(vec3 c) {
  const auto b = [](float v) { return unsigned(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
  char buf[8];
  std::snprintf(buf, sizeof buf, "#%02x%02x%02x", b(c.x), b(c.y), b(c.z));
  return buf;
}

const json& settings_schema() {
  static const json s = [] {
    json styles_enum = json::array(), pal_enum = json::array();
    for (const StyleInfo& st : styles()) styles_enum.push_back(st.id);
    for (const Palette& p : palettes()) pal_enum.push_back(p.id);
    const json color{{"type", json::array({"string", "null"})},
                     {"minLength", 7},
                     {"maxLength", 7},
                     {"description", "#rrggbb; null = the palette's colour"}};
    json j = json::parse(R"J({"type":"object","properties":{
      "enabled":{"type":"boolean","description":"play the splash at game start (default true)"},
      "font":{"type":"string","minLength":1,"maxLength":256,"description":"KINEX font: default (Inter) or a project-relative .ttf/.otf"},
      "weight":{"type":"number","minimum":0,"maximum":1,"description":"KINEX boldness 0..1 (default 0.5)"},
      "scale":{"type":"number","minimum":0.6,"maximum":1.4,"description":"KINEX size (default 1)"},
      "subtitle":{"type":"string","maxLength":64,"description":"line under KINEX (default D3 ENGINE)"},
      "made_with":{"type":"boolean","description":"show MADE WITH above KINEX"},
      "line":{"type":"boolean","description":"draw the line under KINEX"},
      "hold":{"type":"number","minimum":0,"maximum":3,"description":"extra seconds before the fade-out (default 0)"},
      "trail":{"type":"boolean","description":"OLED ghost trail on every style (always on in oled)"},
      "trail_strength":{"type":"number","minimum":0.2,"maximum":1,"description":"trail opacity (default 0.75)"},
      "trail_length_ms":{"type":"number","minimum":15,"maximum":80,"description":"lag between trail ghosts, ms (default 40)"},
      "demo_game":{"type":"boolean","description":"D3 - Demonstration game: adds the bottom line KINEX: DEMONSTRATION GAME"}},
      "additionalProperties":false})J");
    j["properties"]["style"] = json{{"enum", styles_enum}, {"description", "rise | oled | assemble | prism"}};
    j["properties"]["palette"] = json{{"enum", pal_enum}, {"description", "the prototype's palettes"}};
    j["properties"]["colors"] = json{
        {"type", "object"},
        {"description", "custom colours over the palette; null removes an override"},
        {"properties",
         {{"bg", color}, {"fg", color}, {"sub", color}, {"accent", color}}},
        {"additionalProperties", false}};
    return j;
  }();
  return s;
}

bool apply_json(const json& j, Settings& s, std::string& error) {
  if (!validate_schema(settings_schema(), j, error, "splash")) return false;
  Settings n = s;
  n.enabled = j.value("enabled", n.enabled);
  n.style = j.value("style", n.style);
  n.palette = j.value("palette", n.palette);
  n.font = j.value("font", n.font);
  n.weight = j.value("weight", n.weight);
  n.scale = j.value("scale", n.scale);
  n.subtitle = j.value("subtitle", n.subtitle);
  n.made_with = j.value("made_with", n.made_with);
  n.line = j.value("line", n.line);
  n.hold = j.value("hold", n.hold);
  n.trail = j.value("trail", n.trail);
  n.trail_strength = j.value("trail_strength", n.trail_strength);
  n.trail_length_ms = j.value("trail_length_ms", n.trail_length_ms);
  n.demo_game = j.value("demo_game", n.demo_game);
  if (j.contains("colors")) {
    const json& c = j["colors"];
    const auto one = [&](const char* key, bool& has, vec3& v) {
      if (!c.contains(key)) return true;
      if (c[key].is_null()) {
        has = false;
        return true;
      }
      if (!parse_hex_color(c[key].get<std::string>(), v)) {
        error = std::string("splash.colors.") + key + ": not #rrggbb";
        return false;
      }
      has = true;
      return true;
    };
    if (!one("bg", n.has_bg, n.bg) || !one("fg", n.has_fg, n.fg) || !one("sub", n.has_sub, n.sub) ||
        !one("accent", n.has_acc, n.acc))
      return false;
  }
  s = std::move(n);
  return true;
}

json to_json(const Settings& s) {
  json j{{"enabled", s.enabled},
         {"style", s.style},
         {"palette", s.palette},
         {"font", s.font},
         {"weight", s.weight},
         {"scale", s.scale},
         {"subtitle", s.subtitle},
         {"made_with", s.made_with},
         {"line", s.line},
         {"hold", s.hold},
         {"trail", s.trail},
         {"trail_strength", s.trail_strength},
         {"trail_length_ms", s.trail_length_ms},
         {"demo_game", s.demo_game}};
  json c = json::object();
  if (s.has_bg) c["bg"] = hex_color(s.bg);
  if (s.has_fg) c["fg"] = hex_color(s.fg);
  if (s.has_sub) c["sub"] = hex_color(s.sub);
  if (s.has_acc) c["accent"] = hex_color(s.acc);
  if (!c.empty()) j["colors"] = c;
  return j;
}

Colors resolve_colors(const Settings& s) {
  const Palette* p = find_palette(s.palette);
  if (!p) p = &palettes()[0];
  Colors c;
  c.bg = s.has_bg ? s.bg : p->bg;
  c.fg = s.has_fg ? s.fg : p->fg;
  c.sub = s.has_sub ? s.sub : p->sub;
  c.acc = s.has_acc ? s.acc : p->acc;
  c.light_bg = luminance(c.bg) > 0.4f;
  c.line = mix(c.bg, c.sub, 0.45f);
  return c;
}

double outro_start(const Settings& s) {
  double base = 2.9;  // rise
  if (s.style == "oled") base = 2.85;  // + the trail's tail (duration)
  if (s.style == "assemble" || s.style == "prism") base = 3.0;
  return base + double(std::clamp(s.hold, 0.0f, 3.0f));
}

double duration(const Settings& s) {
  // The OLED trail's last ghost (6 ghosts, trail_length_ms apart) fades out after the text.
  const bool trail = s.style == "oled" || s.trail;
  const double tail = trail ? 6.0 * double(std::clamp(s.trail_length_ms, 15.0f, 80.0f)) / 1000.0 : 0.0;
  return outro_start(s) + kOutroFade + tail;
}

double hit_time(const Settings& s) {
  if (s.style == "oled") return 0.7;
  if (s.style == "assemble") return 1.5;
  if (s.style == "prism") return 1.0;
  return 0.15;
}

}  // namespace d3::splash
