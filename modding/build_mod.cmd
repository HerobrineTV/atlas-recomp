@echo off
rem Builds a code mod: every .c / .cpp file of a mod folder -> <mod folder>\plugin.dll
rem     modding\build_mod.cmd modding\examples\coin-doubler
rem Uses clang (LLVM_ROOT, default C:\llvm-9.0.0) inside the Visual Studio 2019 Build Tools environment, the same tools
rem the game is built with. Any x64 Windows compiler works as well (see docs\modding\README.md).
setlocal
if "%~1"=="" ( echo usage: build_mod.cmd ^<mod folder^> & exit /b 2 )
set "MODDIR=%~f1"
set "INC=%~dp0include"
if "%LLVM_ROOT%"=="" set "LLVM_ROOT=C:\llvm-9.0.0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
set "SRC="
for %%f in ("%MODDIR%\*.c" "%MODDIR%\*.cpp" "%MODDIR%\src\*.c" "%MODDIR%\src\*.cpp") do if exist "%%~f" call set "SRC=%%SRC%% "%%~f""
if "%SRC%"=="" ( echo no .c or .cpp files in %MODDIR% & exit /b 1 )
"%LLVM_ROOT%\bin\clang.exe" -shared -O2 -Wall -Wno-unused-function -I "%INC%" %SRC% -luser32 -o "%MODDIR%\plugin.dll"
if errorlevel 1 ( echo build failed & exit /b 1 )
if exist "%MODDIR%\plugin.lib" del "%MODDIR%\plugin.lib"
if exist "%MODDIR%\plugin.exp" del "%MODDIR%\plugin.exp"
echo built %MODDIR%\plugin.dll
