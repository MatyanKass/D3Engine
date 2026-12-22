// Kinex (D3 Engine) — Text and UI into renderer quads: world-space Text components become
// glyph sprites (one SDF atlas texture -> consecutive glyphs are one draw), UI elements
// become screen-space quads in Frame2D::ui (panels sample the atlas' white block, so a UI
// layer that uses one font is a single draw).
#pragma once

#include <filesystem>
#include <string>

#include "core/ids.h"
#include "render2d/render2d.h"

namespace d3 {

class Scene;

// Appends Text glyphs to frame.sprites (world, layer of the entity) and the UI of the scene
// to frame.ui, laid out for a width x height target. project_root resolves project fonts.
void append_text_and_ui(const Scene& scene, const std::filesystem::path& project_root, Frame2D& frame, int width,
                        int height);

// Screen-space label (UI layer): text at pixel (x, y) (top-left), on a dark backdrop.
void append_ui_label(Frame2D& frame, const std::string& text, float x, float y, float size, vec4 color);

// The notice `kinex run` shows while the simulation runs slower than real time (runtime/sim_pacer.h).
inline constexpr const char* kSimSlowedText =
    "Симуляция замедлена — сложные вычисления (можно включить режим производительности)";
// Em size of that notice for a target height: 19 px at 1080p, scaled with the height (at least 11 px).
float sim_slowed_text_px(int height);
// Appends the notice to frame.ui, top-right of a width x height screen with a small margin, white
// on a semi-transparent dark backing (wrapped to two lines when the screen is too narrow).
void append_sim_slowed_overlay(Frame2D& frame, int width, int height);

}  // namespace d3
