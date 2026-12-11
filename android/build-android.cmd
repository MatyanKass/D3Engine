@echo off
rem Build the Kinex Android demo APK (debug-signed) -> dist\android\kinex-demo-debug.apk
rem Usage: android\build-android.cmd [extra gradle args, e.g. -Pkinex.abis=arm64-v8a --offline]
rem Needs: Android SDK (platform 35, build-tools 35, NDK 27.2.12479018), JDK 17+, CMake >= 3.25, Vulkan SDK (glslangValidator).
setlocal
cd /d "%~dp0"
if not defined ANDROID_HOME if exist "D:\Android\sdk" set "ANDROID_HOME=D:\Android\sdk"
if not defined ANDROID_HOME if exist "%LOCALAPPDATA%\Android\Sdk" set "ANDROID_HOME=%LOCALAPPDATA%\Android\Sdk"
if not defined ANDROID_HOME (echo ANDROID_HOME not set and no SDK found & exit /b 1)
rem Gradle needs a JDK (javac), not a JRE.
if exist "D:\Android\jdk\bin\javac.exe" set "JAVA_HOME=D:\Android\jdk"
if not exist "%JAVA_HOME%\bin\javac.exe" (echo JAVA_HOME=%JAVA_HOME% is not a JDK & exit /b 1)
if not defined VULKAN_SDK for /d %%D in ("C:\VulkanSDK\*") do set "VULKAN_SDK=%%D"
set "CMAKE_DIR=C:\Program Files\CMake"
if not exist "%CMAKE_DIR%\bin\cmake.exe" (echo CMake not found in %CMAKE_DIR% & exit /b 1)
for /f "tokens=3" %%V in ('call "%CMAKE_DIR%\bin\cmake.exe" --version ^| findstr /b "cmake version"') do set "CMAKE_VER=%%V"
rem Ninja from the SDK's CMake package (AGP needs one when CMake comes from outside the SDK).
set "NINJA="
for /d %%D in ("%ANDROID_HOME%\cmake\*") do if exist "%%D\bin\ninja.exe" set "NINJA=%%D\bin\ninja.exe"
if not defined NINJA for /f "delims=" %%N in ('where ninja 2^>nul') do set "NINJA=%%N"
if not defined NINJA (echo ninja not found & exit /b 1)
> local.properties echo sdk.dir=%ANDROID_HOME:\=/%
>> local.properties echo cmake.dir=%CMAKE_DIR:\=/%
call "%~dp0gradlew.bat" assembleDebug "-Pkinex.cmakeVersion=%CMAKE_VER%" "-Pkinex.ninja=%NINJA:\=/%" %*
