@echo off
rem Configures and builds WideDS with Visual Studio's bundled tools.
setlocal
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR echo Visual Studio with the C++ desktop tools was not found.& exit /b 1
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
set "PATH=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
cd /d "%~dp0.."
cmake -S . -B build-wide -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_QT_SDL=OFF -DBUILD_WIDE=ON -DBUILD_LIBRETRO=ON -DBUILD_CORETEST=ON -DENABLE_JIT=OFF -DENABLE_GDBSTUB=OFF -DENABLE_LTO_RELEASE=OFF -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded "-DDIRENT_INCLUDE_DIRS=%~dp0../src/frontend/wide/compat" || exit /b 1
cmake --build build-wide %* || exit /b 1
