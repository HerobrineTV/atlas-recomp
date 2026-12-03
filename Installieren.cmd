@echo off
rem Atlas Recomp: installs the tools the build needs (Python, Vulkan SDK, VS 2019 Build Tools, LLVM 9, SDL3, WebView2),
rem then opens the launcher, where you choose your own game files. Requires your own copy of the game.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\install.ps1"
if errorlevel 1 pause
