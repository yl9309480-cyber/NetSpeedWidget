@echo off
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo vswhere.exe not found. Install Visual Studio 2022 with C++ build tools.
    exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
    echo Visual Studio with C++ build tools not found.
    exit /b 1
)
call "%VSPATH%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul
cl /nologo /utf-8 /O2 /MT /EHsc /W3 main.cpp /Fe:NetSpeedWidget.exe /link user32.lib gdi32.lib advapi32.lib iphlpapi.lib /SUBSYSTEM:WINDOWS
if errorlevel 1 exit /b 1
echo Built NetSpeedWidget.exe
