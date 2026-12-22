@echo off
rem Configure, build and test Kinex (Windows, MSVC + Ninja). Usage: build.cmd [win-debug|win-release|win-asan] [ctest args]
setlocal
set PRESET=%1
if "%PRESET%"=="" set PRESET=win-debug
set "PATH=C:\Program Files\CMake\bin;%PATH%"
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
where ninja >nul 2>nul || for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\Ninja-build.Ninja*") do set "PATH=%%D;%PATH%"
rem Vulkan SDK: use VULKAN_SDK, else the newest C:\VulkanSDK\<version> (shells started before the SDK install lack the variable).
if not defined VULKAN_SDK for /d %%D in ("C:\VulkanSDK\*") do set "VULKAN_SDK=%%D"
rem Offline mirror of the pinned sources (same tags as cmake/deps.cmake), used when present.
set "MIRROR=D:\Projects\_deps"
set "DEPS="
if exist "%MIRROR%\sdl3\CMakeLists.txt" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_SDL3=%MIRROR%/sdl3"
if exist "%MIRROR%\box2d\CMakeLists.txt" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_BOX2D=%MIRROR%/box2d"
if exist "%MIRROR%\luau\CMakeLists.txt" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_LUAU=%MIRROR%/luau"
if exist "%MIRROR%\quickjs\quickjs.c" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_QUICKJS=%MIRROR%/quickjs"
if exist "%MIRROR%\json\CMakeLists.txt" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=%MIRROR%/json"
if exist "%MIRROR%\doctest\CMakeLists.txt" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_DOCTEST=%MIRROR%/doctest"
rem D3 Physics (MatyanKass/D3Physics, branch claude/stage0): KINEX_D3PHYSICS_DIR if set, else
rem external/D3Physics, else the local checkout D:\Projects\D3Physics-stage0. Found -> backend built.
if not defined KINEX_D3PHYSICS_DIR if exist "%~dp0external\D3Physics\CMakeLists.txt" set "KINEX_D3PHYSICS_DIR=%~dp0external\D3Physics"
if not defined KINEX_D3PHYSICS_DIR if exist "D:\Projects\D3Physics-stage0\CMakeLists.txt" set "KINEX_D3PHYSICS_DIR=D:\Projects\D3Physics-stage0"
if defined KINEX_D3PHYSICS_DIR set "DEPS=%DEPS% -DKINEX_WITH_D3PHYSICS=ON -DKINEX_D3PHYSICS_DIR=%KINEX_D3PHYSICS_DIR:\=/%"
rem D3 Sound (MatyanKass/D3Sound): KINEX_D3SOUND_DIR (its native folder) if set, else external/D3Sound, else
rem D:\Projects\D3Sound. Found -> the d3sound audio backend is built.
if not defined KINEX_D3SOUND_DIR if exist "%~dp0external\D3Sound\native\include\d3sound\d3sound.h" set "KINEX_D3SOUND_DIR=%~dp0external\D3Sound\native"
if not defined KINEX_D3SOUND_DIR if exist "D:\Projects\D3Sound\native\include\d3sound\d3sound.h" set "KINEX_D3SOUND_DIR=D:\Projects\D3Sound\native"
if defined KINEX_D3SOUND_DIR set "DEPS=%DEPS% -DKINEX_WITH_D3SOUND=ON -DKINEX_D3SOUND_DIR=%KINEX_D3SOUND_DIR:\=/%"
if exist "%MIRROR%\stb\stb_truetype.h" set "DEPS=%DEPS% -DFETCHCONTENT_SOURCE_DIR_STB=%MIRROR%/stb"
rem English compiler messages: Ninja reads header dependencies from cl /showIncludes, and a
rem localized prefix (e.g. Russian, OEM code page) recorded none, so header edits did not
rem rebuild the units that include them (stale objects, ODR breaks in debug).
set VSLANG=1033
cmake --preset %PRESET% %DEPS% "-DCMAKE_CL_SHOWINCLUDES_PREFIX=Note: including file:" || exit /b 1
cmake --build --preset %PRESET% || exit /b 1
ctest --preset %PRESET% %2 %3 %4
