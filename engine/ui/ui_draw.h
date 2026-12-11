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

}  // namespace d3
