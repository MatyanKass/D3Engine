// audio.* commands. They talk to Context::audio (IAudio), so they work in every
// session that runs a world (kinex run, playtest under MCP, scripts) and fail with
// NoAudio in edit-only sessions. Not undoable: they change what is playing, not the
// scene. Effect "audio.write" (granted to scripts and MCP by default).
#include <string>

#include "audio/audio_api.h"
#include "audio/backends.h"
#include "commands/builtin.h"
#include "commands/registry.h"
#include "scene/components.h"
#include "scene/scene.h"
#include "scene/project.h"
#include "script/script_common.h"

namespace d3 {

using nlohmann::json;

namespace {

Result no_audio() {
  return Result::failure("NoAudio", "no running world with sound in this session (kinex run, or a playtest under MCP)");
}

json num(const char* doc, double mn, double mx, const char* units = nullptr) {
  json s{{"type", "number"}, {"minimum", mn}, {"maximum", mx}, {"description", doc}};
  if (units) s["x-units"] = units;
  return s;
}

json enum_of(const std::vector<std::string>& names, const char* doc) {
  return json{{"type", "string"}, {"enum", names}, {"description", doc}};
}

const std::vector<std::string>& voice_buses() {
  static const std::vector<std::string> v{"music", "sfx", "ui"};
  return v;
}

// Common play parameters (both play and play_at).
json play_props(bool spatial) {
  json p{{"clip", json{{"type", "string"}, {"minLength", 1}, {"maxLength", 1024},
                       {"description", "project-relative .wav (PCM 8/16/24/32, float) or .ogg (Vorbis)"}}},
         {"volume", num("amplitude, default 1", 0, 4)},
         {"pitch", num("playback rate, default 1", 0.05, 8)},
         {"loop", json{{"type", "boolean"}, {"description", "repeat until stopped"}}},
         {"bus", enum_of(voice_buses(), "mixer bus, default sfx (music for streamed music)")},
         {"priority", json{{"type", "integer"}, {"minimum", 0}, {"maximum", 255},
                           {"description", "0..255, default 128: higher steals lower when voices run out"}}},
         {"stream", json{{"type", "boolean"}, {"description", "decode an .ogg progressively (long music)"}}}};
  if (spatial) {
    p["pos"] = json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
                    {"description", "world position (absent = the entity's position)"}, {"x-units", "m"}};
    p["entity"] = json{{"type", "integer"}, {"minimum", 1}, {"description", "owner entity: the voice follows it"}};
    p["min_distance"] = num("full volume inside, default 1", 0, 1e5, "m");
    p["max_distance"] = num("silent beyond, default 50", 0, 1e5, "m");
  } else {
    p["entity"] = json{{"type", "integer"}, {"minimum", 1},
                       {"description", "owner entity (for audio.stop and SoundEnded); not positioned"}};
  }
  return p;
}

bool parse_play(const json& p, AudioPlay& a) {
  a.clip = p["clip"].get<std::string>();
  a.volume = p.value("volume", 1.0f);
  a.pitch = p.value("pitch", 1.0f);
  a.loop = p.value("loop", false);
  a.bus = p.value("bus", std::string(p.value("stream", false) ? "music" : "sfx"));
  a.priority = p.value("priority", 128);
  a.stream = p.value("stream", false);
  if (p.contains("entity")) a.entity = p["entity"].get<EntityId>();
  a.min_distance = p.value("min_distance", 1.0f);
  a.max_distance = p.value("max_distance", 50.0f);
  if (p.contains("pos")) {
    a.has_pos = true;
    a.pos = {p["pos"][0].get<float>(), p["pos"][1].get<float>()};
  }
  return true;
}

Result do_play(Context& ctx, AudioPlay a) {
  if (!ctx.audio) return no_audio();
  if (a.spatial && !a.has_pos && (a.entity == kNoEntity || !ctx.scene || !ctx.scene->find(a.entity)))
    return Result::failure("InvalidParams", "params: give pos or an existing entity");
  if (a.max_distance <= a.min_distance)
    return Result::failure("InvalidParams", "params.max_distance: must be greater than min_distance");
  if (a.spatial && !a.has_pos && ctx.scene) a.pos = ctx.scene->world_transform(a.entity).pos;
  std::uint32_t voice = 0;
  std::string code, error;
  if (!ctx.audio->play(a, voice, code, error)) return Result::failure(code, error);
  if (a.entity != kNoEntity) ctx.touch(a.entity);
  return Result::success(json{{"voice", voice}});
}

json voice_json(const AudioVoiceInfo& v) {
  json j{{"voice", v.id},     {"clip", v.clip},         {"bus", v.bus},         {"volume", float_json(v.volume)},
         {"pitch", float_json(v.pitch)}, {"loop", v.loop}, {"spatial", v.spatial}, {"stream", v.stream},
         {"stopping", v.stopping}, {"priority", v.priority}, {"age", float_json(float(v.age))}};
  if (v.entity != kNoEntity) j["entity"] = v.entity;
  if (v.spatial) {
    j["pos"] = json::array({float_json(v.pos.x), float_json(v.pos.y)});
    j["distance"] = float_json(v.distance);
  }
  if (v.modal) j["modal"] = true;
  return j;
}

const json kVoiceResult = json::parse(R"({"type":"object","properties":{"voice":{"type":"integer"}}})");

}  // namespace

void register_audio_script_events() {
  if (find_script_event("SoundEnded")) return;
  ScriptEventDesc d;
  d.name = "SoundEnded";
  d.scope = ScriptEventDesc::Scope::Global;
  d.doc = "A voice started with audio.play / audio.play_at (or an AudioSource) finished; after Heartbeat of the step.";
  d.args = {{"voice", "integer", "", "voice id returned by audio.play / audio.play_at"},
            {"entity", "integer", "", "owner entity, 0 when the voice has none"},
            {"reason", "string", "", "ended | stopped | stolen (a higher-priority voice took its slot)"}};
  add_script_event(std::move(d));
}

void register_audio_commands(Registry& reg) {
  register_audio_script_events();
  reg.add(CommandDesc{
      "audio.play", "audio",
      "Play a clip without position (music, UI, ambience). Returns the voice id; script event "
      "kinex.SoundEnded(voice, entity, reason) fires when it ends.",
      json{{"type", "object"}, {"properties", play_props(false)}, {"required", {"clip"}}, {"additionalProperties", false}},
      kVoiceResult, {"audio.write"}, false,
      [](Context& ctx, const json& p) {
        AudioPlay a;
        parse_play(p, a);
        a.spatial = false;
        return do_play(ctx, a);
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.play_at", "audio",
      "Play a clip at a world position or on an entity (D3 Sound 2D: equal-power pan, inverse distance, ISO 9613 "
      "air absorption, propagation delay, reverb send). Returns the voice id.",
      json{{"type", "object"}, {"properties", play_props(true)}, {"required", {"clip"}}, {"additionalProperties", false}},
      kVoiceResult, {"audio.write"}, false,
      [](Context& ctx, const json& p) {
        AudioPlay a;
        parse_play(p, a);
        a.spatial = true;
        return do_play(ctx, a);
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.stop", "audio", "Stop one voice, every voice of an entity, or everything (with a fade).",
      json{{"type", "object"},
           {"properties",
            {{"voice", json{{"type", "integer"}, {"minimum", 1}, {"description", "voice id from audio.play"}}},
             {"entity", json{{"type", "integer"}, {"minimum", 1}, {"description", "stop this entity's voices"}}},
             {"all", json{{"type", "boolean"}, {"description", "stop every voice"}}},
             {"fade", num("fade-out, default 0.05", 0, 30, "s")}}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"stopped":{"type":"integer"}}})"), {"audio.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.audio) return no_audio();
        const int given = int(p.contains("voice")) + int(p.contains("entity")) + int(p.value("all", false));
        if (given != 1) return Result::failure("InvalidParams", "params: give exactly one of voice, entity, all");
        const float fade = p.value("fade", 0.05f);
        int n = 0;
        if (p.contains("voice")) {
          if (!ctx.audio->stop(p["voice"].get<std::uint32_t>(), fade))
            return Result::failure("NotFound", "no voice " + std::to_string(p["voice"].get<std::uint32_t>()));
          n = 1;
        } else if (p.contains("entity")) {
          n = ctx.audio->stop_entity(p["entity"].get<EntityId>(), fade);
        } else {
          n = ctx.audio->stop_all(fade);
        }
        return Result::success(json{{"stopped", n}});
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.set_volume", "audio", "Change the volume (and optionally the pitch) of a playing voice; glides in 4 ms.",
      json{{"type", "object"},
           {"properties",
            {{"voice", json{{"type", "integer"}, {"minimum", 1}, {"description", "voice id"}}},
             {"volume", num("amplitude", 0, 4)},
             {"pitch", num("playback rate", 0.05, 8)}}},
           {"required", {"voice", "volume"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"voice":{"type":"integer"}}})"), {"audio.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.audio) return no_audio();
        const auto v = p["voice"].get<std::uint32_t>();
        if (!ctx.audio->set_volume(v, p["volume"].get<float>()))
          return Result::failure("NotFound", "no voice " + std::to_string(v));
        if (p.contains("pitch")) ctx.audio->set_pitch(v, p["pitch"].get<float>());
        return Result::success(json{{"voice", v}});
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.set_bus_volume", "audio", "Volume of a mixer bus: master (after the limiter input), music, sfx, ui.",
      json{{"type", "object"},
           {"properties", {{"bus", enum_of(audio_bus_names(), "bus")}, {"volume", num("amplitude, 1 = 0 dB", 0, 4)}}},
           {"required", {"bus", "volume"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"bus":{"type":"string"},"volume":{"type":"number"},)"
                  R"("previous":{"type":"number"}}})"),
      {"audio.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.audio) return no_audio();
        const std::string bus = p["bus"].get<std::string>();
        const float prev = ctx.audio->bus_volume(bus);
        if (!ctx.audio->set_bus_volume(bus, p["volume"].get<float>()))
          return Result::failure("InvalidParams", "params.bus: unknown bus");
        return Result::success(json{{"bus", bus}, {"volume", float_json(ctx.audio->bus_volume(bus))},
                                    {"previous", float_json(prev)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.set_reverb", "audio",
      "Room reverb outside every AudioZone (D3 Sound FDN with octave RT60): none, small_room, hall, cave, outdoor. "
      "Inside an AudioZone the zone's preset wins.",
      json{{"type", "object"},
           {"properties", {{"preset", enum_of(audio_reverb_presets(), "room preset")},
                           {"wet", num("send scale, default 1", 0, 2)}}},
           {"required", {"preset"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"preset":{"type":"string"},"active":{"type":"string"}}})"),
      {"audio.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.audio) return no_audio();
        const std::string preset = p["preset"].get<std::string>();
        if (!ctx.audio->set_reverb(preset, p.value("wet", 1.0f)))
          return Result::failure("InvalidParams", "params.preset: unknown preset");
        return Result::success(json{{"preset", preset}, {"active", ctx.audio->reverb_preset()}});
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.backends", "audio",
      "Sound backends of this build and the one in use: mixer (built in) and d3sound (walls muffle, places echo by "
      "their geometry). Switch with project.set_audio_backend.",
      json{{"type", "object"}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"backend":{"type":"string"},"default":{"type":"string"},)"
                  R"("project_backend":{"type":"string"},"available":{"type":"array"}}})"),
      {}, false,
      [](Context& ctx, const json&) {
        json available = json::array();
        for (const AudioBackendInfo& b : audio_backends())
          available.push_back(json{{"name", b.name}, {"description", b.description}});
        json out{{"default", kDefaultAudioBackend},
                 {"project_backend", ctx.project && !ctx.project->audio_backend.empty() ? ctx.project->audio_backend
                                                                                        : kDefaultAudioBackend},
                 {"available", std::move(available)}};
        if (ctx.audio) out["backend"] = ctx.audio->backend_name();  // of the running world
        return Result::success(std::move(out));
      },
      nullptr});

  reg.add(CommandDesc{
      "audio.list_voices", "audio", "Playing voices (id, clip, bus, entity, position, distance), buses and the room.",
      json{{"type", "object"}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"voices":{"type":"array"},"max_voices":{"type":"integer"},)"
                  R"("reverb":{"type":"string"},"buses":{"type":"object"},"device":{"type":"boolean"}}})"),
      {}, false,
      [](Context& ctx, const json&) {
        if (!ctx.audio) return no_audio();
        json voices = json::array();
        for (const AudioVoiceInfo& v : ctx.audio->voices()) voices.push_back(voice_json(v));
        json buses = json::object();
        for (const std::string& b : audio_bus_names()) buses[b] = float_json(ctx.audio->bus_volume(b));
        return Result::success(json{{"voices", voices},
                                    {"max_voices", ctx.audio->max_voices()},
                                    {"reverb", ctx.audio->reverb_preset()},
                                    {"buses", buses},
                                    {"device", ctx.audio->device_open()}});
      },
      nullptr});
}

}  // namespace d3
