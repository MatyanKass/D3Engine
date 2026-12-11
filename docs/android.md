# Kinex on Android

The Android build is an SDL3 `android-project`-style Gradle app (`android/`). The native library `libmain.so`
contains the engine, SDL3 (static), Box2D, Luau and the D3Graphics Vulkan code; `SDLActivity` loads it and calls
`SDL_main` (`android/app/jni/kinex_android.cpp`), which

1. forwards stdout/stderr to logcat (tag `Kinex`; engine logs go to stderr),
2. unpacks the packaged project (`assets/project/**`, list in `assets/project.files`) to the app's internal
   storage, fresh on every start,
3. runs the same code as `kinex run <dir>` (window = the whole screen, Vulkan, touch via SDL).

The activity (`com.matyankass.kinex.KinexActivity`) is immersive fullscreen (system bars hidden, swipe from the
edge shows them briefly), landscape only, and draws under the display cutout.

## Requirements

| What | Version used | Where on the build PC |
|------|--------------|-----------------------|
| Android SDK | platform `android-35`, build-tools 35.0.0, platform-tools | `D:\Android\sdk` |
| NDK | 27.2.12479018 (r27c LTS) | `D:\Android\sdk\ndk\27.2.12479018` |
| JDK | 17+ (a JDK, not a JRE; 21 works) | `D:\Android\jdk` (Temurin 21) |
| CMake | >= 3.25 (4.4.4 used) | `C:\Program Files\CMake` |
| Ninja | any | SDK `cmake\3.22.1\bin\ninja.exe` |
| Vulkan SDK | `glslangValidator` (shaders are compiled on the host) | `C:\VulkanSDK\1.4.363.0` |
| Gradle | 8.13 via the wrapper; Android Gradle Plugin 8.7.3 | `~\.gradle` cache |

Device: Android 10+ (API 29), arm64-v8a, Vulkan 1.1. The debug APK also contains x86_64 so it runs in the
x86_64 emulator (API 34 image with `-gpu host` has Vulkan).

Dependency sources come from FetchContent (same pinned tags as the desktop build). If `D:\Projects\_deps` exists
(or `KINEX_DEPS_MIRROR` / `-Pkinex.depsMirror=<dir>`), they are taken from that offline mirror.

## Build

```bat
android\build-android.cmd            :: -> dist\android\kinex-demo-debug.apk
android\build-android.cmd --offline  :: no network (Gradle cache + deps mirror)
android\build-android.cmd -Pkinex.abis=arm64-v8a           :: phone only, faster
android\build-android.cmd -Pkinex.project=templates/2dplus-building  :: package another project
```

The script finds the SDK, JDK, CMake and Ninja, writes `android/local.properties` and runs
`gradlew assembleDebug`. With `local.properties` in place, `android\gradlew.bat assembleDebug
-Pkinex.cmakeVersion=4.4.4 -Pkinex.ninja=<path to ninja.exe>` works too. Native code is always built as
Release (`-O2`), also in the debug APK. The APK is signed with the standard Android debug key.

## Install and run

```bat
adb install -r dist\android\kinex-demo-debug.apk
adb shell am start -n com.matyankass.kinex.demo/com.matyankass.kinex.KinexActivity
adb logcat -s Kinex D3Graphics SDL
adb exec-out screencap -p > shot.png
```

Emulator: `emulator -avd KinexTest -gpu host` (Vulkan needs the host GPU mode). `KinexTest` is an API 35
x86_64 AVD made for this (`avdmanager create avd -n KinexTest -k "system-images;android-35;default;x86_64" -d
pixel_6`). An AVD with a screen lock stays `RUNNING_LOCKED` after boot and refuses to start the app until it
is unlocked ("Activity class does not exist").

Verified 2026-12-11 on the emulator (GTX 1660 host GPU, Vulkan 1.3): the 2d-empty scene with the d3graphics2d
light renders fullscreen at 2400x1080, the script runs (`Box touched entity 2`), no Vulkan errors.

## Known limits

- Going to the background destroys the Android surface (`VK_ERROR_SURFACE_LOST_KHR`); `kinex run` then rebuilds
  the renderer on the new surface (log: `window surface lost, restarting the renderer`). The simulation keeps its
  state. Tested with 5 home/return cycles on the emulator.
- Pre-rotation: the swapchain uses the identity transform and the compositor rotates landscape output
  (`VK_SUBOPTIMAL_KHR` is ignored on Android). Correct, but costs a compositor pass on phones; native
  pre-rotation (as in D3Graphics' showcase) is a later optimisation.
- The packaged project is read-only in spirit: it is re-unpacked on every start, so changes made at runtime are lost.
- No MCP server, `kinex shot` or editor on Android; only `run`.
- Back button closes the app (SDL default). No on-screen controls yet: touch arrives as SDL touch/mouse events
  (scripts see input once the input API exposes it).
- Determinism: engine code is built with `-ffp-contract=off -fno-fast-math`; bit-identity with Windows on arm64
  is not verified yet.
