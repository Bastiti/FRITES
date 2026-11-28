@echo off
rem Build FRITES (C++ / Dear ImGui / DirectX 11) with VS2022 C++ tools.
rem Works with any VS2022 edition (BuildTools / Community / Pro / Enterprise).
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Could not find vswhere. Install Visual Studio 2022 with the
  echo "Desktop development with C++" workload or the C++ Build Tools.
  exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo No VS2022 with C++ tools found.
  exit /b 1
)

set "CM=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NJ=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

if not exist "third_party\imgui\imgui.cpp" (
  echo Fetching Dear ImGui...
  git clone --depth 1 https://github.com/ocornut/imgui third_party\imgui || exit /b 1
)

call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
"%CM%" -G Ninja -DCMAKE_MAKE_PROGRAM="%NJ%" -DCMAKE_BUILD_TYPE=Release -S . -B build || exit /b 1
"%CM%" --build build || exit /b 1
echo.
echo Built: %~dp0TetraCustomizer.exe
