@echo off
rem Lifts the game's code again (all of it) and links. Your paths go in local.cmd (not versioned; copy local.example.cmd).
cd /d "%~dp0"
if exist "%~dp0local.cmd" call "%~dp0local.cmd"
if not defined SMO_GAME_FILES (echo Set SMO_GAME_FILES ^(the folder with your decrypted ExeFS and RomFS^) in local.cmd - see local.example.cmd & exit /b 1)
if defined VULKAN_SDK set "PATH=%VULKAN_SDK%\Bin;%PATH%"
call "%~dp0scripts\xwin_env.cmd" || call "%VSVARS%" >nul || exit /b 1
.venv\Scripts\python -u tools\lifter\build_main.py 14 --force || exit /b 1
if exist build\obj\host rmdir /s /q build\obj\host
.venv\Scripts\python -u scripts\setup.py --decrypted "%SMO_GAME_FILES%" --only link
