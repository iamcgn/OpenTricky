@echo off
rem SPDX-License-Identifier: GPL-3.0-only
rem OpenTricky for Xbox One (developer mode): compiles the UWP shell with MSVC.
rem   build_shell.bat <output folder>
rem Static C++ runtime (/MT): no Microsoft.VCLibs package to install on the console.
setlocal
set OUT=%~1
if "%OUT%"=="" set OUT=%~dp0out
if not exist "%OUT%" mkdir "%OUT%"
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VSDIR=%%i
if "%VSDIR%"=="" echo Visual Studio with the C++ tools was not found & exit /b 1
call "%VSDIR%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul || exit /b 1
cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /DUNICODE /D_UNICODE /DWINRT_LEAN_AND_MEAN ^
   /DWINAPI_FAMILY=WINAPI_FAMILY_APP /D_WIN32_WINNT=0x0A00 ^
   /I"%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt" ^
   /Fo"%OUT%\\" /Fe"%OUT%\OpenTricky.exe" "%~dp0App.cpp" ^
   /link /APPCONTAINER /SUBSYSTEM:WINDOWS /NODEFAULTLIB:kernel32.lib /NODEFAULTLIB:ole32.lib ^
   WindowsApp.lib /OPT:REF /DYNAMICBASE /NXCOMPAT
exit /b %ERRORLEVEL%
