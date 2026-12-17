@echo off
setlocal

for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.ATL -property installationPath`) do set "vs_install=%%I"
if not defined vs_install (
    echo No Visual Studio installation with x64 C++ and ATL was found.
    exit /b 1
)

call "%vs_install%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
set "PATH=%vs_install%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"

cmake -S . -B build-ci -G "Ninja Multi-Config"
if errorlevel 1 exit /b 1
cmake --build build-ci --config Release --parallel 2
exit /b %errorlevel%
