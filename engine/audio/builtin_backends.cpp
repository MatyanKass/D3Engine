#include "audio/builtin_backends.h"

#include <mutex>

#include "audio/backends.h"
#include "audio/engine.h"
#if defined(KINEX_HAS_D3SOUND)
#include "audio/d3sound_audio.h"
#endif

namespace d3 {

void register_builtin_audio_backends() {
  static std::once_flag once;
  std::call_once(once, [] {
    register_audio_backend({"mixer", "built-in 2D mixer: pan, distance, air, preset reverb",
                            [](int max_voices, std::string&) -> std::unique_ptr<audio::IAudioRuntime> {
                              return std::make_unique<audio::AudioEngine>(max_voices);
                            }});
#if defined(KINEX_HAS_D3SOUND)
    register_audio_backend({"d3sound", "D3 Sound (MatyanKass/D3Sound): walls muffle, sound bends around corners, "
                                       "places echo by their geometry",
                            [](int max_voices, std::string& error) { return audio::make_d3sound_audio(max_voices, error); }});
#endif
  });
}

}  // namespace d3
