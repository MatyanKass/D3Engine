// Kinex (D3 Engine) — entity: a node of the scene tree with optional components
// (Roblox-like Instance tree outside; storage may become dense inside later).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/ids.h"
#include "scene/components.h"

namespace d3 {

struct Entity {
  EntityId id = kNoEntity;
  std::string name;
  EntityId parent = kNoEntity;       // kNoEntity = root level
  std::vector<EntityId> children;    // maintained by Scene, sorted by id
  std::vector<std::string> tags;

  std::optional<Transform2D> transform;
  std::optional<Sprite> sprite;
  std::optional<Camera2D> camera;
  std::optional<RigidBody2D> body;
  std::optional<Collider2D> collider;
  std::optional<Light2D> light;
  std::optional<LightMap2D> light_map;
  std::optional<Glass2D> glass;
  std::optional<Mirror2D> mirror;
  std::optional<Script> script;
  std::optional<CellWorld2D> cells;
  // Text and UI (engine/text, engine/ui).
  std::optional<Text> text;
  std::optional<UiRect> ui_rect;
  std::optional<UiPanel> ui_panel;
  std::optional<UiText> ui_text;
  std::optional<UiButton> ui_button;
  std::optional<UiLayout> ui_layout;
  std::optional<AudioSource> audio_source;
  std::optional<AudioListener> audio_listener;
  std::optional<AudioZone> audio_zone;

  // 3D physics (engine/physics3d).
  std::optional<Transform3D> transform3;
  std::optional<RigidBody3D> body3;
  std::optional<Collider3D> collider3;

  bool has_tag(std::string_view tag) const;
};

}  // namespace d3
