#version 450
layout(set = 1, binding = 0) uniform sampler2D u_tex;
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) flat in float v_mode;
layout(location = 3) flat in vec2 v_sdf;  // bold (edge shift), soft (extra edge width)
layout(location = 0) out vec4 o_color;
void main() {
  vec4 t = texture(u_tex, v_uv);
  if (v_mode > 0.5) {
    // Signed distance field (text): alpha 0.5 = glyph edge; one screen pixel of antialiasing at any scale.
    // v_sdf.x moves the edge out (bolder), v_sdf.y softens it (blur).
    float d = t.a;
    float e = 0.5 - v_sdf.x;
    float w = max(fwidth(d) * 0.75, 1.0 / 255.0) + v_sdf.y;
    o_color = vec4(v_color.rgb, v_color.a * smoothstep(e - w, e + w, d));
  } else {
    o_color = t * v_color;
  }
}
