// Kinex (D3 Engine) — registers the sound backends built into this Kinex build (library
// d3audio). Idempotent and thread-safe: call it before make_audio() or audio_backends().
#pragma once

namespace d3 {

void register_builtin_audio_backends();

}  // namespace d3
