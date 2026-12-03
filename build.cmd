@echo off
rem Configure, build and test Kinex (Windows, MSVC + Ninja). Usage: build.cmd [win-debug|win-release] [ctest args]
setlocal
set PRESET=%1
if "%PRESET%"=="" set PRESET=win-debug
set "PATH=C:\Program Files\CMake\bin;%PATH%"
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
where ninja >nul 2>nul || for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\Ninja-build.Ninja*") do set "PATH=%%D;%PATH%"
cmake --preset %PRESET% || exit /b 1
cmake --build --preset %PRESET% || exit /b 1
ctest --preset %PRESET% %2 %3 %4
