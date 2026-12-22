#version 450
// Kinex 2D sprite: one instanced quad per sprite, instance data from an SSBO.
struct Inst {
  vec4 pos_rot;  // x, y (m), rot (rad), SDF edge shift (bold)
  vec4 size;     // w, h (m; negative h flips V for Y-down screen space), mode (0 image, 1 SDF), SDF softness
  vec4 color;    // rgba (straight alpha)
  vec4 uv;       // u0, v0, u1, v1
};
layout(std430, set = 0, binding = 0) readonly buffer Instances { Inst inst[]; };
layout(push_constant) uniform PC {
  vec4 cam;    // center x, y, cos(-rot), sin(-rot)
  vec4 scale;  // 2/view_w, 2/view_h, unused, unused
} pc;
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) flat out float v_mode;
layout(location = 3) flat out vec2 v_sdf;  // bold, soft

const vec2 kCorner[6] = vec2[](vec2(-0.5, -0.5), vec2(0.5, -0.5), vec2(0.5, 0.5),
                               vec2(-0.5, -0.5), vec2(0.5, 0.5), vec2(-0.5, 0.5));

void main() {
  Inst s = inst[gl_InstanceIndex];
  vec2 c = kCorner[gl_VertexIndex];
  vec2 local = c * s.size.xy;
  float cr = cos(s.pos_rot.z), sr = sin(s.pos_rot.z);
  vec2 world = s.pos_rot.xy + vec2(cr * local.x - sr * local.y, sr * local.x + cr * local.y);
  vec2 rel = world - pc.cam.xy;
  vec2 view = vec2(pc.cam.z * rel.x - pc.cam.w * rel.y, pc.cam.w * rel.x + pc.cam.z * rel.y);
  vec2 ndc = view * pc.scale.xy;
  gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);  // Vulkan clip space: Y down
  vec2 t = c + 0.5;                              // 0..1, v up
  v_uv = vec2(mix(s.uv.x, s.uv.z, t.x), mix(s.uv.w, s.uv.y, t.y));
  v_color = s.color;
  v_mode = s.size.z;
  v_sdf = vec2(s.pos_rot.w, s.size.w);
}
