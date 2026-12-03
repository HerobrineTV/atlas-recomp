@echo off
rem The C library and Windows SDK from deps\xwin (put there by scripts\install.ps1 with xwin, after you accepted
rem Microsoft's licence for them): sets INCLUDE / LIB for clang and SMO_LINKER=lld (LLVM's lld-link instead of
rem Visual Studio's link.exe). Exit code 1 when deps\xwin is not there: the build scripts then use the Visual Studio
rem Build Tools (vcvars64.bat) as before.
set "XWIN_ROOT=%~dp0..\deps\xwin"
if not exist "%XWIN_ROOT%\VC\Tools\MSVC" exit /b 1
for /d %%v in ("%XWIN_ROOT%\VC\Tools\MSVC\*") do set "XWIN_VC=%%~fv"
for /d %%v in ("%XWIN_ROOT%\Windows Kits\10\Include\*") do set "XWIN_SDKVER=%%~nxv"
if not defined XWIN_VC exit /b 1
if not defined XWIN_SDKVER exit /b 1
set "XWIN_WK=%XWIN_ROOT%\Windows Kits\10"
set "INCLUDE=%XWIN_VC%\include;%XWIN_WK%\Include\%XWIN_SDKVER%\ucrt;%XWIN_WK%\Include\%XWIN_SDKVER%\um;%XWIN_WK%\Include\%XWIN_SDKVER%\shared;%XWIN_WK%\Include\%XWIN_SDKVER%\winrt"
set "LIB=%XWIN_VC%\lib\x64;%XWIN_WK%\Lib\%XWIN_SDKVER%\ucrt\x64;%XWIN_WK%\Lib\%XWIN_SDKVER%\um\x64"
set "SMO_LINKER=lld"
exit /b 0
